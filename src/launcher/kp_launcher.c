/*
 * kp_launcher.c: Native Win32 launcher for Kingpin (joyeuse-kpx / kpded2:kpx / monkey-mod:kpx).
 * Provides target selection, gameplay base selection, Skyrim-style feature checkboxes,
 * ordered asset packs, presets, profile save/load, and direct launch.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <direct.h>
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../engine/qcommon/kp_features.h"
#include "../engine/qcommon/kpx_version.h"
#include "kpx_updater.h"
#include "kp_launcher_maps.h"
#include "kp_launcher_res.h"

#if defined(_MSC_VER)
#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#endif

#define KPX_PATH_MAX 1024

#ifndef LVS_EX_DOUBLEBUFFER
#define LVS_EX_DOUBLEBUFFER 0x00010000
#endif
#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

#define KPX_BASE_CLIENT_W   1026
#define KPX_BASE_CLIENT_H   572

#define ID_EDIT_GAMEDIR     101
#define ID_BTN_BROWSE       102
#define ID_CMB_TARGET       103
#define ID_CMB_BASE         104
#define ID_CMB_PRESET       105
#define ID_LV_FEATURES      106
#define ID_LV_PACKS         107
#define ID_BTN_PACK_UP      108
#define ID_BTN_PACK_DOWN    109
#define ID_BTN_PACK_ADD     110
#define ID_BTN_PACK_REFRESH 111
#define ID_EDIT_MAP         112
#define ID_EDIT_MAXCLIENTS  113
#define ID_EDIT_PORT        114
#define ID_EDIT_EXTRA       115
#define ID_EDIT_DESC        116
#define ID_EDIT_PREVIEW     117
#define ID_BTN_LOAD_PROF    118
#define ID_BTN_SAVE_PROF    119
#define ID_BTN_LAUNCH       120
#define ID_TAB_LISTS        121
#define ID_BTN_UPDATE       122
#define ID_BTN_UPDATE_MENU  123
#define ID_CHK_CLOSE_LAUNCH 124
#define ID_CHK_VR_MODE      125
#define ID_STC_OPT_TITLE    130
#define IDM_AUTO_UPDATE     4001
#define IDM_BRANCH_STABLE   4002
#define IDM_BRANCH_BETA     4003
#define ID_STC_OPT_MAP      131
#define ID_STC_OPT_MAXC     132
#define ID_STC_OPT_PORT     133
#define ID_STC_OPT_EXTRA    134
#define ID_STC_OPT_HINT     135
#define ID_STC_FEAT_VAL     136
#define ID_EDIT_FEAT_VAL    137
#define ID_BTN_FEAT_SET     138
#define ID_BTN_FEAT_DEFAULT 139
#define ID_BTN_INFO         140
#define ID_LV_MAPS          141
#define ID_STC_MAP_FILTER   142
#define ID_EDIT_MAP_FILTER  143
#define ID_STC_MAP_COUNT    144
#define ID_BTN_MAP_REFRESH  145
#define ID_STC_FEAT_FILTER  146
#define ID_EDIT_FEAT_FILTER 147
#define ID_STC_MODE         148
#define ID_STC_PRESET       149
#define ID_STC_BASE         150
#define ID_STC_GAMEDIR      151

#define WM_KPX_UPDATE_CHECK_DONE (WM_APP + 10)
#define WM_KPX_UPDATE_PROGRESS   (WM_APP + 11)
#define WM_KPX_UPDATE_DONE       (WM_APP + 12)
#define WM_KPX_GAME_EXITED       (WM_APP + 13)
#define WM_APP_MAPS_READY        (WM_APP + 14)

#define KPX_EVENT_CHECK_COOLDOWN_MS (5ul * 60ul * 1000ul)

static HWND g_hwnd;
static UINT g_dpi = 96;
static HFONT g_font;
static HFONT g_font_bold;
static HFONT g_font_italic;
static HFONT g_font_header;
static HFONT g_font_byline;
static HFONT g_font_sub;
static HFONT g_font_btn;
static HFONT g_font_arrow;
static HFONT g_font_info;
static HWND g_hwnd_tip;
static HBITMAP g_logo_bmp;
static HBRUSH g_brush_panel;
static int g_active_tab = 0;
static int g_feat_view[KP_MAX_FEATURES];
static int g_feat_view_count = 0;
static int g_feat_sel_idx = -1;
static kp_lmap_list_t g_maps;
static int g_maps_inited = 0;
static int g_maps_scanned = 0;
static int g_maps_scanning = 0;
static volatile LONG g_maps_scan_gen = 0;
static volatile LONG g_maps_closing = 0;
static char g_upd_btn_txt[64] = "Check Updates";
static int g_upd_btn_bold = 0;

typedef BOOL    (WINAPI *pfnSetProcessDpiAwarenessContext_t)(HANDLE);
typedef HRESULT (WINAPI *pfnSetProcessDpiAwareness_t)(int);
typedef BOOL    (WINAPI *pfnSetProcessDPIAware_t)(void);
typedef UINT    (WINAPI *pfnGetDpiForWindow_t)(HWND);
typedef UINT    (WINAPI *pfnGetDpiForSystem_t)(void);
typedef BOOL    (WINAPI *pfnAdjustWindowRectExForDpi_t)(LPRECT, DWORD, BOOL, DWORD, UINT);

static int S (int px96)
{
    return MulDiv(px96, (int)g_dpi, 96);
}

static void InitProcessDpiAwareness (void)
{
    HMODULE hUser32 = GetModuleHandleA("user32.dll");
    if (hUser32)
    {
        pfnSetProcessDpiAwarenessContext_t pSetCtx =
            (pfnSetProcessDpiAwarenessContext_t)(void *)GetProcAddress(hUser32, "SetProcessDpiAwarenessContext");
        if (pSetCtx)
        {
            if (pSetCtx((HANDLE)(INT_PTR)-4)) /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
                return;
            if (pSetCtx((HANDLE)(INT_PTR)-3)) /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE */
                return;
        }
    }
    {
        HMODULE hShcore = LoadLibraryA("shcore.dll");
        if (hShcore)
        {
            pfnSetProcessDpiAwareness_t pSetAware =
                (pfnSetProcessDpiAwareness_t)(void *)GetProcAddress(hShcore, "SetProcessDpiAwareness");
            if (pSetAware && SUCCEEDED(pSetAware(2 /* PROCESS_PER_MONITOR_DPI_AWARE */)))
            {
                FreeLibrary(hShcore);
                return;
            }
            FreeLibrary(hShcore);
        }
    }
    if (hUser32)
    {
        pfnSetProcessDPIAware_t pLegacy =
            (pfnSetProcessDPIAware_t)(void *)GetProcAddress(hUser32, "SetProcessDPIAware");
        if (pLegacy)
            pLegacy();
    }
}

static UINT QueryWindowDpi (HWND hwnd)
{
    HMODULE hUser32 = GetModuleHandleA("user32.dll");
    if (hUser32)
    {
        if (hwnd)
        {
            pfnGetDpiForWindow_t pGetWin =
                (pfnGetDpiForWindow_t)(void *)GetProcAddress(hUser32, "GetDpiForWindow");
            if (pGetWin)
            {
                UINT d = pGetWin(hwnd);
                if (d >= 72 && d <= 480)
                    return d;
            }
        }
        {
            pfnGetDpiForSystem_t pGetSys =
                (pfnGetDpiForSystem_t)(void *)GetProcAddress(hUser32, "GetDpiForSystem");
            if (pGetSys)
            {
                UINT d = pGetSys();
                if (d >= 72 && d <= 480)
                    return d;
            }
        }
    }
    {
        HDC hdc = GetDC(hwnd);
        if (hdc)
        {
            int d = GetDeviceCaps(hdc, LOGPIXELSX);
            ReleaseDC(hwnd, hdc);
            if (d >= 72 && d <= 480)
                return (UINT)d;
        }
    }
    return 96;
}

static void CalcWindowSizeForDpi (UINT dpi, int cw96, int ch96, DWORD style, DWORD ex_style,
                                  int *out_w, int *out_h)
{
    RECT rc;
    BOOL ok = FALSE;
    HMODULE hUser32 = GetModuleHandleA("user32.dll");

    rc.left = 0;
    rc.top = 0;
    rc.right = MulDiv(cw96, (int)dpi, 96);
    rc.bottom = MulDiv(ch96, (int)dpi, 96);

    if (hUser32)
    {
        pfnAdjustWindowRectExForDpi_t pAdj =
            (pfnAdjustWindowRectExForDpi_t)(void *)GetProcAddress(hUser32, "AdjustWindowRectExForDpi");
        if (pAdj)
            ok = pAdj(&rc, style, FALSE, ex_style, dpi);
    }
    if (!ok)
        AdjustWindowRectEx(&rc, style, FALSE, ex_style);

    if (out_w) *out_w = rc.right - rc.left;
    if (out_h) *out_h = rc.bottom - rc.top;
}
static char g_game_root[KPX_PATH_MAX];
static char g_saved_linux_game_root[KPX_PATH_MAX];
static char g_saved_linux_runner[KPX_PATH_MAX];
static char g_saved_linux_custom_runner[256];
static char g_latest_ver[32];
static kp_profile_t g_prof;
static int g_updating = 0;
static int g_prof_dirty = 0;
static FILETIME g_active_prof_mtime;
static int g_have_active_prof_mtime = 0;
static kpx_manifest_t g_upd_manifest;
static int g_upd_available = 0;
static int g_upd_busy = 0;
static int g_upd_manual_check = 0;
static int g_auto_update = 1;            /* default ON (Stable only); persisted as auto_update=0|1 in kpx_launcher.ini */
static int g_beta_branch = 0;            /* default OFF (Stable); persisted as beta_branch=0|1 in kpx_launcher.ini */
static char g_installed_beta_sha[65];    /* SHA-256 of last installed beta package (empty when on Stable) */
static int g_close_after_launch = 1;     /* default ON; persisted as close_after_launch=0|1 in kpx_launcher.ini */
static char g_upd_etag[128];             /* HTTP ETag from last manifest fetch for 304 checks */
static DWORD g_last_upd_check_tick = 0;  /* GetTickCount() of last manifest check */
static int g_have_upd_check_tick = 0;
static char g_auto_attempted_ver[32];    /* guards against infinite auto-update retry loops */
static int g_upd_auto_mode = 0;          /* 1 if active apply was auto-triggered, 0 if manual click */
static int g_upd_deferred_busy = 0;      /* 1 if auto-update waited because kingpin_kpx.exe was running */
static int g_game_running = 0;           /* count of active launched client/listen processes */
static int g_ignore_initial_activate = 1;/* skip initial WM_ACTIVATE during window creation */

static int FileExists (const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
}

static int DirExists (const char *path)
{
    DWORD attr = GetFileAttributesA(path);
    return (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY));
}

static void EnsureDirTree (const char *path)
{
    char tmp[KPX_PATH_MAX];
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

static void GetLauncherDir (char *out, int out_size)
{
    char *slash;
    GetModuleFileNameA(NULL, out, (DWORD)out_size);
    out[out_size - 1] = 0;
    slash = strrchr(out, '\\');
    if (slash)
        *slash = 0;
}

static int NormalizeDirForCompare (const char *in, char *out, int out_size)
{
    char tmp[KPX_PATH_MAX];
    DWORD n;
    size_t len, i;

    if (!out || out_size <= 0)
        return 0;
    out[0] = 0;
    if (!in || !in[0])
        return 0;

    n = GetFullPathNameA(in, sizeof(tmp), tmp, NULL);
    if (n == 0 || n >= sizeof(tmp))
        lstrcpynA(tmp, in, sizeof(tmp));

    len = strlen(tmp);
    for (i = 0; i < len; i++)
    {
        if (tmp[i] == '/')
            tmp[i] = '\\';
    }
    while (len > 0 && tmp[len - 1] == '\\')
    {
        if (len == 3 && tmp[1] == ':')
            break;
        tmp[--len] = 0;
    }
    lstrcpynA(out, tmp, out_size);
    return out[0] != 0;
}

static int IsDirWritable (const char *dir)
{
    char probe[KPX_PATH_MAX];
    HANDLE h;

    if (!dir || !dir[0] || !DirExists(dir))
        return 0;
    _snprintf(probe, sizeof(probe), "%s\\.kpx_wprobe_%lu_%lu.tmp",
              dir, (unsigned long)GetCurrentProcessId(), (unsigned long)GetTickCount());
    probe[sizeof(probe) - 1] = 0;
    h = CreateFileA(probe, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    CloseHandle(h);
    DeleteFileA(probe);
    return 1;
}

static int GetLocalAppDataKpxDir (char *out, int out_size)
{
    char base[KPX_PATH_MAX];
    size_t len;

    if (!out || out_size <= 0)
        return 0;
    out[0] = 0;
    base[0] = 0;

    if (SHGetFolderPathA(NULL, CSIDL_LOCAL_APPDATA | CSIDL_FLAG_CREATE, NULL, SHGFP_TYPE_CURRENT, base) != S_OK || !base[0])
    {
        DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", base, sizeof(base));
        if (n == 0 || n >= sizeof(base))
        {
            base[0] = 0;
            n = GetEnvironmentVariableA("USERPROFILE", base, sizeof(base));
            if (n > 0 && n + 16 < sizeof(base))
                lstrcatA(base, "\\AppData\\Local");
            else
                GetTempPathA(sizeof(base), base);
        }
    }
    if (!base[0])
        return 0;
    len = strlen(base);
    while (len > 0 && (base[len - 1] == '\\' || base[len - 1] == '/'))
    {
        if (len == 3 && base[1] == ':')
            break;
        base[--len] = 0;
    }
    _snprintf(out, (size_t)out_size, "%s\\KPX", base);
    out[out_size - 1] = 0;
    return out[0] != 0;
}

static int GetFileSizeWin32 (const char *path, ULONGLONG *out_size)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!path || !path[0] || !out_size)
        return 0;
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fad))
        return 0;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        return 0;
    *out_size = (((ULONGLONG)fad.nFileSizeHigh) << 32) | (ULONGLONG)fad.nFileSizeLow;
    return 1;
}

static int RecoverZeroByteFileFromBak (const char *path)
{
    ULONGLONG sz = 0, bak_sz = 0;
    char bak_path[KPX_PATH_MAX];
    int has_main;

    if (!path || !path[0])
        return 0;
    has_main = GetFileSizeWin32(path, &sz);
    if (has_main && sz > 0)
        return 0;

    _snprintf(bak_path, sizeof(bak_path), "%s.bak", path);
    bak_path[sizeof(bak_path) - 1] = 0;
    if (!GetFileSizeWin32(bak_path, &bak_sz) || bak_sz == 0)
        return 0;

    if (CopyFileA(bak_path, path, FALSE))
        return 1;
    return 0;
}

static int AtomicCommitFileWin32 (const char *tmp_path, const char *dst_path)
{
    ULONGLONG tmp_sz = 0, dst_sz = 0;
    char bak_path[KPX_PATH_MAX];
    int attempt;

    if (!tmp_path || !dst_path || !GetFileSizeWin32(tmp_path, &tmp_sz) || tmp_sz == 0)
    {
        if (tmp_path)
            DeleteFileA(tmp_path);
        return 0;
    }

    _snprintf(bak_path, sizeof(bak_path), "%s.bak", dst_path);
    bak_path[sizeof(bak_path) - 1] = 0;
    if (GetFileSizeWin32(dst_path, &dst_sz) && dst_sz > 0)
    {
        SetFileAttributesA(bak_path, FILE_ATTRIBUTE_NORMAL);
        CopyFileA(dst_path, bak_path, FALSE);
    }

    for (attempt = 0; attempt < 6; attempt++)
    {
        DWORD err;
        if (MoveFileExA(tmp_path, dst_path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
            return 1;
        err = GetLastError();
        if (err != ERROR_SHARING_VIOLATION && err != ERROR_ACCESS_DENIED)
            break;
        if (attempt < 5)
            Sleep(25);
    }

    DeleteFileA(tmp_path);
    return 0;
}

static int SaveProfileAtomic (const kp_profile_t *prof, const char *path)
{
    char tmp_path[KPX_PATH_MAX];

    if (!prof || !path || !path[0])
        return 0;
    _snprintf(tmp_path, sizeof(tmp_path), "%s.tmp.%lu", path, (unsigned long)GetCurrentProcessId());
    tmp_path[sizeof(tmp_path) - 1] = 0;
    DeleteFileA(tmp_path);
    if (!KP_ProfileSave(prof, tmp_path))
    {
        DeleteFileA(tmp_path);
        return 0;
    }
    return AtomicCommitFileWin32(tmp_path, path);
}

static int LoadProfileWithRecovery (kp_profile_t *prof, const char *path)
{
    ULONGLONG sz = 0;
    char bak_path[KPX_PATH_MAX];

    if (!prof || !path || !path[0])
        return 0;
    RecoverZeroByteFileFromBak(path);
    if (GetFileSizeWin32(path, &sz) && sz > 0)
    {
        if (KP_ProfileLoad(prof, path))
            return 1;
    }
    _snprintf(bak_path, sizeof(bak_path), "%s.bak", path);
    bak_path[sizeof(bak_path) - 1] = 0;
    if (GetFileSizeWin32(bak_path, &sz) && sz > 0)
        return KP_ProfileLoad(prof, bak_path);
    return 0;
}

static int IsSeparateInstallDir (void)
{
    char ldir[KPX_PATH_MAX], lnorm[KPX_PATH_MAX], gnorm[KPX_PATH_MAX];

    if (!g_game_root[0])
        return 0;
    GetLauncherDir(ldir, sizeof(ldir));
    if (!NormalizeDirForCompare(ldir, lnorm, sizeof(lnorm)))
        return 0;
    if (!NormalizeDirForCompare(g_game_root, gnorm, sizeof(gnorm)))
        return 0;
    return lstrcmpiA(lnorm, gnorm) != 0;
}

/*
 * Resolve the effective writable directory for configs, profiles, and kp_writedir.
 * Returns 1 when kp_writedir must be passed to kingpin_kpx.exe (separate folder OR
 * read-only basedir/launcher_dir such as non-admin Steam Program Files (x86)),
 * or 0 when g_game_root itself is writable and used in-place.
 */
static int ResolveEffectiveWriteDir (char *out, int out_size, int create_dirs)
{
    char ldir[KPX_PATH_MAX];

    if (!out || out_size <= 0)
        return 0;
    out[0] = 0;

    if (IsSeparateInstallDir())
    {
        GetLauncherDir(ldir, sizeof(ldir));
        if (IsDirWritable(ldir))
        {
            lstrcpynA(out, ldir, out_size);
            return 1;
        }
        if (GetLocalAppDataKpxDir(out, out_size))
        {
            if (create_dirs)
                EnsureDirTree(out);
            return 1;
        }
        lstrcpynA(out, ldir, out_size);
        return 1;
    }

    if (g_game_root[0] && IsDirWritable(g_game_root))
    {
        lstrcpynA(out, g_game_root, out_size);
        return 0;
    }

    if (GetLocalAppDataKpxDir(out, out_size))
    {
        if (create_dirs)
            EnsureDirTree(out);
        return 1;
    }

    lstrcpynA(out, g_game_root, out_size);
    return 0;
}

static void GetProfileRootDir (char *out, int out_size)
{
    ResolveEffectiveWriteDir(out, out_size, 0);
}

static void GetLauncherIniWritePath (char *out, int out_size)
{
    char dir[KPX_PATH_MAX];

    GetLauncherDir(dir, sizeof(dir));
    if (!IsDirWritable(dir))
    {
        if (GetLocalAppDataKpxDir(dir, sizeof(dir)))
            EnsureDirTree(dir);
    }
    _snprintf(out, (size_t)out_size, "%s\\kpx_launcher.ini", dir);
    out[out_size - 1] = 0;
}

static int IsPosixPathStr (const char *p)
{
    return (p && p[0] == '/') ? 1 : 0;
}

static void TrimIniStr (char *s)
{
    char *p = s;
    size_t len;
    if (!s)
        return;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
        p++;
    if (p != s)
        memmove(s, p, strlen(p) + 1);
    len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' || s[len - 1] == '\r' || s[len - 1] == '\n'))
        s[--len] = 0;
}

static void SaveLauncherGameRoot (void)
{
    char ini[KPX_PATH_MAX], tmp[KPX_PATH_MAX], probe[KPX_PATH_MAX];
    int valid_root = 0;
    FILE *f;

    if (g_game_root[0])
    {
        _snprintf(probe, sizeof(probe), "%s\\main", g_game_root);
        probe[sizeof(probe) - 1] = 0;
        if (DirExists(probe))
            valid_root = 1;
    }

    GetLauncherIniWritePath(ini, sizeof(ini));
    _snprintf(tmp, sizeof(tmp), "%s.tmp.%lu", ini, (unsigned long)GetCurrentProcessId());
    tmp[sizeof(tmp) - 1] = 0;

    f = fopen(tmp, "w");
    if (f)
    {
        int ok;
        fprintf(f, "[launcher]\n");
        fprintf(f, "game_root=%s\n", valid_root ? g_game_root : "");
        if (valid_root)
            fprintf(f, "game_root_win=%s\n", g_game_root);
        if (g_saved_linux_game_root[0])
            fprintf(f, "game_root_linux=%s\n", g_saved_linux_game_root);
        if (g_latest_ver[0])
            fprintf(f, "latest_version=%s\n", g_latest_ver);
        fprintf(f, "auto_update=%d\n", g_auto_update ? 1 : 0);
        fprintf(f, "beta_branch=%d\n", g_beta_branch ? 1 : 0);
        if (g_installed_beta_sha[0])
            fprintf(f, "installed_beta_sha=%s\n", g_installed_beta_sha);
        fprintf(f, "close_after_launch=%d\n", g_close_after_launch ? 1 : 0);
        if (g_saved_linux_runner[0])
            fprintf(f, "runner=%s\n", g_saved_linux_runner);
        if (g_saved_linux_custom_runner[0])
            fprintf(f, "custom_runner=%s\n", g_saved_linux_custom_runner);
        ok = (fflush(f) == 0 && !ferror(f));
        if (fclose(f) != 0)
            ok = 0;
        if (ok)
            AtomicCommitFileWin32(tmp, ini);
        else
            DeleteFileA(tmp);
    }
}

static int ParseLauncherIniFile (const char *ini_path, char *out, int out_size)
{
    char line[KPX_PATH_MAX + 128], cand_root[KPX_PATH_MAX], cand_win[KPX_PATH_MAX], probe[KPX_PATH_MAX];
    char section[64];
    FILE *f;
    int saw_kv_or_sec = 0;

    if (!ini_path || !ini_path[0])
        return 0;
    RecoverZeroByteFileFromBak(ini_path);
    f = fopen(ini_path, "r");
    if (!f)
        return 0;

    cand_root[0] = 0;
    cand_win[0] = 0;
    section[0] = 0;

    while (fgets(line, sizeof(line), f))
    {
        char *eq;
        size_t len;

        TrimIniStr(line);
        if (!line[0] || line[0] == '#' || line[0] == ';' || (line[0] == '/' && line[1] == '/'))
            continue;

        len = strlen(line);
        if (line[0] == '[' && len >= 3 && line[len - 1] == ']')
        {
            size_t slen = len - 2;
            if (slen >= sizeof(section)) slen = sizeof(section) - 1;
            memcpy(section, line + 1, slen);
            section[slen] = 0;
            TrimIniStr(section);
            saw_kv_or_sec = 1;
            continue;
        }

        eq = strchr(line, '=');
        if (!eq)
        {
            /* Legacy Windows format: bare game root path on line 1 */
            if (!saw_kv_or_sec)
            {
                if (IsPosixPathStr(line))
                    lstrcpynA(g_saved_linux_game_root, line, sizeof(g_saved_linux_game_root));
                else
                    lstrcpynA(cand_root, line, sizeof(cand_root));
            }
            continue;
        }

        saw_kv_or_sec = 1;
        {
            char key[64], val[KPX_PATH_MAX];
            size_t klen = (size_t)(eq - line), vlen;
            if (klen >= sizeof(key)) klen = sizeof(key) - 1;
            memcpy(key, line, klen);
            key[klen] = 0;
            TrimIniStr(key);

            lstrcpynA(val, eq + 1, sizeof(val));
            TrimIniStr(val);
            vlen = strlen(val);
            if (vlen >= 2 && val[0] == '"' && val[vlen - 1] == '"')
            {
                memmove(val, val + 1, vlen - 2);
                val[vlen - 2] = 0;
            }

            if (section[0] &&
                _stricmp(section, "launcher") != 0 &&
                _stricmp(section, "general") != 0 &&
                _stricmp(section, "windows") != 0 &&
                _stricmp(section, "linux") != 0)
                continue;

            if (_stricmp(key, "game_root_win") == 0 && val[0])
                lstrcpynA(cand_win, val, sizeof(cand_win));
            else if (_stricmp(key, "game_root_linux") == 0 && val[0])
                lstrcpynA(g_saved_linux_game_root, val, sizeof(g_saved_linux_game_root));
            else if (_stricmp(key, "game_root") == 0 && val[0])
            {
                if (IsPosixPathStr(val))
                    lstrcpynA(g_saved_linux_game_root, val, sizeof(g_saved_linux_game_root));
                else
                    lstrcpynA(cand_root, val, sizeof(cand_root));
            }
            else if (_stricmp(key, "latest_version") == 0 &&
                     KPX_ParseSemVer(val, NULL, NULL, NULL))
                lstrcpynA(g_latest_ver, val, sizeof(g_latest_ver));
            else if (_stricmp(key, "auto_update") == 0)
                g_auto_update = (atoi(val) != 0) ? 1 : 0;
            else if (_stricmp(key, "beta_branch") == 0)
                g_beta_branch = (atoi(val) != 0) ? 1 : 0;
            else if (_stricmp(key, "installed_beta_sha") == 0 && strlen(val) == 64)
                lstrcpynA(g_installed_beta_sha, val, sizeof(g_installed_beta_sha));
            else if (_stricmp(key, "close_after_launch") == 0)
                g_close_after_launch = (atoi(val) != 0) ? 1 : 0;
            else if (_stricmp(key, "runner") == 0 && val[0])
                lstrcpynA(g_saved_linux_runner, val, sizeof(g_saved_linux_runner));
            else if (_stricmp(key, "custom_runner") == 0 && val[0])
                lstrcpynA(g_saved_linux_custom_runner, val, sizeof(g_saved_linux_custom_runner));
        }
    }
    fclose(f);

    {
        const char *chosen = cand_win[0] ? cand_win : cand_root;
        if (!chosen[0])
            return 0;
        _snprintf(probe, sizeof(probe), "%s\\main", chosen);
        probe[sizeof(probe) - 1] = 0;
        if (!DirExists(probe))
            return 0;
        lstrcpynA(out, chosen, out_size);
        return 1;
    }
}

static int LoadLauncherGameRoot (char *out, int out_size)
{
    char dir[KPX_PATH_MAX], appdir[KPX_PATH_MAX], ini[KPX_PATH_MAX], bak_ini[KPX_PATH_MAX];
    int ldir_writable;

    GetLauncherDir(dir, sizeof(dir));
    ldir_writable = IsDirWritable(dir);

    if (!ldir_writable && GetLocalAppDataKpxDir(appdir, sizeof(appdir)))
    {
        _snprintf(ini, sizeof(ini), "%s\\kpx_launcher.ini", appdir);
        ini[sizeof(ini) - 1] = 0;
        _snprintf(bak_ini, sizeof(bak_ini), "%s\\kpx_launcher.ini.bak", appdir);
        bak_ini[sizeof(bak_ini) - 1] = 0;
        if (FileExists(ini) || FileExists(bak_ini))
        {
            if (ParseLauncherIniFile(ini, out, out_size))
                return 1;
        }
    }

    _snprintf(ini, sizeof(ini), "%s\\kpx_launcher.ini", dir);
    ini[sizeof(ini) - 1] = 0;
    if (ParseLauncherIniFile(ini, out, out_size))
        return 1;

    if (ldir_writable && GetLocalAppDataKpxDir(appdir, sizeof(appdir)))
    {
        _snprintf(ini, sizeof(ini), "%s\\kpx_launcher.ini", appdir);
        ini[sizeof(ini) - 1] = 0;
        if (ParseLauncherIniFile(ini, out, out_size))
            return 1;
    }

    _snprintf(ini, sizeof(ini), "%s\\joyeuse_launcher.ini", dir);
    ini[sizeof(ini) - 1] = 0;
    return ParseLauncherIniFile(ini, out, out_size);
}

static int ResolveTargetExePath (kp_target_t target, const char *fallback_exe, char *out_path, int out_size)
{
    char launcher_dir[KPX_PATH_MAX], cand[6][KPX_PATH_MAX];
    const char *preferred = fallback_exe;
    int i, n = 0;

    GetLauncherDir(launcher_dir, sizeof(launcher_dir));

    if (target == KP_TARGET_CLIENT || target == KP_TARGET_LISTEN)
    {
        preferred = "kingpin_kpx.exe";
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kingpin_kpx.exe", launcher_dir);
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kingpin_kpx.exe", g_game_root);
    }
    else if (target == KP_TARGET_KPDED2_KPX)
    {
        preferred = "kpxded2.exe";
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kpxded2.exe", launcher_dir);
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kpxded2.exe", g_game_root);
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kpded2_kpx.exe", launcher_dir);
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kpded2_kpx.exe", g_game_root);
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kpded2.exe", launcher_dir);
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kpded2.exe", g_game_root);
    }
    else
    {
        preferred = "kpded2.exe";
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kpded2.exe", g_game_root);
        _snprintf(cand[n++], KPX_PATH_MAX, "%s\\kpded2.exe", launcher_dir);
    }

    for (i = 0; i < n; i++)
    {
        cand[i][KPX_PATH_MAX - 1] = 0;
        if (FileExists(cand[i]))
        {
            lstrcpynA(out_path, cand[i], out_size);
            return 1;
        }
    }

    _snprintf(out_path, out_size, "%s\\%s", launcher_dir, preferred);
    out_path[out_size - 1] = 0;
    return 0;
}

static void DetectInitialGameRoot (void)
{
    char cwd[KPX_PATH_MAX], probe[KPX_PATH_MAX], exe_dir[KPX_PATH_MAX];
    char *slash;

    if (LoadLauncherGameRoot(g_game_root, sizeof(g_game_root)))
        return;

    GetCurrentDirectoryA(sizeof(cwd), cwd);
    _snprintf(probe, sizeof(probe), "%s\\main", cwd);
    probe[sizeof(probe) - 1] = 0;
    if (DirExists(probe))
    {
        lstrcpynA(g_game_root, cwd, sizeof(g_game_root));
        return;
    }

    GetLauncherDir(exe_dir, sizeof(exe_dir));
    _snprintf(probe, sizeof(probe), "%s\\main", exe_dir);
    probe[sizeof(probe) - 1] = 0;
    if (DirExists(probe))
    {
        lstrcpynA(g_game_root, exe_dir, sizeof(g_game_root));
        return;
    }

    slash = strrchr(exe_dir, '\\');
    if (slash)
    {
        *slash = 0;
        _snprintf(probe, sizeof(probe), "%s\\main", exe_dir);
        probe[sizeof(probe) - 1] = 0;
        if (DirExists(probe))
        {
            lstrcpynA(g_game_root, exe_dir, sizeof(g_game_root));
            return;
        }
    }

    {
        static const char *std_roots[] = {
            "C:\\Program Files (x86)\\Steam\\steamapps\\common\\Kingpin",
            "C:\\Program Files\\Steam\\steamapps\\common\\Kingpin",
            "C:\\GOG Games\\Kingpin",
            "C:\\Games\\Kingpin",
            "C:\\Kingpin",
            "D:\\Games\\Kingpin",
            "D:\\SteamLibrary\\steamapps\\common\\Kingpin",
            NULL
        };
        int i;
        for (i = 0; std_roots[i]; i++)
        {
            _snprintf(probe, sizeof(probe), "%s\\main", std_roots[i]);
            probe[sizeof(probe) - 1] = 0;
            if (DirExists(probe))
            {
                lstrcpynA(g_game_root, std_roots[i], sizeof(g_game_root));
                return;
            }
        }
    }

    lstrcpynA(g_game_root, cwd, sizeof(g_game_root));
}

static void ActiveProfilePath (char *out, int out_size, char *out_rel, int rel_size, int create_dirs)
{
    const char *base = (g_prof.gamedir[0]) ? g_prof.gamedir : "main";
    char prof_root[KPX_PATH_MAX], dir[KPX_PATH_MAX], main_probe[KPX_PATH_MAX];

    ResolveEffectiveWriteDir(prof_root, sizeof(prof_root), create_dirs);
    _snprintf(dir, sizeof(dir), "%s\\%s\\profiles", prof_root, base);
    dir[sizeof(dir) - 1] = 0;
    if (create_dirs)
    {
        _snprintf(main_probe, sizeof(main_probe), "%s\\main", g_game_root);
        main_probe[sizeof(main_probe) - 1] = 0;
        if (DirExists(main_probe))
            EnsureDirTree(dir);
    }

    _snprintf(out, out_size, "%s\\active.cfg", dir);
    out[out_size - 1] = 0;
    if (out_rel && rel_size > 0)
    {
        _snprintf(out_rel, rel_size, "profiles/active.cfg");
        out_rel[rel_size - 1] = 0;
    }
}

static void RecordActiveProfileMtime (void);

static void SaveLauncherStateProfile (void)
{
    char prof_root[KPX_PATH_MAX], main_dir[KPX_PATH_MAX], prof_dir[KPX_PATH_MAX], prof_file[KPX_PATH_MAX];
    const char *base = (g_prof.gamedir[0]) ? g_prof.gamedir : "main";

    if (!g_game_root[0])
        return;
    _snprintf(main_dir, sizeof(main_dir), "%s\\main", g_game_root);
    main_dir[sizeof(main_dir) - 1] = 0;
    if (!DirExists(main_dir))
        return;

    ResolveEffectiveWriteDir(prof_root, sizeof(prof_root), 1);
    _snprintf(prof_dir, sizeof(prof_dir), "%s\\main\\profiles", prof_root);
    prof_dir[sizeof(prof_dir) - 1] = 0;
    EnsureDirTree(prof_dir);
    _snprintf(prof_file, sizeof(prof_file), "%s\\active.cfg", prof_dir);
    prof_file[sizeof(prof_file) - 1] = 0;
    SaveProfileAtomic(&g_prof, prof_file);

    if (lstrcmpiA(base, "main") != 0)
    {
        char mod_dir[KPX_PATH_MAX];
        _snprintf(mod_dir, sizeof(mod_dir), "%s\\%s", g_game_root, base);
        mod_dir[sizeof(mod_dir) - 1] = 0;
        if (DirExists(mod_dir))
        {
            _snprintf(prof_dir, sizeof(prof_dir), "%s\\%s\\profiles", prof_root, base);
            prof_dir[sizeof(prof_dir) - 1] = 0;
            EnsureDirTree(prof_dir);
            _snprintf(prof_file, sizeof(prof_file), "%s\\active.cfg", prof_dir);
            prof_file[sizeof(prof_file) - 1] = 0;
            SaveProfileAtomic(&g_prof, prof_file);
        }
    }
    g_prof_dirty = 0;
    RecordActiveProfileMtime();
}

static void ScanProfilesUnderRoot (const char *root, char *best_path, int best_size, FILETIME *best_ft, int *have_best)
{
    char probe[KPX_PATH_MAX], pat[KPX_PATH_MAX];
    WIN32_FILE_ATTRIBUTE_DATA fad;
    WIN32_FIND_DATAA fd;
    HANDLE h;

    if (!root || !root[0])
        return;

    _snprintf(probe, sizeof(probe), "%s\\main\\profiles\\active.cfg", root);
    probe[sizeof(probe) - 1] = 0;
    if (GetFileAttributesExA(probe, GetFileExInfoStandard, &fad) &&
        !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
    {
        if (!*have_best || CompareFileTime(&fad.ftLastWriteTime, best_ft) > 0)
        {
            lstrcpynA(best_path, probe, best_size);
            *best_ft = fad.ftLastWriteTime;
            *have_best = 1;
        }
    }

    _snprintf(pat, sizeof(pat), "%s\\*", root);
    pat[sizeof(pat) - 1] = 0;
    h = FindFirstFileA(pat, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                fd.cFileName[0] != '.' &&
                lstrcmpiA(fd.cFileName, "main") != 0)
            {
                _snprintf(probe, sizeof(probe), "%s\\%s\\profiles\\active.cfg", root, fd.cFileName);
                probe[sizeof(probe) - 1] = 0;
                if (GetFileAttributesExA(probe, GetFileExInfoStandard, &fad) &&
                    !(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
                {
                    if (!*have_best || CompareFileTime(&fad.ftLastWriteTime, best_ft) > 0)
                    {
                        lstrcpynA(best_path, probe, best_size);
                        *best_ft = fad.ftLastWriteTime;
                        *have_best = 1;
                    }
                }
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
}

static int GetNewestActiveProfileInfo (char *best_path, int best_size, FILETIME *best_ft)
{
    char prof_root[KPX_PATH_MAX], pnorm[KPX_PATH_MAX], gnorm[KPX_PATH_MAX];
    int have_best = 0;

    if (!best_path || best_size <= 0 || !best_ft)
        return 0;
    best_path[0] = 0;
    memset(best_ft, 0, sizeof(*best_ft));

    GetProfileRootDir(prof_root, sizeof(prof_root));
    if (prof_root[0])
        ScanProfilesUnderRoot(prof_root, best_path, best_size, best_ft, &have_best);

    /* Read-only migration fallback if upgrading or launching from read-only Steam basedir */
    if (!have_best && g_game_root[0])
    {
        NormalizeDirForCompare(prof_root, pnorm, sizeof(pnorm));
        NormalizeDirForCompare(g_game_root, gnorm, sizeof(gnorm));
        if (lstrcmpiA(pnorm, gnorm) != 0)
            ScanProfilesUnderRoot(g_game_root, best_path, best_size, best_ft, &have_best);
    }
    return have_best;
}

static void RecordActiveProfileMtime (void)
{
    char best_path[KPX_PATH_MAX];
    FILETIME ft;

    if (GetNewestActiveProfileInfo(best_path, sizeof(best_path), &ft))
    {
        g_active_prof_mtime = ft;
        g_have_active_prof_mtime = 1;
    }
    else
    {
        memset(&g_active_prof_mtime, 0, sizeof(g_active_prof_mtime));
        g_have_active_prof_mtime = 0;
    }
}

static void LoadStartupProfile (void)
{
    char best_path[KPX_PATH_MAX];
    FILETIME best_ft;
    int have_best = 0;

    KP_ProfileInitPreset(&g_prof, KP_PRESET_EXT_FULL, KP_TARGET_CLIENT);
    have_best = GetNewestActiveProfileInfo(best_path, sizeof(best_path), &best_ft);

    if (have_best)
        LoadProfileWithRecovery(&g_prof, best_path);
    if (g_prof.target == KP_TARGET_CLIENT && g_prof.maxclients <= 1)
        g_prof.maxclients = 32;
    g_prof_dirty = 0;
    if (have_best)
    {
        g_active_prof_mtime = best_ft;
        g_have_active_prof_mtime = 1;
    }
    else
    {
        memset(&g_active_prof_mtime, 0, sizeof(g_active_prof_mtime));
        g_have_active_prof_mtime = 0;
    }
}

static int CmpBaseModNames (const void *a, const void *b)
{
    return lstrcmpiA((const char *)a, (const char *)b);
}

static void PopulateGameplayBases (void)
{
    HWND cmb = GetDlgItem(g_hwnd, ID_CMB_BASE);
    WIN32_FIND_DATAA fd;
    HANDLE h;
    char pattern[KPX_PATH_MAX];
    char mods[128][64];
    int nmods = 0, i, sel = 0, idx;

    SendMessageA(cmb, CB_RESETCONTENT, 0, 0);
    SendMessageA(cmb, CB_ADDSTRING, 0, (LPARAM)"main");

    _snprintf(pattern, sizeof(pattern), "%s\\*", g_game_root);
    pattern[sizeof(pattern) - 1] = 0;
    h = FindFirstFileA(pattern, &fd);
    if (h != INVALID_HANDLE_VALUE)
    {
        do
        {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                fd.cFileName[0] != '.' &&
                lstrcmpiA(fd.cFileName, "main") != 0 &&
                nmods < 128)
            {
                char dll[KPX_PATH_MAX], kpxdll[KPX_PATH_MAX];
                _snprintf(dll, sizeof(dll), "%s\\%s\\gamex86.dll", g_game_root, fd.cFileName);
                dll[sizeof(dll) - 1] = 0;
                _snprintf(kpxdll, sizeof(kpxdll), "%s\\%s\\gamex86_kpx.dll", g_game_root, fd.cFileName);
                kpxdll[sizeof(kpxdll) - 1] = 0;
                if (FileExists(dll) || FileExists(kpxdll) ||
                    lstrcmpiA(fd.cFileName, "mmod") == 0 ||
                    lstrcmpiA(fd.cFileName, "crash") == 0)
                {
                    lstrcpynA(mods[nmods], fd.cFileName, sizeof(mods[nmods]));
                    nmods++;
                }
            }
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }

    if (nmods > 1)
        qsort(mods, (size_t)nmods, sizeof(mods[0]), CmpBaseModNames);
    for (i = 0; i < nmods; i++)
        SendMessageA(cmb, CB_ADDSTRING, 0, (LPARAM)mods[i]);

    if (g_prof.gamedir[0])
    {
        idx = (int)SendMessageA(cmb, CB_FINDSTRINGEXACT, (WPARAM)-1, (LPARAM)g_prof.gamedir);
        if (idx != CB_ERR)
            sel = idx;
        else
            sel = (int)SendMessageA(cmb, CB_ADDSTRING, 0, (LPARAM)g_prof.gamedir);
    }
    SendMessageA(cmb, CB_SETCURSEL, (WPARAM)sel, 0);
}

static int HasModAssetsInRoot (const char *root, const char *rel)
{
	char probe[KPX_PATH_MAX], pat[KPX_PATH_MAX];
	WIN32_FIND_DATAA fd;
	HANDLE h;
	static const char *subdirs[] = { "maps", "models", "textures", "sound", "pics", "players", "env", "sprites", NULL };
	int i;

	_snprintf(probe, sizeof(probe), "%s\\%s\\ragdoll.rgt", root, rel);
	probe[sizeof(probe) - 1] = 0;
	if (FileExists(probe))
		return 1;
	_snprintf(probe, sizeof(probe), "%s\\%s\\clientfiles.txt", root, rel);
	probe[sizeof(probe) - 1] = 0;
	if (FileExists(probe))
		return 1;
	_snprintf(pat, sizeof(pat), "%s\\%s\\pak*.pak", root, rel);
	pat[sizeof(pat) - 1] = 0;
	h = FindFirstFileA(pat, &fd);
	if (h != INVALID_HANDLE_VALUE)
	{
		FindClose(h);
		return 1;
	}
	for (i = 0; subdirs[i]; i++)
	{
		_snprintf(probe, sizeof(probe), "%s\\%s\\%s", root, rel, subdirs[i]);
		probe[sizeof(probe) - 1] = 0;
		if (DirExists(probe))
			return 1;
	}
	return 0;
}

static int RvaToFileOffset (const IMAGE_NT_HEADERS32 *nt, size_t file_size, DWORD rva, size_t *out_off)
{
	const IMAGE_SECTION_HEADER *sec;
	WORD i;

	if (!nt || !out_off)
		return 0;
	sec = IMAGE_FIRST_SECTION(nt);
	if ((const unsigned char *)(sec + nt->FileHeader.NumberOfSections) > ((const unsigned char *)nt) + sizeof(IMAGE_NT_HEADERS32) + 4096)
		return 0;
	for (i = 0; i < nt->FileHeader.NumberOfSections; i++)
	{
		DWORD va = sec[i].VirtualAddress;
		DWORD vsize = sec[i].Misc.VirtualSize;
		DWORD rsize = sec[i].SizeOfRawData;
		DWORD span = (vsize > rsize) ? vsize : rsize;
		if (rva >= va && rva < va + span)
		{
			size_t off = (size_t)sec[i].PointerToRawData + (size_t)(rva - va);
			if (off < file_size)
			{
				*out_off = off;
				return 1;
			}
			return 0;
		}
	}
	return 0;
}

static int PeDllExportsSymbol (const char *dll_path, const char *symbol)
{
	FILE *f;
	long sz;
	size_t file_size, exp_off, names_off;
	unsigned char *buf;
	const IMAGE_DOS_HEADER *dos;
	const IMAGE_NT_HEADERS32 *nt;
	const IMAGE_EXPORT_DIRECTORY *exp_dir;
	const DWORD *name_rvas;
	DWORD exp_rva, exp_sz, i;
	int found = 0;

	if (!dll_path || !symbol || !symbol[0])
		return 0;
	f = fopen(dll_path, "rb");
	if (!f)
		return 0;
	if (fseek(f, 0, SEEK_END) != 0)
	{
		fclose(f);
		return 0;
	}
	sz = ftell(f);
	if (sz <= 0 || sz > 32 * 1024 * 1024)
	{
		fclose(f);
		return 0;
	}
	file_size = (size_t)sz;
	if (fseek(f, 0, SEEK_SET) != 0)
	{
		fclose(f);
		return 0;
	}
	buf = (unsigned char *)malloc(file_size);
	if (!buf)
	{
		fclose(f);
		return 0;
	}
	if (fread(buf, 1, file_size, f) != file_size)
	{
		free(buf);
		fclose(f);
		return 0;
	}
	fclose(f);

	if (file_size < sizeof(IMAGE_DOS_HEADER))
		goto done;
	dos = (const IMAGE_DOS_HEADER *)buf;
	if (dos->e_magic != IMAGE_DOS_SIGNATURE || dos->e_lfanew < (LONG)sizeof(IMAGE_DOS_HEADER))
		goto done;
	if ((size_t)dos->e_lfanew + sizeof(IMAGE_NT_HEADERS32) > file_size)
		goto done;

	nt = (const IMAGE_NT_HEADERS32 *)(buf + dos->e_lfanew);
	if (nt->Signature != IMAGE_NT_SIGNATURE ||
		nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR32_MAGIC ||
		nt->OptionalHeader.NumberOfRvaAndSizes <= IMAGE_DIRECTORY_ENTRY_EXPORT)
		goto done;
	if ((size_t)dos->e_lfanew + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER) +
		nt->FileHeader.SizeOfOptionalHeader +
		(size_t)nt->FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER) > file_size)
		goto done;

	exp_rva = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].VirtualAddress;
	exp_sz = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXPORT].Size;
	if (!exp_rva || !exp_sz)
		goto done;
	if (!RvaToFileOffset(nt, file_size, exp_rva, &exp_off) ||
		exp_off + sizeof(IMAGE_EXPORT_DIRECTORY) > file_size)
		goto done;

	exp_dir = (const IMAGE_EXPORT_DIRECTORY *)(buf + exp_off);
	if (!exp_dir->NumberOfNames || !exp_dir->AddressOfNames)
		goto done;
	if (!RvaToFileOffset(nt, file_size, exp_dir->AddressOfNames, &names_off))
		goto done;
	if ((size_t)exp_dir->NumberOfNames > (file_size - names_off) / sizeof(DWORD))
		goto done;

	name_rvas = (const DWORD *)(buf + names_off);
	for (i = 0; i < exp_dir->NumberOfNames; i++)
	{
		size_t name_off, k;
		if (!RvaToFileOffset(nt, file_size, name_rvas[i], &name_off))
			continue;
		for (k = name_off; k < file_size && buf[k] != 0; k++)
			;
		if (k < file_size && strcmp((const char *)(buf + name_off), symbol) == 0)
		{
			found = 1;
			break;
		}
	}

done:
	free(buf);
	return found;
}

static int HasSideBySideKpxGameDll (void)
{
	char ldir[KPX_PATH_MAX], path[KPX_PATH_MAX];

	GetLauncherDir(ldir, sizeof(ldir));
	_snprintf(path, sizeof(path), "%s\\gamex86_kpx.dll", ldir);
	path[sizeof(path) - 1] = 0;
	if (PeDllExportsSymbol(path, "GetGameAPIEx"))
		return 1;

	if (g_game_root[0])
	{
		_snprintf(path, sizeof(path), "%s\\gamex86_kpx.dll", g_game_root);
		path[sizeof(path) - 1] = 0;
		if (PeDllExportsSymbol(path, "GetGameAPIEx"))
			return 1;
	}
	return 0;
}

static int IsBaseKpxCompatible (const char *base, kp_target_t target, int *used_sidebyside)
{
	const char *b = (base && base[0]) ? base : "main";
	int is_ded = (target == KP_TARGET_KPDED2_KPX || target == KP_TARGET_KPDED2_STOCK);
	char gdll[KPX_PATH_MAX];

	if (used_sidebyside)
		*used_sidebyside = 0;

	if (lstrcmpiA(b, "main") == 0 && !is_ded && HasSideBySideKpxGameDll())
	{
		if (used_sidebyside)
			*used_sidebyside = 1;
		return 1;
	}

	_snprintf(gdll, sizeof(gdll), "%s\\%s\\gamex86_kpx.dll", g_game_root, b);
	gdll[sizeof(gdll) - 1] = 0;
	if (FileExists(gdll) && PeDllExportsSymbol(gdll, "GetGameAPIEx"))
	{
		if (used_sidebyside)
			*used_sidebyside = 1;
		return 1;
	}

	_snprintf(gdll, sizeof(gdll), "%s\\%s\\gamex86.dll", g_game_root, b);
	gdll[sizeof(gdll) - 1] = 0;
	return FileExists(gdll) && PeDllExportsSymbol(gdll, "GetGameAPIEx");
}

static const char *ClassifyModLayer (const char *rel)
{
	char rel_win[64], plug[KPX_PATH_MAX], gdll[KPX_PATH_MAX], ldir[KPX_PATH_MAX];
	char *slash;
	int i, has_plug = 0, has_game = 0, has_assets = 0;

	lstrcpynA(rel_win, rel, sizeof(rel_win));
	for (i = 0; rel_win[i]; i++)
		if (rel_win[i] == '/') rel_win[i] = '\\';

	_snprintf(plug, sizeof(plug), "%s\\%s\\sv_plugin.dll", g_game_root, rel_win);
	plug[sizeof(plug) - 1] = 0;
	if (FileExists(plug))
		has_plug = 1;
	else
	{
		GetModuleFileNameA(NULL, ldir, sizeof(ldir));
		slash = strrchr(ldir, '\\');
		if (slash)
		{
			*slash = 0;
			_snprintf(plug, sizeof(plug), "%s\\%s\\sv_plugin.dll", ldir, rel_win);
			plug[sizeof(plug) - 1] = 0;
			if (FileExists(plug))
				has_plug = 1;
		}
	}

	_snprintf(gdll, sizeof(gdll), "%s\\%s\\gamex86.dll", g_game_root, rel_win);
	gdll[sizeof(gdll) - 1] = 0;
	if (FileExists(gdll))
		has_game = 1;

	has_assets = HasModAssetsInRoot(g_game_root, rel_win);
	if (has_plug && has_assets)
		return "Assets + Plugin";
	if (has_plug)
		return "Plugin";
	if (has_game)
		return "Game Mod";
	return "Assets";
}

static const char *ClassifyModKpx (const char *rel)
{
	char rel_win[64], gdll[KPX_PATH_MAX];
	int i;

	lstrcpynA(rel_win, rel, sizeof(rel_win));
	for (i = 0; rel_win[i]; i++)
		if (rel_win[i] == '/') rel_win[i] = '\\';

	_snprintf(gdll, sizeof(gdll), "%s\\%s\\gamex86.dll", g_game_root, rel_win);
	gdll[sizeof(gdll) - 1] = 0;
	if (FileExists(gdll))
		return PeDllExportsSymbol(gdll, "GetGameAPIEx") ? "Yes (KPX)" : "No (Retail DLL)";
	return "Yes (Any)";
}

static int ReadModIniContributor (const char *path, char *out, int out_size)
{
	FILE *f;
	char line[256];

	f = fopen(path, "r");
	if (!f)
		return 0;
	while (fgets(line, sizeof(line), f))
	{
		char *p = line;
		char *val = NULL;
		size_t len;

		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '#' || *p == ';' || (*p == '/' && p[1] == '/'))
			continue;
		if (_strnicmp(p, "contributor", 11) == 0)
			val = p + 11;
		else if (_strnicmp(p, "author", 6) == 0)
			val = p + 6;
		else
			continue;
		while (*val == ' ' || *val == '\t')
			val++;
		if (*val != '=' && *val != ':')
			continue;
		val++;
		while (*val == ' ' || *val == '\t')
			val++;
		len = strlen(val);
		while (len > 0 && (val[len - 1] == '\r' || val[len - 1] == '\n' || val[len - 1] == ' ' || val[len - 1] == '\t'))
			val[--len] = 0;
		if (len >= 2 && val[0] == '"' && val[len - 1] == '"')
		{
			val[len - 1] = 0;
			val++;
		}
		if (val[0])
		{
			lstrcpynA(out, val, out_size);
			fclose(f);
			return 1;
		}
	}
	fclose(f);
	return 0;
}

static const char *ClassifyModContributor (const char *rel, char *buf, int buf_size)
{
	static const struct {
		const char *name;
		const char *contributor;
	} known_mods[] = {
		{ "main",               "Xatrix Entertainment" },
		{ "ragdoll",            "Joyeuse" },
		{ "joy",                "Joyeuse" },
		{ "joy-report",         "Joyeuse" },
		{ "joytest00",          "Joyeuse" },
		{ "compbots_39joy",     "Hypo_v8 / Joyeuse" },
		{ "compbots_39joytest", "Hypo_v8 / Joyeuse" },
		{ "botmatch",           "Hypo_v8" },
		{ "mmod",               "Monkey Harris, Tical, Snap" },
		{ "ec",                 "Monkey Harris, Tical, Snap" },
		{ "ctf",                "Captain Death" },
		{ "ctf_halloween",      "Captain Death / FREDZ" },
		{ "ctf_xmas",           "Captain Death / FREDZ" },
		{ "power2",             "Captain Death" },
		{ "crash",              "TRAM Design / Monkey Harris" },
		{ "crash_classic",      "TRAM Design / Monkey Harris" },
		{ "crash_xmas",         "TRAM Design / Monkey Harris" },
		{ "xmas",               "FREDZ / Monkey Harris" },
		{ "easter",             "FREDZ" },
		{ "halloween",          "FREDZ" },
		{ "coop",               "FREDZ" },
		{ "thugfloor",          "FREDZ & Hypo_v8" },
		{ "thugfloorhw",        "FREDZ & Hypo_v8" },
		{ "thugfloorxmas",      "FREDZ & Hypo_v8" },
		{ "speedway",           "Frank Petersen & Hexed[AD]" },
		{ "jackbots",           "AliasConradColdwood" },
		{ "gunsnthugs",         "Shellcracker" },
		{ "gunrace",            "Goat & Hypo_v8" },
		{ "killapin",           "Monkey Harris" },
		{ NULL, NULL }
	};
	char rel_win[64], ini_path[KPX_PATH_MAX];
	const char *base, *sl1, *sl2;
	int i;

	if (!rel || !rel[0])
		return "-";

	lstrcpynA(rel_win, rel, sizeof(rel_win));
	for (i = 0; rel_win[i]; i++)
		if (rel_win[i] == '/') rel_win[i] = '\\';

	if (buf && buf_size > 0)
	{
		_snprintf(ini_path, sizeof(ini_path), "%s\\%s\\kpx_mod.ini", g_game_root, rel_win);
		ini_path[sizeof(ini_path) - 1] = 0;
		if (ReadModIniContributor(ini_path, buf, buf_size))
			return buf;
		_snprintf(ini_path, sizeof(ini_path), "%s\\%s\\mod.ini", g_game_root, rel_win);
		ini_path[sizeof(ini_path) - 1] = 0;
		if (ReadModIniContributor(ini_path, buf, buf_size))
			return buf;
	}

	base = rel;
	sl1 = strrchr(rel, '/');
	sl2 = strrchr(rel, '\\');
	if (sl1 && (!sl2 || sl1 > sl2))
		base = sl1 + 1;
	else if (sl2)
		base = sl2 + 1;

	for (i = 0; known_mods[i].name; i++)
	{
		if (lstrcmpiA(base, known_mods[i].name) == 0)
			return known_mods[i].contributor;
	}
	if (_strnicmp(base, "compbots", 8) == 0)
		return "Hypo_v8";
	return "-";
}

static void AddDiscoveredModLayer (const char *rel)
{
	int i;

	for (i = 0; i < g_prof.num_packs; i++)
	{
		if (lstrcmpiA(g_prof.pack_dirs[i], rel) == 0)
			return;
	}
	if (g_prof.num_packs < KP_MAX_PACKS)
	{
		lstrcpynA(g_prof.pack_dirs[g_prof.num_packs], rel, sizeof(g_prof.pack_dirs[0]));
		g_prof.pack_enabled[g_prof.num_packs] = 0;
		g_prof.num_packs++;
	}
}

static void SortModLayers (void)
{
	int i, j, n, custom_enabled_order = 0;
	const char *prev_enabled = NULL;

	n = g_prof.num_packs;
	if (n > KP_MAX_PACKS)
		n = KP_MAX_PACKS;
	if (n <= 1)
		return;

	for (i = 0; i < n; i++)
	{
		if (g_prof.pack_enabled[i])
		{
			if (prev_enabled && lstrcmpiA(prev_enabled, g_prof.pack_dirs[i]) > 0)
			{
				custom_enabled_order = 1;
				break;
			}
			prev_enabled = g_prof.pack_dirs[i];
		}
	}

	if (!custom_enabled_order)
	{
		for (i = 1; i < n; i++)
		{
			char dir[64];
			unsigned char en = g_prof.pack_enabled[i];
			lstrcpynA(dir, g_prof.pack_dirs[i], sizeof(dir));
			j = i - 1;
			while (j >= 0 && lstrcmpiA(g_prof.pack_dirs[j], dir) > 0)
			{
				lstrcpynA(g_prof.pack_dirs[j + 1], g_prof.pack_dirs[j], sizeof(g_prof.pack_dirs[0]));
				g_prof.pack_enabled[j + 1] = g_prof.pack_enabled[j];
				j--;
			}
			lstrcpynA(g_prof.pack_dirs[j + 1], dir, sizeof(g_prof.pack_dirs[0]));
			g_prof.pack_enabled[j + 1] = en;
		}
	}
	else
	{
		static char dirs[KP_MAX_PACKS][64];
		static unsigned char en[KP_MAX_PACKS];
		int n_en = 0, n_dis = 0;

		for (i = 0; i < n; i++)
		{
			if (g_prof.pack_enabled[i])
			{
				lstrcpynA(dirs[n_en], g_prof.pack_dirs[i], sizeof(dirs[0]));
				en[n_en] = 1;
				n_en++;
			}
		}
		for (i = 0; i < n; i++)
		{
			if (!g_prof.pack_enabled[i])
			{
				lstrcpynA(dirs[n_en + n_dis], g_prof.pack_dirs[i], sizeof(dirs[0]));
				en[n_en + n_dis] = 0;
				n_dis++;
			}
		}
		for (i = n_en + 1; i < n_en + n_dis; i++)
		{
			char dir[64];
			lstrcpynA(dir, dirs[i], sizeof(dir));
			j = i - 1;
			while (j >= n_en && lstrcmpiA(dirs[j], dir) > 0)
			{
				lstrcpynA(dirs[j + 1], dirs[j], sizeof(dirs[0]));
				j--;
			}
			lstrcpynA(dirs[j + 1], dir, sizeof(dirs[0]));
		}
		for (i = 0; i < n; i++)
		{
			lstrcpynA(g_prof.pack_dirs[i], dirs[i], sizeof(g_prof.pack_dirs[0]));
			g_prof.pack_enabled[i] = en[i];
		}
	}
}

static void ScanPackFolder (void)
{
	WIN32_FIND_DATAA fd;
	HANDLE h;
	char pattern[KPX_PATH_MAX];

	_snprintf(pattern, sizeof(pattern), "%s\\packs\\*", g_game_root);
	pattern[sizeof(pattern) - 1] = 0;
	h = FindFirstFileA(pattern, &fd);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
		{
			if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.')
			{
				char rel[64];
				_snprintf(rel, sizeof(rel), "packs/%s", fd.cFileName);
				rel[sizeof(rel) - 1] = 0;
				AddDiscoveredModLayer(rel);
			}
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}

	_snprintf(pattern, sizeof(pattern), "%s\\*", g_game_root);
	pattern[sizeof(pattern) - 1] = 0;
	h = FindFirstFileA(pattern, &fd);
	if (h != INVALID_HANDLE_VALUE)
	{
		do
		{
			if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && fd.cFileName[0] != '.')
			{
				char plug[KPX_PATH_MAX], gdll[KPX_PATH_MAX], kpxdll[KPX_PATH_MAX];
				if (lstrcmpiA(fd.cFileName, "main") == 0 ||
					lstrcmpiA(fd.cFileName, "packs") == 0 ||
					lstrcmpiA(fd.cFileName, "profiles") == 0 ||
					lstrcmpiA(fd.cFileName, "save") == 0 ||
					lstrcmpiA(fd.cFileName, "scrnshot") == 0 ||
					lstrcmpiA(fd.cFileName, "demos") == 0 ||
					_strnicmp(fd.cFileName, "build", 5) == 0 ||
					(g_prof.gamedir[0] && lstrcmpiA(fd.cFileName, g_prof.gamedir) == 0))
					continue;
				_snprintf(plug, sizeof(plug), "%s\\%s\\sv_plugin.dll", g_game_root, fd.cFileName);
				plug[sizeof(plug) - 1] = 0;
				_snprintf(gdll, sizeof(gdll), "%s\\%s\\gamex86.dll", g_game_root, fd.cFileName);
				gdll[sizeof(gdll) - 1] = 0;
				_snprintf(kpxdll, sizeof(kpxdll), "%s\\%s\\gamex86_kpx.dll", g_game_root, fd.cFileName);
				kpxdll[sizeof(kpxdll) - 1] = 0;
				if (FileExists(plug) || FileExists(gdll) || FileExists(kpxdll) || HasModAssetsInRoot(g_game_root, fd.cFileName))
					AddDiscoveredModLayer(fd.cFileName);
			}
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}

	SortModLayers();
}

static void UpdatePreview (void)
{
    char exe[64], args[2048], preview[2560], exe_path[KPX_PATH_MAX];
    char prof_full[KPX_PATH_MAX], prof_rel[64], wdir[KPX_PATH_MAX];
    const char *exe_base;

    exe[0] = 0;
    args[0] = 0;
    exe_path[0] = 0;
    ActiveProfilePath(prof_full, sizeof(prof_full), prof_rel, sizeof(prof_rel), 0);
    KP_ProfileBuildArgs(&g_prof, prof_rel, exe, sizeof(exe), args, sizeof(args));
    ResolveTargetExePath(g_prof.target, exe, exe_path, sizeof(exe_path));
    if (!exe_path[0])
        lstrcpynA(exe_path, exe, sizeof(exe_path));
    exe_base = strrchr(exe_path, '\\');
    exe_base = exe_base ? (exe_base + 1) : exe_path;
    if (g_prof.target == KP_TARGET_KPDED2_KPX || g_prof.target == KP_TARGET_KPDED2_STOCK)
        _snprintf(preview, sizeof(preview), "%s -nocwdcheck %s", exe_base, args);
    else if (ResolveEffectiveWriteDir(wdir, sizeof(wdir), 0))
        _snprintf(preview, sizeof(preview), "%s +set kp_writedir \"%s\" %s", exe_base, wdir, args);
    else
        _snprintf(preview, sizeof(preview), "%s %s", exe_base, args);
    preview[sizeof(preview) - 1] = 0;
    SetDlgItemTextA(g_hwnd, ID_EDIT_PREVIEW, preview);
}

static void FormatFeatureValueCell (int idx, char *out, int out_size)
{
    const kp_feature_t *f = KP_FeatureGet(idx);
    char val[32];

    if (!f || !out || out_size <= 0)
        return;
    if (KP_FeatureIsNumeric(f))
    {
        KP_ProfileGetValue(&g_prof, idx, val, sizeof(val));
        if (_stricmp(f->cvar, "sv_auto_balance") == 0)
        {
            int m = atoi(val);
            if (m <= 0)
                _snprintf(out, out_size, "Off");
            else if (m >= 2)
                _snprintf(out, out_size, "Per Round");
            else
                _snprintf(out, out_size, g_prof.has_custom[idx] ? "Per Map" : "Per Map (Def)");
        }
        else if (_stricmp(f->cvar, "cl_autorecord") == 0 || _stricmp(f->cvar, "sv_autorecord") == 0)
        {
            int cap = atoi(val);
            if (cap == 0)
                _snprintf(out, out_size, g_prof.has_custom[idx] ? "Off" : "Off (Def)");
            else if (cap < 0)
                _snprintf(out, out_size, "No Cap");
            else
                _snprintf(out, out_size, g_prof.has_custom[idx] ? "%d" : "%d (Def)", cap);
        }
        else if (!g_prof.has_custom[idx])
        {
            if (strcmp(val, "-1") == 0)
            {
                if (_stricmp(f->cvar, "sv_respawn_armor") == 0)
                    _snprintf(out, out_size, "-1 (Stock 45s)");
                else if (_stricmp(f->cvar, "sv_respawn_health") == 0)
                    _snprintf(out, out_size, "-1 (Stock 30/20s)");
                else if (_stricmp(f->cvar, "sv_respawn_powerups") == 0)
                    _snprintf(out, out_size, "-1 (Stock 60/180s)");
                else if (_strnicmp(f->cvar, "sv_respawn_", 11) == 0)
                    _snprintf(out, out_size, "-1 (Stock 30s)");
                else
                    _snprintf(out, out_size, "-1 (Stock)");
            }
            else
                _snprintf(out, out_size, "%s (Def)", val);
        }
        else
        {
            _snprintf(out, out_size, "%s", val);
        }
        out[out_size - 1] = 0;
    }
    else
    {
        lstrcpynA(out, g_prof.enabled[idx] ? "On" : "Off", out_size);
    }
}

static void UpdateFeatureNumericBar (int sel)
{
    HWND stc = GetDlgItem(g_hwnd, ID_STC_FEAT_VAL);
    HWND edt = GetDlgItem(g_hwnd, ID_EDIT_FEAT_VAL);
    HWND bset = GetDlgItem(g_hwnd, ID_BTN_FEAT_SET);
    HWND bdef = GetDlgItem(g_hwnd, ID_BTN_FEAT_DEFAULT);
    const kp_feature_t *f = (sel >= 0 && sel < KP_FeatureCount()) ? KP_FeatureGet(sel) : NULL;

    if (!stc || !edt || !bset || !bdef)
        return;

    if (f && KP_FeatureIsNumeric(f))
    {
        char lbl[160], val[32], min_s[24], max_s[24];
        KP_ProfileGetValue(&g_prof, sel, val, sizeof(val));
        KP_FormatFloat(f->min_val, min_s, sizeof(min_s));
        KP_FormatFloat(f->max_val, max_s, sizeof(max_s));
        _snprintf(lbl, sizeof(lbl), "%s [%s .. %s, def %s]:",
                  f->cvar, min_s, max_s, f->val_default ? f->val_default : f->val_off);
        lbl[sizeof(lbl) - 1] = 0;
        SetWindowTextA(stc, lbl);
        g_updating = 1;
        SetWindowTextA(edt, val);
        g_updating = 0;
        EnableWindow(edt, TRUE);
        EnableWindow(bset, TRUE);
        EnableWindow(bdef, TRUE);
    }
    else
    {
        SetWindowTextA(stc, "Numeric value (select a numeric row above to edit):");
        g_updating = 1;
        SetWindowTextA(edt, "");
        g_updating = 0;
        EnableWindow(edt, FALSE);
        EnableWindow(bset, FALSE);
        EnableWindow(bdef, FALSE);
    }
}

static int FeatStrContainsCI (const char *hay, const char *needle, int nlen)
{
    int i, j;
    if (!needle || nlen <= 0)
        return 1;
    if (!hay || !hay[0])
        return 0;
    for (i = 0; hay[i]; i++)
    {
        for (j = 0; j < nlen; j++)
        {
            unsigned char a = (unsigned char)hay[i + j];
            unsigned char b = (unsigned char)needle[j];
            if (!a)
                return 0;
            if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
            if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
            if (a != b)
                break;
        }
        if (j == nlen)
            return 1;
    }
    return 0;
}

static int FeatureMatchesQuery (const kp_feature_t *f, const char *query)
{
    const char *p = query;
    if (!f)
        return 0;
    if (!p)
        return 1;
    while (*p)
    {
        const char *tok;
        int tlen = 0;
        while (*p == ' ' || *p == '\t')
            p++;
        if (!*p)
            break;
        tok = p;
        while (*p && *p != ' ' && *p != '\t')
        {
            p++;
            tlen++;
        }
        if (!FeatStrContainsCI(f->label, tok, tlen) &&
            !FeatStrContainsCI(f->cvar, tok, tlen) &&
            !FeatStrContainsCI(f->category, tok, tlen) &&
            !FeatStrContainsCI(f->description, tok, tlen) &&
            !FeatStrContainsCI(f->contributor, tok, tlen))
            return 0;
    }
    return 1;
}

static int GetSelectedFeatureIndex (HWND lv_f)
{
    int row;
    if (!lv_f)
        return -1;
    row = ListView_GetNextItem(lv_f, -1, LVNI_SELECTED);
    if (row >= 0 && row < g_feat_view_count)
        return g_feat_view[row];
    return -1;
}

static void RebuildFeatureListView (void)
{
    HWND lv_f = GetDlgItem(g_hwnd, ID_LV_FEATURES);
    char filter[128];
    int i, count, row = 0, sel_row = -1, keep_fi;
    int prev_updating = g_updating;

    if (!lv_f)
        return;

    filter[0] = 0;
    if (GetDlgItem(g_hwnd, ID_EDIT_FEAT_FILTER))
        GetDlgItemTextA(g_hwnd, ID_EDIT_FEAT_FILTER, filter, sizeof(filter));

    keep_fi = GetSelectedFeatureIndex(lv_f);
    if (keep_fi < 0)
        keep_fi = g_feat_sel_idx;

    g_updating = 1;
    SendMessageA(lv_f, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(lv_f);
    g_feat_view_count = 0;

    count = KP_FeatureCount();
    for (i = 0; i < count; i++)
    {
        const kp_feature_t *f = KP_FeatureGet(i);
        LVITEMA lvi;
        char vcell[40];
        if (!FeatureMatchesQuery(f, filter))
            continue;
        g_feat_view[g_feat_view_count] = i;
        memset(&lvi, 0, sizeof(lvi));
        lvi.mask = LVIF_TEXT | LVIF_PARAM;
        lvi.iItem = row;
        lvi.pszText = (LPSTR)f->label;
        lvi.lParam = (LPARAM)i;
        ListView_InsertItem(lv_f, &lvi);
        FormatFeatureValueCell(i, vcell, sizeof(vcell));
        ListView_SetItemText(lv_f, row, 1, vcell);
        ListView_SetItemText(lv_f, row, 2, (LPSTR)f->category);
        ListView_SetItemText(lv_f, row, 3, (LPSTR)KP_ApplyLabel(f->apply));
        ListView_SetItemText(lv_f, row, 4, (LPSTR)KP_ScopeLabel(f->scope));
        ListView_SetItemText(lv_f, row, 5, (LPSTR)(f->contributor ? f->contributor : "-"));
        ListView_SetCheckState(lv_f, row, g_prof.enabled[i] ? TRUE : FALSE);
        if (i == keep_fi)
            sel_row = row;
        g_feat_view_count++;
        row++;
    }

    if (sel_row >= 0)
    {
        ListView_SetItemState(lv_f, sel_row, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_EnsureVisible(lv_f, sel_row, FALSE);
    }

    SendMessageA(lv_f, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(lv_f, NULL, TRUE);
    g_updating = prev_updating;

    UpdateFeatureNumericBar(sel_row >= 0 ? keep_fi : -1);
    if (filter[0] && g_feat_view_count == 0)
        SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, "No features match the current filter.");
}

static void RefreshControlsFromProfile (void)
{
    HWND lv_f = GetDlgItem(g_hwnd, ID_LV_FEATURES);
    HWND lv_p = GetDlgItem(g_hwnd, ID_LV_PACKS);
    HWND cmb_t = GetDlgItem(g_hwnd, ID_CMB_TARGET);
    HWND cmb_p = GetDlgItem(g_hwnd, ID_CMB_PRESET);
    HWND cmb_b = GetDlgItem(g_hwnd, ID_CMB_BASE);
    HWND btn_l = GetDlgItem(g_hwnd, ID_BTN_LAUNCH);
    char buf[32];
    int i, count, mode_idx;

    g_updating = 1;

    if (g_prof.target == KP_TARGET_KPDED2_KPX || g_prof.target == KP_TARGET_KPDED2_STOCK)
    {
        g_prof.target = KP_TARGET_KPDED2_KPX;
        mode_idx = 1;
    }
    else
    {
        mode_idx = 0;
    }
    SendMessageA(cmb_t, CB_SETCURSEL, (WPARAM)mode_idx, 0);
    if (btn_l)
    {
        SetWindowTextA(btn_l, mode_idx ? "START SERVER" : "LAUNCH GAME");
        InvalidateRect(btn_l, NULL, FALSE);
    }
    {
        HWND chk_vr = GetDlgItem(g_hwnd, ID_CHK_VR_MODE);
        int vr_idx = KP_FeatureFind("vr_enable");
        if (chk_vr)
        {
            EnableWindow(chk_vr, mode_idx == 0 ? TRUE : FALSE);
            SendMessageA(chk_vr, BM_SETCHECK,
                         (mode_idx == 0 && vr_idx >= 0 && g_prof.enabled[vr_idx]) ? BST_CHECKED : BST_UNCHECKED, 0);
        }
    }
    SendMessageA(cmb_p, CB_SETCURSEL, (WPARAM)KP_ProfileDetectPreset(&g_prof), 0);
    {
        int bidx = (int)SendMessageA(cmb_b, CB_FINDSTRINGEXACT, (WPARAM)-1,
                                     (LPARAM)(g_prof.gamedir[0] ? g_prof.gamedir : "main"));
        if (bidx != CB_ERR)
            SendMessageA(cmb_b, CB_SETCURSEL, (WPARAM)bidx, 0);
    }

    SetDlgItemTextA(g_hwnd, ID_EDIT_MAP, g_prof.map);
    _snprintf(buf, sizeof(buf), "%d", g_prof.maxclients);
    SetDlgItemTextA(g_hwnd, ID_EDIT_MAXCLIENTS, buf);
    _snprintf(buf, sizeof(buf), "%d", g_prof.port);
    SetDlgItemTextA(g_hwnd, ID_EDIT_PORT, buf);
    SetDlgItemTextA(g_hwnd, ID_EDIT_EXTRA, g_prof.extra_args);

    count = g_feat_view_count;
    for (i = 0; i < count; i++)
    {
        int fi = g_feat_view[i];
        char vcell[40];
        FormatFeatureValueCell(fi, vcell, sizeof(vcell));
        ListView_SetItemText(lv_f, i, 1, vcell);
        ListView_SetCheckState(lv_f, i, g_prof.enabled[fi] ? TRUE : FALSE);
    }
    UpdateFeatureNumericBar(GetSelectedFeatureIndex(lv_f));

    ListView_DeleteAllItems(lv_p);
    for (i = 0; i < g_prof.num_packs; i++)
    {
        LVITEMA lvi;
        char cbuf[128];
        memset(&lvi, 0, sizeof(lvi));
        lvi.mask = LVIF_TEXT;
        lvi.iItem = i;
        lvi.pszText = g_prof.pack_dirs[i];
        ListView_InsertItem(lv_p, &lvi);
        ListView_SetItemText(lv_p, i, 1, (LPSTR)ClassifyModLayer(g_prof.pack_dirs[i]));
        ListView_SetItemText(lv_p, i, 2, (LPSTR)ClassifyModKpx(g_prof.pack_dirs[i]));
        ListView_SetItemText(lv_p, i, 3, (LPSTR)ClassifyModContributor(g_prof.pack_dirs[i], cbuf, sizeof(cbuf)));
        ListView_SetCheckState(lv_p, i, g_prof.pack_enabled[i] ? TRUE : FALSE);
    }

    g_updating = 0;
    UpdatePreview();
}

static void ReloadActiveProfileIfChanged (void)
{
    char best_path[KPX_PATH_MAX];
    FILETIME ft;

    if (g_prof_dirty)
        return;
    if (!GetNewestActiveProfileInfo(best_path, sizeof(best_path), &ft))
        return;
    if (g_have_active_prof_mtime && CompareFileTime(&ft, &g_active_prof_mtime) <= 0)
        return;

    if (LoadProfileWithRecovery(&g_prof, best_path))
    {
        if (g_prof.target == KP_TARGET_CLIENT && g_prof.maxclients <= 1)
            g_prof.maxclients = 32;
        g_active_prof_mtime = ft;
        g_have_active_prof_mtime = 1;
        g_prof_dirty = 0;
        g_updating = 1;
        PopulateGameplayBases();
        ScanPackFolder();
        g_updating = 0;
        RefreshControlsFromProfile();
    }
}

static void SyncOptionsFromEdits (void)
{
    char buf[64];
    int sel, mode_idx;

    GetDlgItemTextA(g_hwnd, ID_EDIT_MAP, g_prof.map, sizeof(g_prof.map));
    GetDlgItemTextA(g_hwnd, ID_EDIT_MAXCLIENTS, buf, sizeof(buf));
    g_prof.maxclients = atoi(buf);
    GetDlgItemTextA(g_hwnd, ID_EDIT_PORT, buf, sizeof(buf));
    g_prof.port = atoi(buf);
    GetDlgItemTextA(g_hwnd, ID_EDIT_EXTRA, g_prof.extra_args, sizeof(g_prof.extra_args));

    mode_idx = (int)SendDlgItemMessageA(g_hwnd, ID_CMB_TARGET, CB_GETCURSEL, 0, 0);
    if (mode_idx == 1)
        g_prof.target = KP_TARGET_KPDED2_KPX;
    else
        g_prof.target = (g_prof.map[0]) ? KP_TARGET_LISTEN : KP_TARGET_CLIENT;

    sel = (int)SendDlgItemMessageA(g_hwnd, ID_CMB_BASE, CB_GETCURSEL, 0, 0);
    if (sel != CB_ERR)
        SendDlgItemMessageA(g_hwnd, ID_CMB_BASE, CB_GETLBTEXT, (WPARAM)sel, (LPARAM)g_prof.gamedir);

    KP_ProfileNormalize(&g_prof);
    UpdatePreview();
}

static void InitFeatureListView (HWND lv)
{
    LVCOLUMNA col;

    ListView_SetExtendedListViewStyle(lv, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    memset(&col, 0, sizeof(col));
    col.mask = LVCF_TEXT | LVCF_WIDTH;

    col.pszText = "Feature";     col.cx = S(212); ListView_InsertColumn(lv, 0, &col);
    col.pszText = "Value";       col.cx = S(76);  ListView_InsertColumn(lv, 1, &col);
    col.pszText = "Category";    col.cx = S(78);  ListView_InsertColumn(lv, 2, &col);
    col.pszText = "Applies";     col.cx = S(84);  ListView_InsertColumn(lv, 3, &col);
    col.pszText = "Scope";       col.cx = S(48);  ListView_InsertColumn(lv, 4, &col);
    col.pszText = "Contributor"; col.cx = S(145); ListView_InsertColumn(lv, 5, &col);

    RebuildFeatureListView();
}

static void ShowBaseKpxStatus (void)
{
    const char *base = (g_prof.gamedir[0]) ? g_prof.gamedir : "main";
    char gdll[KPX_PATH_MAX], info[512], cbuf[128];
    const char *contrib;
    int used_sidebyside = 0;

    contrib = ClassifyModContributor(base, cbuf, sizeof(cbuf));
    if (IsBaseKpxCompatible(base, g_prof.target, &used_sidebyside))
    {
        if (used_sidebyside)
            _snprintf(info, sizeof(info), "Base Mod '%s': KPX compatible via gamex86_kpx.dll (works in Vanilla, Patched, and Full KPX).", base);
        else
            _snprintf(info, sizeof(info), "Base Mod '%s': KPX compatible (works in Vanilla, Patched, and Full KPX).", base);
    }
    else
    {
        _snprintf(gdll, sizeof(gdll), "%s\\%s\\gamex86.dll", g_game_root, base);
        gdll[sizeof(gdll) - 1] = 0;
        if (!FileExists(gdll))
            _snprintf(info, sizeof(info), "Base Mod '%s': Standard Kingpin game rules (works in all presets; Full KPX automatically falls back to standard mode locally).", base);
        else
            _snprintf(info, sizeof(info), "Base Mod '%s': Classic retail mod DLL (works in all presets; Full KPX automatically falls back to standard mode locally).", base);
    }
    info[sizeof(info) - 1] = 0;
    if (contrib && contrib[0] && strcmp(contrib, "-") != 0)
    {
        size_t len = strlen(info);
        if (len + 8 < sizeof(info))
        {
            _snprintf(info + len, sizeof(info) - len, " [By: %s]", contrib);
            info[sizeof(info) - 1] = 0;
        }
    }
    SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, info);
}

static void ApplyPresetPreservingUserFields (kp_preset_t preset)
{
    char saved_base[64], saved_map[64], saved_extra[256];
    kp_target_t t = g_prof.target;
    int mc = g_prof.maxclients, port = g_prof.port, np = g_prof.num_packs;
    static char pdirs[KP_MAX_PACKS][64];
    static unsigned char pen[KP_MAX_PACKS];

    lstrcpynA(saved_base, g_prof.gamedir, sizeof(saved_base));
    lstrcpynA(saved_map, g_prof.map, sizeof(saved_map));
    lstrcpynA(saved_extra, g_prof.extra_args, sizeof(saved_extra));
    memcpy(pdirs, g_prof.pack_dirs, sizeof(pdirs));
    memcpy(pen, g_prof.pack_enabled, sizeof(pen));

    KP_ProfileInitPreset(&g_prof, preset, t);
    if (saved_base[0]) lstrcpynA(g_prof.gamedir, saved_base, sizeof(g_prof.gamedir));
    lstrcpynA(g_prof.map, saved_map, sizeof(g_prof.map));
    lstrcpynA(g_prof.extra_args, saved_extra, sizeof(g_prof.extra_args));
    g_prof.maxclients = mc;
    g_prof.port = port;
    g_prof.num_packs = np;
    memcpy(g_prof.pack_dirs, pdirs, sizeof(pdirs));
    memcpy(g_prof.pack_enabled, pen, sizeof(pen));
    KP_ProfileNormalize(&g_prof);
    RefreshControlsFromProfile();
}

static void InitPackListView (HWND lv)
{
    LVCOLUMNA col;

    ListView_SetExtendedListViewStyle(lv, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    memset(&col, 0, sizeof(col));
    col.mask = LVCF_TEXT | LVCF_WIDTH;
    col.pszText = "Mod / Asset Layer (Bottom Wins)";
    col.cx = S(222);
    ListView_InsertColumn(lv, 0, &col);
    col.pszText = "Type";
    col.cx = S(100);
    ListView_InsertColumn(lv, 1, &col);
    col.pszText = "KPX";
    col.cx = S(104);
    ListView_InsertColumn(lv, 2, &col);
    col.pszText = "Contributor";
    col.cx = S(217);
    ListView_InsertColumn(lv, 3, &col);
}

static void UpdateMapsColumnHeaders (HWND lv)
{
    static const char *base_names[4] = { "Map", "Location", "Popularity", "Date Added" };
    int c;

    if (!lv)
        return;
    for (c = 0; c < 4; c++)
    {
        char title[48];
        LVCOLUMNA col;
        if (g_maps.sort_col == c)
            _snprintf(title, sizeof(title), "%s %s", base_names[c], g_maps.sort_desc ? "v" : "^");
        else
            lstrcpynA(title, base_names[c], sizeof(title));
        title[sizeof(title) - 1] = 0;
        memset(&col, 0, sizeof(col));
        col.mask = LVCF_TEXT;
        col.pszText = title;
        ListView_SetColumn(lv, c, &col);
    }
}

static void InitMapsListView (HWND lv)
{
    LVCOLUMNA col;

    ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    memset(&col, 0, sizeof(col));
    col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;

    col.fmt = LVCFMT_LEFT;  col.pszText = "Map ^";      col.cx = S(216); ListView_InsertColumn(lv, 0, &col);
    col.fmt = LVCFMT_LEFT;  col.pszText = "Location";   col.cx = S(236); ListView_InsertColumn(lv, 1, &col);
    col.fmt = LVCFMT_RIGHT; col.pszText = "Popularity"; col.cx = S(86);  ListView_InsertColumn(lv, 2, &col);
    col.fmt = LVCFMT_LEFT;  col.pszText = "Date Added"; col.cx = S(102); ListView_InsertColumn(lv, 3, &col);
}

static void RefreshMapsListView (void)
{
    HWND lv = GetDlgItem(g_hwnd, ID_LV_MAPS);
    char filter[128], count_txt[96];

    if (!lv)
        return;
    if (g_maps_scanning)
    {
        UpdateMapsColumnHeaders(lv);
        ListView_SetItemCountEx(lv, 1, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
        InvalidateRect(lv, NULL, TRUE);
        SetDlgItemTextA(g_hwnd, ID_STC_MAP_COUNT, "Scanning maps...");
        return;
    }
    filter[0] = 0;
    GetDlgItemTextA(g_hwnd, ID_EDIT_MAP_FILTER, filter, sizeof(filter));
    KP_LMaps_ApplyFilterAndSort(&g_maps, filter);
    UpdateMapsColumnHeaders(lv);
    ListView_SetItemCountEx(lv, g_maps.view_count, LVSICF_NOINVALIDATEALL | LVSICF_NOSCROLL);
    InvalidateRect(lv, NULL, FALSE);

    if (filter[0])
        _snprintf(count_txt, sizeof(count_txt), "%d of %d maps (double-click to use)", g_maps.view_count, g_maps.count);
    else
        _snprintf(count_txt, sizeof(count_txt), "%d maps (double-click to use)", g_maps.count);
    count_txt[sizeof(count_txt) - 1] = 0;
    SetDlgItemTextA(g_hwnd, ID_STC_MAP_COUNT, count_txt);
}

typedef struct {
    LONG gen;
    HWND hwnd;
    char game_root[KPX_PATH_MAX];
    char extra_root[KPX_PATH_MAX];
} maps_scan_req_t;

typedef struct {
    LONG gen;
    kp_lmap_list_t list;
} maps_scan_res_t;

static volatile LONG g_maps_active_workers = 0;

static void DrainPendingAsyncMapsMessages (HWND hwnd)
{
    MSG pend;
    while (PeekMessageA(&pend, hwnd, WM_APP_MAPS_READY, WM_APP_MAPS_READY, PM_REMOVE))
    {
        maps_scan_res_t *stale = (maps_scan_res_t *)pend.lParam;
        if (stale)
        {
            KP_LMaps_Free(&stale->list);
            free(stale);
        }
    }
}

static void ShutdownAsyncMapsWin32 (DWORD timeout_ms)
{
    DWORD start_tick = GetTickCount();
    InterlockedExchange(&g_maps_closing, 1);
    InterlockedIncrement(&g_maps_scan_gen);
    while (InterlockedCompareExchange(&g_maps_active_workers, 0, 0) > 0)
    {
        DrainPendingAsyncMapsMessages(NULL);
        if ((DWORD)(GetTickCount() - start_tick) >= timeout_ms)
            break;
        Sleep(1);
    }
    DrainPendingAsyncMapsMessages(NULL);
}

static int Win32MapsScanCancel (void *ctx)
{
    LONG my_gen = *(const LONG *)ctx;
    if (InterlockedCompareExchange(&g_maps_closing, 0, 0) != 0)
        return 1;
    if (InterlockedCompareExchange(&g_maps_scan_gen, 0, 0) != my_gen)
        return 1;
    return 0;
}

static DWORD WINAPI MapsScanThreadProc (LPVOID param)
{
    maps_scan_req_t *req = (maps_scan_req_t *)param;
    maps_scan_res_t *res = NULL;
    DWORD exit_code = 0;
    int rc;

    if (!req)
        goto done;

    res = (maps_scan_res_t *)calloc(1, sizeof(maps_scan_res_t));
    if (!res)
    {
        free(req);
        exit_code = 1;
        goto done;
    }
    res->gen = req->gen;
    KP_LMaps_Init(&res->list);

    rc = KP_LMaps_ScanEx(&res->list, req->game_root,
                         req->extra_root[0] ? req->extra_root : NULL,
                         Win32MapsScanCancel, &req->gen);
    if (rc < 0 || Win32MapsScanCancel(&req->gen))
    {
        KP_LMaps_Free(&res->list);
        free(res);
        free(req);
        goto done;
    }

    if (!PostMessageA(req->hwnd, WM_APP_MAPS_READY, (WPARAM)req->gen, (LPARAM)res))
    {
        KP_LMaps_Free(&res->list);
        free(res);
    }
    free(req);

done:
    InterlockedDecrement(&g_maps_active_workers);
    return exit_code;
}

static void StartAsyncMapsScan (void)
{
    maps_scan_req_t *req;
    char extra_root[KPX_PATH_MAX];
    HANDLE th;
    LONG gen;

    if (!g_hwnd)
        return;
    if (!g_maps_inited)
    {
        KP_LMaps_Init(&g_maps);
        g_maps_inited = 1;
    }

    req = (maps_scan_req_t *)calloc(1, sizeof(maps_scan_req_t));
    if (!req)
        return;

    gen = InterlockedIncrement(&g_maps_scan_gen);
    req->gen = gen;
    req->hwnd = g_hwnd;
    lstrcpynA(req->game_root, g_game_root, sizeof(req->game_root));
    if (ResolveEffectiveWriteDir(extra_root, sizeof(extra_root), 0))
        lstrcpynA(req->extra_root, extra_root, sizeof(req->extra_root));

    {
        int prev_col = g_maps.sort_col;
        int prev_desc = g_maps.sort_desc;
        KP_LMaps_Free(&g_maps);
        KP_LMaps_Init(&g_maps);
        g_maps.sort_col = prev_col;
        g_maps.sort_desc = prev_desc;
    }

    g_maps_scanning = 1;
    g_maps_scanned = 0;
    RefreshMapsListView();

    InterlockedIncrement(&g_maps_active_workers);
    th = CreateThread(NULL, 0, MapsScanThreadProc, req, 0, NULL);
    if (th)
    {
        CloseHandle(th);
        return;
    }
    InterlockedDecrement(&g_maps_active_workers);

    /* Fallback to synchronous scan only if thread creation fails. */
    KP_LMaps_Scan(&g_maps, req->game_root, req->extra_root[0] ? req->extra_root : NULL);
    free(req);
    g_maps_scanning = 0;
    g_maps_scanned = 1;
    RefreshMapsListView();
}

static void InvalidateMapsCache (void)
{
    InterlockedIncrement(&g_maps_scan_gen);
    g_maps_scanned = 0;
    g_maps_scanning = 0;
    if (g_maps_inited)
    {
        int prev_col = g_maps.sort_col;
        int prev_desc = g_maps.sort_desc;
        KP_LMaps_Free(&g_maps);
        KP_LMaps_Init(&g_maps);
        g_maps.sort_col = prev_col;
        g_maps.sort_desc = prev_desc;
    }
    if (g_hwnd && g_active_tab == 2)
        StartAsyncMapsScan();
}

static void SelectMapIntoField (int view_idx)
{
    const kp_lmap_entry_t *e;
    char info[512];
    const char *cur_base;

    if (view_idx < 0 || view_idx >= g_maps.view_count)
        return;
    e = &g_maps.items[g_maps.view[view_idx]];
    SetDlgItemTextA(g_hwnd, ID_EDIT_MAP, e->bsp);
    SyncOptionsFromEdits();
    g_prof_dirty = 1;

    cur_base = g_prof.gamedir[0] ? g_prof.gamedir : "main";
    if (e->mod_dir[0] && lstrcmpiA(e->mod_dir, "main") != 0 && lstrcmpiA(e->mod_dir, cur_base) != 0)
        _snprintf(info, sizeof(info), "Map set to '%s' (%s). Note: located in '%s' - pick that Base Mod or enable it in Mods & Stack if needed.",
                  e->bsp, e->rel_loc, e->mod_dir);
    else
        _snprintf(info, sizeof(info), "Map set to '%s' (%s).", e->bsp, e->rel_loc);
    info[sizeof(info) - 1] = 0;
    SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, info);
}

static void SwitchListTab (int tab)
{
    int show_mods = (tab == 0) ? SW_SHOW : SW_HIDE;
    int show_feat = (tab == 1) ? SW_SHOW : SW_HIDE;
    int show_maps = (tab == 2) ? SW_SHOW : SW_HIDE;
    HWND tab_hw = GetDlgItem(g_hwnd, ID_TAB_LISTS);
    HWND lv_p = GetDlgItem(g_hwnd, ID_LV_PACKS);
    HWND lv_f = GetDlgItem(g_hwnd, ID_LV_FEATURES);
    HWND lv_m = GetDlgItem(g_hwnd, ID_LV_MAPS);
    HWND b1 = GetDlgItem(g_hwnd, ID_BTN_PACK_UP);
    HWND b2 = GetDlgItem(g_hwnd, ID_BTN_PACK_DOWN);
    HWND b3 = GetDlgItem(g_hwnd, ID_BTN_PACK_ADD);
    HWND b4 = GetDlgItem(g_hwnd, ID_BTN_PACK_REFRESH);
    HWND fs = GetDlgItem(g_hwnd, ID_STC_FEAT_VAL);
    HWND fe = GetDlgItem(g_hwnd, ID_EDIT_FEAT_VAL);
    HWND fset = GetDlgItem(g_hwnd, ID_BTN_FEAT_SET);
    HWND fdef = GetDlgItem(g_hwnd, ID_BTN_FEAT_DEFAULT);
    HWND ffs = GetDlgItem(g_hwnd, ID_STC_FEAT_FILTER);
    HWND ffe = GetDlgItem(g_hwnd, ID_EDIT_FEAT_FILTER);
    HWND ms = GetDlgItem(g_hwnd, ID_STC_MAP_FILTER);
    HWND me = GetDlgItem(g_hwnd, ID_EDIT_MAP_FILTER);
    HWND mc = GetDlgItem(g_hwnd, ID_STC_MAP_COUNT);
    HWND mref = GetDlgItem(g_hwnd, ID_BTN_MAP_REFRESH);

    if (tab < 0 || tab > 2)
        tab = 0;
    g_active_tab = tab;
    ShowWindow(lv_p, show_mods);
    ShowWindow(b1, show_mods);
    ShowWindow(b2, show_mods);
    ShowWindow(b3, show_mods);
    ShowWindow(b4, show_mods);
    ShowWindow(lv_f, show_feat);
    ShowWindow(fs, show_feat);
    ShowWindow(fe, show_feat);
    ShowWindow(fset, show_feat);
    ShowWindow(fdef, show_feat);
    ShowWindow(ffs, show_feat);
    ShowWindow(ffe, show_feat);
    ShowWindow(lv_m, show_maps);
    ShowWindow(ms, show_maps);
    ShowWindow(me, show_maps);
    ShowWindow(mc, show_maps);
    ShowWindow(mref, show_maps);

    if (tab_hw)
        SetWindowPos(tab_hw, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    if (tab == 0)
    {
        SetWindowPos(lv_p, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(b1, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(b2, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(b3, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(b4, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    else if (tab == 1)
    {
        SetWindowPos(lv_f, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(fs, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(fe, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(fset, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(fdef, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(ffs, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(ffe, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    else
    {
        if (!g_maps_scanned && !g_maps_scanning)
            StartAsyncMapsScan();
        SetWindowPos(lv_m, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(ms, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(me, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(mc, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetWindowPos(mref, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

static void MoveSelectedPack (int dir)
{
    HWND lv = GetDlgItem(g_hwnd, ID_LV_PACKS);
    int sel = ListView_GetNextItem(lv, -1, LVNI_SELECTED);
    int dst = sel + dir;
    char tmp[64];
    unsigned char tmp_en;

    if (sel < 0 || dst < 0 || dst >= g_prof.num_packs)
        return;

    lstrcpynA(tmp, g_prof.pack_dirs[sel], sizeof(tmp));
    tmp_en = g_prof.pack_enabled[sel];
    lstrcpynA(g_prof.pack_dirs[sel], g_prof.pack_dirs[dst], sizeof(g_prof.pack_dirs[sel]));
    g_prof.pack_enabled[sel] = g_prof.pack_enabled[dst];
    lstrcpynA(g_prof.pack_dirs[dst], tmp, sizeof(g_prof.pack_dirs[dst]));
    g_prof.pack_enabled[dst] = tmp_en;

    g_prof_dirty = 1;
    RefreshControlsFromProfile();
    ListView_SetItemState(lv, dst, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
}

static void BrowseGameDir (void)
{
    BROWSEINFOA bi;
    char chosen[KPX_PATH_MAX];
    LPITEMIDLIST pidl;

    memset(&bi, 0, sizeof(bi));
    bi.hwndOwner = g_hwnd;
    bi.lpszTitle = "Select Kingpin Root Folder (contains main\\)";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    pidl = SHBrowseForFolderA(&bi);
    if (pidl)
    {
        if (SHGetPathFromIDListA(pidl, chosen))
        {
            lstrcpynA(g_game_root, chosen, sizeof(g_game_root));
            SetDlgItemTextA(g_hwnd, ID_EDIT_GAMEDIR, g_game_root);
            SaveLauncherGameRoot();
            LoadStartupProfile();
            PopulateGameplayBases();
            ScanPackFolder();
            InvalidateMapsCache();
            RefreshControlsFromProfile();
        }
        CoTaskMemFree(pidl);
    }
}

static void AddCustomPackFolder (void)
{
    BROWSEINFOA bi;
    char chosen[KPX_PATH_MAX];
    LPITEMIDLIST pidl;
    size_t root_len;

    memset(&bi, 0, sizeof(bi));
    bi.hwndOwner = g_hwnd;
    bi.lpszTitle = "Select Pack Folder Inside Kingpin Root";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    pidl = SHBrowseForFolderA(&bi);
    if (!pidl)
        return;

    if (SHGetPathFromIDListA(pidl, chosen))
    {
        root_len = strlen(g_game_root);
        if (_strnicmp(chosen, g_game_root, root_len) == 0 &&
            (chosen[root_len] == '\\' || chosen[root_len] == '/'))
        {
            char rel[64];
            int i, found = -1;
            lstrcpynA(rel, chosen + root_len + 1, sizeof(rel));
            for (i = 0; rel[i]; i++)
                if (rel[i] == '\\') rel[i] = '/';
            for (i = 0; i < g_prof.num_packs; i++)
            {
                if (lstrcmpiA(g_prof.pack_dirs[i], rel) == 0)
                {
                    found = i;
                    break;
                }
            }
            if (found >= 0)
            {
                g_prof.pack_enabled[found] = 1;
                g_prof_dirty = 1;
                SortModLayers();
                RefreshControlsFromProfile();
            }
            else if (g_prof.num_packs < KP_MAX_PACKS)
            {
                lstrcpynA(g_prof.pack_dirs[g_prof.num_packs], rel, sizeof(g_prof.pack_dirs[0]));
                g_prof.pack_enabled[g_prof.num_packs] = 1;
                g_prof.num_packs++;
                g_prof_dirty = 1;
                SortModLayers();
                RefreshControlsFromProfile();
            }
        }
        else
        {
            MessageBoxA(g_hwnd, "Pack folder must be inside the selected Kingpin root folder.",
                        "Kingpin Launcher", MB_OK | MB_ICONWARNING);
        }
    }
    CoTaskMemFree(pidl);
}

static void SaveProfileDialog (void)
{
    OPENFILENAMEA ofn;
    char file[KPX_PATH_MAX] = "custom_profile.cfg";
    char prof_root[KPX_PATH_MAX], initdir[KPX_PATH_MAX];

    SyncOptionsFromEdits();
    ResolveEffectiveWriteDir(prof_root, sizeof(prof_root), 1);
    _snprintf(initdir, sizeof(initdir), "%s\\main\\profiles", prof_root);
    initdir[sizeof(initdir) - 1] = 0;
    EnsureDirTree(initdir);

    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "Kingpin Profile (*.cfg)\0*.cfg\0All Files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof(file);
    ofn.lpstrInitialDir = initdir;
    ofn.lpstrDefExt = "cfg";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
    if (GetSaveFileNameA(&ofn))
    {
        if (!SaveProfileAtomic(&g_prof, file))
            MessageBoxA(g_hwnd, "Failed to write profile file.", "Kingpin Launcher", MB_OK | MB_ICONERROR);
    }
}

static void LoadProfileDialog (void)
{
    OPENFILENAMEA ofn;
    char file[KPX_PATH_MAX] = "";
    char prof_root[KPX_PATH_MAX], initdir[KPX_PATH_MAX];

    GetProfileRootDir(prof_root, sizeof(prof_root));
    _snprintf(initdir, sizeof(initdir), "%s\\main\\profiles", prof_root);
    initdir[sizeof(initdir) - 1] = 0;
    memset(&ofn, 0, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = "Kingpin Profile (*.cfg)\0*.cfg\0All Files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = sizeof(file);
    ofn.lpstrInitialDir = initdir;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR;
    if (GetOpenFileNameA(&ofn))
    {
        if (LoadProfileWithRecovery(&g_prof, file))
        {
            ScanPackFolder();
            RefreshControlsFromProfile();
            SaveLauncherStateProfile();
        }
        else
        {
            MessageBoxA(g_hwnd, "Failed to read profile file.", "Kingpin Launcher", MB_OK | MB_ICONERROR);
        }
    }
}

typedef struct {
    int  channel;
    char installed_beta_sha[65];
    char if_none_match[128];
} upd_check_req_t;

typedef struct {
    int ok;
    int channel;
    int not_modified;
    int has_update;
    char etag[128];
    kpx_manifest_t manifest;
    char err[256];
} upd_check_res_t;

typedef struct {
    int ok;
    int is_beta;
    char version[32];
    char sha256[65];
    char err[256];
} upd_apply_res_t;

static void ResolveUpdateInstallDir (char *out, int out_size)
{
    char ldir[KPX_PATH_MAX], probe[KPX_PATH_MAX];

    GetLauncherDir(ldir, sizeof(ldir));
    lstrcpynA(out, ldir, out_size);
    _snprintf(probe, sizeof(probe), "%s\\kingpin_kpx.exe", ldir);
    probe[sizeof(probe) - 1] = 0;
    if (!FileExists(probe) && g_game_root[0])
    {
        _snprintf(probe, sizeof(probe), "%s\\kingpin_kpx.exe", g_game_root);
        probe[sizeof(probe) - 1] = 0;
        if (FileExists(probe))
            lstrcpynA(out, g_game_root, out_size);
    }
}

static DWORD WINAPI CheckUpdateThreadProc (LPVOID param)
{
    upd_check_req_t *req = (upd_check_req_t *)param;
    upd_check_res_t *res = (upd_check_res_t *)calloc(1, sizeof(upd_check_res_t));
    int channel = req ? req->channel : KPX_CHANNEL_STABLE;
    char beta_sha[65];
    const char *if_none_match = (req && req->if_none_match[0]) ? req->if_none_match : NULL;
    beta_sha[0] = 0;
    if (req && req->installed_beta_sha[0])
        lstrcpynA(beta_sha, req->installed_beta_sha, sizeof(beta_sha));
    if (!res)
    {
        free(req);
        return 1;
    }
    res->channel = channel;
    res->ok = KPX_CheckForUpdateChannel(channel, beta_sha[0] ? beta_sha : NULL,
                                        if_none_match, res->etag, sizeof(res->etag),
                                        &res->not_modified, &res->manifest,
                                        &res->has_update, res->err, sizeof(res->err));
    free(req);
    if (g_hwnd)
        PostMessageA(g_hwnd, WM_KPX_UPDATE_CHECK_DONE, 0, (LPARAM)res);
    else
        free(res);
    return 0;
}

static void OnUpdateProgress (unsigned long done, unsigned long total, const char *stage, void *ctx)
{
    char msg[256];
    (void)ctx;
    if (!g_hwnd)
        return;
    if (total > 0 && strcmp(stage, "Downloading") == 0)
    {
        unsigned long pct = (done * 100ul) / total;
        if (pct > 100ul) pct = 100ul;
        _snprintf(msg, sizeof(msg), "Downloading KPX v%s... %lu%% (%lu KB)",
                  g_upd_manifest.version, pct, done / 1024ul);
    }
    else
    {
        _snprintf(msg, sizeof(msg), "%s KPX v%s...", stage, g_upd_manifest.version);
    }
    msg[sizeof(msg) - 1] = 0;
    PostMessageA(g_hwnd, WM_KPX_UPDATE_PROGRESS, 0, (LPARAM)_strdup(msg));
}

static DWORD WINAPI ApplyUpdateThreadProc (LPVOID param)
{
    upd_apply_res_t *res = (upd_apply_res_t *)calloc(1, sizeof(upd_apply_res_t));
    char install_dir[KPX_PATH_MAX], self_exe[KPX_PATH_MAX];
    (void)param;
    if (!res)
        return 1;

    lstrcpynA(res->version, g_upd_manifest.version, sizeof(res->version));
    lstrcpynA(res->sha256, g_upd_manifest.package_sha256, sizeof(res->sha256));
    res->is_beta = (g_beta_branch || KPX_IsBetaManifest(&g_upd_manifest)) ? 1 : 0;
    ResolveUpdateInstallDir(install_dir, sizeof(install_dir));
    GetModuleFileNameA(NULL, self_exe, sizeof(self_exe));
    self_exe[sizeof(self_exe) - 1] = 0;

    res->ok = KPX_ApplyUpdateZip(&g_upd_manifest, install_dir, self_exe,
                                 OnUpdateProgress, NULL, res->err, sizeof(res->err));
    if (g_hwnd)
        PostMessageA(g_hwnd, WM_KPX_UPDATE_DONE, 0, (LPARAM)res);
    else
        free(res);
    return 0;
}

#define UPD_BTN_RIGHT_X 754
#define UPD_BTN_MIN_W   130
#define UPD_BTN_MAX_W   270 /* Leaves >= 12px gap from header subtitle ending at x=472 */

static void SetUpdateButtonLabel (const char *txt, int bold)
{
    HWND btn = g_hwnd ? GetDlgItem(g_hwnd, ID_BTN_UPDATE) : NULL;
    HFONT font = bold ? g_font_bold : g_font;
    HDC hdc;
    int min_w = S(UPD_BTN_MIN_W);
    int max_w = S(UPD_BTN_MAX_W);
    int right_x = S(UPD_BTN_RIGHT_X);
    int w = min_w;
    RECT rc_old, rc_banner;

    if (!txt)
        return;
    if (txt != g_upd_btn_txt)
        lstrcpynA(g_upd_btn_txt, txt, sizeof(g_upd_btn_txt));
    g_upd_btn_bold = bold ? 1 : 0;
    if (!btn)
        return;
    SendMessageA(btn, WM_SETFONT, (WPARAM)font, FALSE);
    SetWindowTextA(btn, g_upd_btn_txt);

    hdc = GetDC(btn);
    if (hdc)
    {
        HFONT oldf = (HFONT)SelectObject(hdc, font);
        SIZE sz;
        if (GetTextExtentPoint32A(hdc, g_upd_btn_txt, (int)strlen(g_upd_btn_txt), &sz))
            w = sz.cx + S(26);
        SelectObject(hdc, oldf);
        ReleaseDC(btn, hdc);
    }
    if (w < min_w)
        w = min_w;
    if (w > max_w)
        w = max_w;

    GetWindowRect(btn, &rc_old);
    MapWindowPoints(HWND_DESKTOP, g_hwnd, (LPPOINT)&rc_old, 2);
    if (rc_old.left != (right_x - w) || rc_old.top != S(19) ||
        (rc_old.right - rc_old.left) != w || (rc_old.bottom - rc_old.top) != S(26))
    {
        MoveWindow(btn, right_x - w, S(19), w, S(26), TRUE);
        rc_banner.left   = right_x - max_w - S(2);
        rc_banner.top    = S(17);
        rc_banner.right  = right_x;
        rc_banner.bottom = S(47);
        InvalidateRect(g_hwnd, &rc_banner, TRUE);
    }
    else
    {
        InvalidateRect(btn, NULL, TRUE);
    }
}

static void StartUpdateCheck (int manual)
{
    upd_check_req_t *req;
    HANDLE th;

    if (g_upd_busy)
        return;
    req = (upd_check_req_t *)calloc(1, sizeof(upd_check_req_t));
    if (!req)
        return;
    req->channel = g_beta_branch ? KPX_CHANNEL_BETA : KPX_CHANNEL_STABLE;
    if (g_installed_beta_sha[0])
        lstrcpynA(req->installed_beta_sha, g_installed_beta_sha, sizeof(req->installed_beta_sha));
    if (manual)
    {
        g_auto_attempted_ver[0] = 0;
        req->if_none_match[0] = 0;
    }
    else if (g_upd_etag[0])
    {
        lstrcpynA(req->if_none_match, g_upd_etag, sizeof(req->if_none_match));
    }

    g_upd_busy = 1;
    g_upd_manual_check = manual;
    g_last_upd_check_tick = GetTickCount();
    g_have_upd_check_tick = 1;
    EnableWindow(GetDlgItem(g_hwnd, ID_BTN_UPDATE), FALSE);
    SetUpdateButtonLabel("Checking updates...", 0);

    th = CreateThread(NULL, 0, CheckUpdateThreadProc, req, 0, NULL);
    if (th)
        CloseHandle(th);
    else
    {
        free(req);
        g_upd_busy = 0;
        EnableWindow(GetDlgItem(g_hwnd, ID_BTN_UPDATE), TRUE);
        SetUpdateButtonLabel(g_beta_branch ? "Check Beta" : "Check Updates", 0);
    }
}

static void StartUpdateInstall (int auto_triggered)
{
    char install_dir[KPX_PATH_MAX], game_exe[KPX_PATH_MAX], ded_exe[KPX_PATH_MAX], msg[320];
    HANDLE th;

    if (g_upd_busy || !g_upd_available)
        return;

    /* Beta builds are strictly excluded from automatic updates (manual click only). */
    if (auto_triggered &&
        !KPX_ShouldAutoUpdate(g_beta_branch ? KPX_CHANNEL_BETA : KPX_CHANNEL_STABLE,
                              g_auto_update, &g_upd_manifest))
        return;

    if (auto_triggered)
    {
        static const char *const lock_files[] = {
            "kingpin_kpx.exe", "kpxded2.exe", "kpded2_kpx.exe", "ref_kpx.dll", "ragdoll.dll", "gamex86_kpx.dll", NULL
        };
        int locked = (g_game_running > 0);
        int i;
        ResolveUpdateInstallDir(install_dir, sizeof(install_dir));
        for (i = 0; !locked && lock_files[i]; i++)
        {
            _snprintf(game_exe, sizeof(game_exe), "%s\\%s", install_dir, lock_files[i]);
            game_exe[sizeof(game_exe) - 1] = 0;
            if (KPX_IsFileLockedByRunningProcess(game_exe))
                locked = 1;
        }
        (void)ded_exe;
        if (locked)
        {
            g_upd_deferred_busy = 1;
            _snprintf(msg, sizeof(msg),
                      "Update v%s is ready - close Kingpin to install automatically (or click 'Update to v%s').",
                      g_upd_manifest.version, g_upd_manifest.version);
            msg[sizeof(msg) - 1] = 0;
            SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, msg);
            return;
        }
        lstrcpynA(g_auto_attempted_ver, g_upd_manifest.version, sizeof(g_auto_attempted_ver));
        g_upd_deferred_busy = 0;
    }

    g_upd_busy = 1;
    g_upd_auto_mode = auto_triggered ? 1 : 0;
    EnableWindow(GetDlgItem(g_hwnd, ID_BTN_UPDATE), FALSE);
    EnableWindow(GetDlgItem(g_hwnd, ID_BTN_LAUNCH), FALSE);
    EnableWindow(GetDlgItem(g_hwnd, ID_BTN_UPDATE_MENU), FALSE);
    SetUpdateButtonLabel("Updating...", 0);
    if (auto_triggered)
    {
        _snprintf(msg, sizeof(msg), "Auto-updating to KPX v%s...", g_upd_manifest.version);
        msg[sizeof(msg) - 1] = 0;
        SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, msg);
    }
    else
    {
        SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, "Starting KPX update...");
    }

    th = CreateThread(NULL, 0, ApplyUpdateThreadProc, NULL, 0, NULL);
    if (th)
        CloseHandle(th);
    else
    {
        g_upd_busy = 0;
        g_upd_auto_mode = 0;
        EnableWindow(GetDlgItem(g_hwnd, ID_BTN_UPDATE), TRUE);
        EnableWindow(GetDlgItem(g_hwnd, ID_BTN_LAUNCH), TRUE);
        EnableWindow(GetDlgItem(g_hwnd, ID_BTN_UPDATE_MENU), TRUE);
        SetUpdateButtonLabel(g_beta_branch ? "Check Beta" : "Check Updates", 0);
    }
}

static void ShowAttributionsDialog (void)
{
    char msg[1024];
    _snprintf(msg, sizeof(msg),
              "KPX (Kingpin Extended) v%s\n"
              "Created by Joyeuse\n"
              "\n"
              "Built on the work of the Kingpin community:\n"
              "  - Engine Source: Steve Carratt, SilentDuck & community\n"
              "  - kpded2 Dedicated Server: Monkey Harris (based on R1Q2)\n"
              "  - Monkey Mod (v2.1 beta): Monkey Harris, Tical & Snap\n"
              "  - C.R.A.S.H. (v0.6c2): TRAM Design, Monkey Harris & hypov8\n"
              "  - Kingpin (1999): Xatrix Entertainment (id Tech 2 / id Software)\n"
              "\n"
              "Website & downloads: " KPX_UPDATE_SITE_URL "kpx",
              KPX_VERSION_STR);
    msg[sizeof(msg) - 1] = 0;
    MessageBoxA(g_hwnd, msg, "KPX Attributions", MB_OK | MB_ICONINFORMATION);
}

static void HandleUpdateButton (void)
{
    if (g_upd_busy)
        return;
    if (!g_upd_available)
    {
        StartUpdateCheck(1);
        return;
    }
    StartUpdateInstall(0);
}

static void FormatUpdateButtonText (char *out, int out_size)
{
    if (g_beta_branch)
    {
        if (g_upd_available)
            _snprintf(out, (size_t)out_size, "%s Beta (v%s)",
                      g_installed_beta_sha[0] ? "Update" : "Install",
                      g_upd_manifest.version);
        else
            _snprintf(out, (size_t)out_size, "Beta up to date");
    }
    else if (g_upd_available)
    {
        if (g_installed_beta_sha[0] && KPX_CompareSemVer(KPX_VERSION_STR, g_upd_manifest.version) >= 0)
            _snprintf(out, (size_t)out_size, "Stable v%s", g_upd_manifest.version);
        else
            _snprintf(out, (size_t)out_size, "Update to v%s", g_upd_manifest.version);
    }
    else
    {
        _snprintf(out, (size_t)out_size, "Up to date (v" KPX_VERSION_STR ")");
    }
    out[out_size - 1] = 0;
}

static void ShowUpdateOptionsMenu (void)
{
    RECT rc;
    HMENU hm;
    int cmd;
    HWND hw_arrow = GetDlgItem(g_hwnd, ID_BTN_UPDATE_MENU);

    if (!hw_arrow)
        return;
    GetWindowRect(hw_arrow, &rc);
    hm = CreatePopupMenu();
    if (!hm)
        return;
    AppendMenuA(hm, MF_STRING | (g_auto_update ? MF_CHECKED : MF_UNCHECKED),
                IDM_AUTO_UPDATE, "Auto-update (Stable only)");
    AppendMenuA(hm, MF_SEPARATOR, 0, NULL);
    AppendMenuA(hm, MF_STRING | (!g_beta_branch ? MF_CHECKED : MF_UNCHECKED),
                IDM_BRANCH_STABLE, "Stable branch");
    AppendMenuA(hm, MF_STRING | (g_beta_branch ? MF_CHECKED : MF_UNCHECKED),
                IDM_BRANCH_BETA, "Beta branch (manual)");
    cmd = (int)TrackPopupMenu(hm, TPM_RIGHTALIGN | TPM_TOPALIGN | TPM_RETURNCMD | TPM_LEFTBUTTON,
                              rc.right, rc.bottom, 0, g_hwnd, NULL);
    DestroyMenu(hm);
    if (cmd == IDM_AUTO_UPDATE)
    {
        g_auto_update = !g_auto_update;
        SaveLauncherGameRoot();
        SetDlgItemTextA(g_hwnd, ID_EDIT_DESC,
                        g_auto_update
                            ? (g_beta_branch
                                   ? "Auto-update enabled for Stable releases (Beta builds remain manual-only)."
                                   : "Auto-update enabled: KPX will automatically install Stable updates when available.")
                            : "Auto-update disabled: KPX will notify you when updates are available.");
        if (!g_upd_busy && g_upd_available &&
            KPX_ShouldAutoUpdate(g_beta_branch ? KPX_CHANNEL_BETA : KPX_CHANNEL_STABLE,
                                 g_auto_update, &g_upd_manifest))
        {
            g_auto_attempted_ver[0] = 0;
            StartUpdateInstall(1);
        }
    }
    else if (cmd == IDM_BRANCH_STABLE || cmd == IDM_BRANCH_BETA)
    {
        int want_beta = (cmd == IDM_BRANCH_BETA) ? 1 : 0;
        if (want_beta != g_beta_branch)
        {
            g_beta_branch = want_beta;
            g_upd_etag[0] = 0;
            g_upd_available = 0;
            g_upd_deferred_busy = 0;
            g_auto_attempted_ver[0] = 0;
            SaveLauncherGameRoot();
            SetDlgItemTextA(g_hwnd, ID_EDIT_DESC,
                            g_beta_branch
                                ? "Switched to Beta branch (manual updates only; excluded from auto-updater). Checking for beta builds..."
                                : "Switched to Stable branch. Checking for Stable releases...");
            if (!g_upd_busy)
                StartUpdateCheck(1);
        }
    }
}

static void MaybeEventUpdateCheck (int ignore_cooldown)
{
    if (!g_hwnd || g_upd_busy || g_game_running > 0)
        return;
    if (!ignore_cooldown && g_have_upd_check_tick &&
        (DWORD)(GetTickCount() - g_last_upd_check_tick) < KPX_EVENT_CHECK_COOLDOWN_MS)
        return;
    StartUpdateCheck(0);
}

/* Launcher now closes cleanly on "Launch Game" instead of waiting on a background thread. */

static void LaunchGame (void)
{
    char prof_full[KPX_PATH_MAX], prof_rel[64], wdir[KPX_PATH_MAX];
    char exe[64], args[2048], exe_path[KPX_PATH_MAX], cmdline[4096], msg[1024];
    const char *latest_arg = KPX_ParseSemVer(g_latest_ver, NULL, NULL, NULL) ? g_latest_ver : KPX_VERSION_STR;
    int use_writedir = 0;
    STARTUPINFOA si;
    PROCESS_INFORMATION pi;

    GetDlgItemTextA(g_hwnd, ID_EDIT_GAMEDIR, g_game_root, sizeof(g_game_root));
    SaveLauncherGameRoot();
    SyncOptionsFromEdits();
    {
        char main_dir[KPX_PATH_MAX], pak_path[KPX_PATH_MAX];
        _snprintf(main_dir, sizeof(main_dir), "%s\\main", g_game_root);
        main_dir[sizeof(main_dir) - 1] = 0;
        _snprintf(pak_path, sizeof(pak_path), "%s\\main\\pak0.pak", g_game_root);
        pak_path[sizeof(pak_path) - 1] = 0;
        if (!DirExists(main_dir) || !FileExists(pak_path))
        {
            _snprintf(msg, sizeof(msg),
                      "Kingpin game files (main\\pak0.pak) were not found in:\n%s\n\n"
                      "Click 'Browse...' and select your Kingpin install folder (the folder that contains 'main\\pak0.pak'), "
                      "or extract all files from KPX.zip directly into your Kingpin folder.",
                      g_game_root);
            msg[sizeof(msg) - 1] = 0;
            MessageBoxA(g_hwnd, msg, "Kingpin Launcher", MB_OK | MB_ICONWARNING);
            return;
        }
    }
    use_writedir = ResolveEffectiveWriteDir(wdir, sizeof(wdir), 1);
    ActiveProfilePath(prof_full, sizeof(prof_full), prof_rel, sizeof(prof_rel), 1);

    if (!SaveProfileAtomic(&g_prof, prof_full))
    {
        _snprintf(msg, sizeof(msg),
                  "Could not save active profile:\n%s\n\n"
                  "Make sure your Game Folder points to a valid Kingpin install and Windows Defender Controlled Folder Access / folder permissions allow writes (avoid running from Desktop, Documents, or Downloads).",
                  prof_full);
        msg[sizeof(msg) - 1] = 0;
        MessageBoxA(g_hwnd, msg, "Kingpin Launcher", MB_OK | MB_ICONERROR);
        return;
    }
    if (g_prof.gamedir[0] && lstrcmpiA(g_prof.gamedir, "main") != 0)
    {
        char prof_root[KPX_PATH_MAX], main_prof_dir[KPX_PATH_MAX], main_prof_file[KPX_PATH_MAX];
        ResolveEffectiveWriteDir(prof_root, sizeof(prof_root), 1);
        _snprintf(main_prof_dir, sizeof(main_prof_dir), "%s\\main\\profiles", prof_root);
        main_prof_dir[sizeof(main_prof_dir) - 1] = 0;
        EnsureDirTree(main_prof_dir);
        _snprintf(main_prof_file, sizeof(main_prof_file), "%s\\active.cfg", main_prof_dir);
        main_prof_file[sizeof(main_prof_file) - 1] = 0;
        SaveProfileAtomic(&g_prof, main_prof_file);
    }
    g_prof_dirty = 0;
    RecordActiveProfileMtime();

    KP_ProfileBuildArgs(&g_prof, prof_rel, exe, sizeof(exe), args, sizeof(args));

    if (!ResolveTargetExePath(g_prof.target, exe, exe_path, sizeof(exe_path)))
    {
        if (g_prof.target == KP_TARGET_CLIENT || g_prof.target == KP_TARGET_LISTEN)
        {
            _snprintf(msg, sizeof(msg),
                      "Could not find kingpin_kpx.exe next to kpx_launcher.exe or in your Game Folder.\n\n"
                      "Make sure you extracted ALL files from KPX.zip into a folder (do not run kpx_launcher.exe from inside the zip), and check that Windows Defender / antivirus did not quarantine kingpin_kpx.exe.");
        }
        else
        {
            _snprintf(msg, sizeof(msg), "Executable not found:\n%s\n\nCopy your built binary there or select the correct Game Folder.", exe_path);
        }
        msg[sizeof(msg) - 1] = 0;
        MessageBoxA(g_hwnd, msg, "Kingpin Launcher", MB_OK | MB_ICONWARNING);
        return;
    }

    if (g_prof.target == KP_TARGET_CLIENT || g_prof.target == KP_TARGET_LISTEN)
    {
        char exe_dir[KPX_PATH_MAX], ref_probe[KPX_PATH_MAX], *sl;
        lstrcpynA(exe_dir, exe_path, sizeof(exe_dir));
        sl = strrchr(exe_dir, '\\');
        if (sl)
            *sl = 0;
        _snprintf(ref_probe, sizeof(ref_probe), "%s\\ref_kpx.dll", exe_dir);
        ref_probe[sizeof(ref_probe) - 1] = 0;
        if (!FileExists(ref_probe))
        {
            _snprintf(msg, sizeof(msg),
                      "Missing ref_kpx.dll next to %s.\n\n"
                      "Extract all files from KPX.zip into the same folder and check that Windows Defender / antivirus did not quarantine ref_kpx.dll.",
                      exe_path);
            msg[sizeof(msg) - 1] = 0;
            MessageBoxA(g_hwnd, msg, "Kingpin Launcher", MB_OK | MB_ICONWARNING);
            return;
        }
    }

    if (g_prof.target == KP_TARGET_KPDED2_KPX || g_prof.target == KP_TARGET_KPDED2_STOCK)
        _snprintf(cmdline, sizeof(cmdline), "\"%s\" -nocwdcheck %s", exe_path, args);
    else if (use_writedir && wdir[0])
        _snprintf(cmdline, sizeof(cmdline), "\"%s\" +set kp_writedir \"%s\" %s +set kpx_latest_version \"%s\"",
                  exe_path, wdir, args, latest_arg);
    else
        _snprintf(cmdline, sizeof(cmdline), "\"%s\" %s +set kpx_latest_version \"%s\"", exe_path, args, latest_arg);
    cmdline[sizeof(cmdline) - 1] = 0;

    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    memset(&pi, 0, sizeof(pi));
    if (!CreateProcessA(exe_path, cmdline, NULL, NULL, FALSE, 0, NULL, g_game_root, &si, &pi))
    {
        _snprintf(msg, sizeof(msg), "Failed to launch %s (Win32 error %lu).", exe_path, GetLastError());
        msg[sizeof(msg) - 1] = 0;
        MessageBoxA(g_hwnd, msg, "Kingpin Launcher", MB_OK | MB_ICONERROR);
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (g_close_after_launch)
    {
        /* Close the launcher cleanly once the game/server launches */
        PostMessageA(g_hwnd, WM_CLOSE, 0, 0);
    }
}

static HWND MakeCtrl (const char *cls, const char *txt, DWORD style, DWORD ex_style,
                      int x, int y, int w, int h, int id)
{
    HWND hw = CreateWindowExA(ex_style, cls, txt, WS_CHILD | WS_VISIBLE | style,
                              S(x), S(y), S(w), S(h), g_hwnd, (HMENU)(INT_PTR)id, GetModuleHandle(NULL), NULL);
    SendMessageA(hw, WM_SETFONT, (WPARAM)g_font, TRUE);
    return hw;
}

static void CreateLauncherFonts (UINT dpi, HFONT old_fonts[9])
{
    int i;
    old_fonts[0] = g_font;
    old_fonts[1] = g_font_bold;
    old_fonts[2] = g_font_italic;
    old_fonts[3] = g_font_header;
    old_fonts[4] = g_font_byline;
    old_fonts[5] = g_font_sub;
    old_fonts[6] = g_font_btn;
    old_fonts[7] = g_font_arrow;
    old_fonts[8] = g_font_info;

    g_font        = CreateFontA(-MulDiv(13, (int)dpi, 96), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_font_bold   = CreateFontA(-MulDiv(13, (int)dpi, 96), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_font_italic = CreateFontA(-MulDiv(13, (int)dpi, 96), 0, 0, 0, FW_NORMAL, TRUE, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_font_header = CreateFontA(-MulDiv(17, (int)dpi, 96), 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_font_byline = CreateFontA(-MulDiv(11, (int)dpi, 96), 0, 0, 0, FW_NORMAL, TRUE, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_font_sub    = CreateFontA(-MulDiv(12, (int)dpi, 96), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_font_btn    = CreateFontA(-MulDiv(15, (int)dpi, 96), 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Segoe UI");
    g_font_arrow  = CreateFontA(-MulDiv(12, (int)dpi, 96), 0, 0, 0, FW_NORMAL,   0, 0, 0, SYMBOL_CHARSET,  0, 0, DEFAULT_QUALITY,   0, "Marlett");
    g_font_info   = CreateFontA(-MulDiv(15, (int)dpi, 96), 0, 0, 0, FW_BOLD,   TRUE, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, "Georgia");

    for (i = 0; i < 9; i++)
        (void)old_fonts[i];
}

static void DestroyOldFonts (HFONT old_fonts[9])
{
    int i;
    for (i = 0; i < 9; i++)
    {
        if (old_fonts[i])
        {
            DeleteObject(old_fonts[i]);
            old_fonts[i] = NULL;
        }
    }
}

static void MoveAndFontCtrl (HWND hwnd, int id, int x, int y, int w, int h, HFONT font)
{
    HWND hw = GetDlgItem(hwnd, id);
    if (!hw)
        return;
    if (font)
        SendMessageA(hw, WM_SETFONT, (WPARAM)font, FALSE);
    MoveWindow(hw, S(x), S(y), S(w), S(h), TRUE);
}

static void SetEditMarginsDpi (HWND hwnd, int id, int lm96, int rm96)
{
    HWND hw = GetDlgItem(hwnd, id);
    if (hw)
        SendMessageA(hw, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(lm96), S(rm96)));
}

static void LayoutControlsForDpi (HWND hwnd)
{
    HWND hw;

    /* Header buttons */
    MoveAndFontCtrl(hwnd, ID_BTN_UPDATE_MENU, 754, 19, 20, 26, g_font_arrow);
    MoveAndFontCtrl(hwnd, ID_BTN_LOAD_PROF,   780, 19, 98, 26, g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_SAVE_PROF,   884, 19, 98, 26, g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_INFO,        986, 19, 26, 26, g_font);
    SetUpdateButtonLabel(g_upd_btn_txt, g_upd_btn_bold);

    /* Left column */
    MoveAndFontCtrl(hwnd, ID_STC_MODE,        14, 80,  294, 18,  g_font);
    MoveAndFontCtrl(hwnd, ID_CMB_TARGET,      14, 99,  294, 120, g_font);
    MoveAndFontCtrl(hwnd, ID_STC_PRESET,      14, 132, 294, 18,  g_font);
    MoveAndFontCtrl(hwnd, ID_CMB_PRESET,      14, 151, 294, 180, g_font);
    hw = GetDlgItem(hwnd, ID_CMB_PRESET);
    if (hw)
    {
        SendMessageA(hw, CB_SETDROPPEDWIDTH, (WPARAM)S(450), 0);
        SendMessageA(hw, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)S(18));
        SendMessageA(hw, CB_SETITEMHEIGHT, 0, (LPARAM)S(20));
    }
    MoveAndFontCtrl(hwnd, ID_STC_BASE,        14, 184, 294, 18,  g_font);
    MoveAndFontCtrl(hwnd, ID_CMB_BASE,        14, 203, 294, 320, g_font);
    MoveAndFontCtrl(hwnd, ID_STC_GAMEDIR,     14, 236, 294, 18,  g_font);
    MoveAndFontCtrl(hwnd, ID_EDIT_GAMEDIR,    14, 255, 212, 22,  g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_GAMEDIR, 1, 3);
    MoveAndFontCtrl(hwnd, ID_BTN_BROWSE,      232, 254, 76, 24,  g_font);

    MoveAndFontCtrl(hwnd, ID_STC_OPT_TITLE,   18, 294, 286, 18, g_font_bold);
    MoveAndFontCtrl(hwnd, ID_STC_OPT_MAP,     18, 320, 76,  18, g_font);
    MoveAndFontCtrl(hwnd, ID_EDIT_MAP,        98, 317, 206, 22, g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_MAP, 3, 3);
    MoveAndFontCtrl(hwnd, ID_STC_OPT_MAXC,    18, 350, 78,  18, g_font);
    MoveAndFontCtrl(hwnd, ID_EDIT_MAXCLIENTS, 98, 347, 56,  22, g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_MAXCLIENTS, 3, 3);
    MoveAndFontCtrl(hwnd, ID_STC_OPT_PORT,    164, 350, 34,  18, g_font);
    MoveAndFontCtrl(hwnd, ID_EDIT_PORT,       200, 347, 104, 22, g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_PORT, 3, 3);
    MoveAndFontCtrl(hwnd, ID_STC_OPT_EXTRA,   18, 380, 76,  18, g_font);
    MoveAndFontCtrl(hwnd, ID_EDIT_EXTRA,      98, 377, 206, 22, g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_EXTRA, 3, 3);
    MoveAndFontCtrl(hwnd, ID_STC_OPT_HINT,    18, 412, 286, 40, g_font);

    /* Right column: tabbed lists */
    MoveAndFontCtrl(hwnd, ID_TAB_LISTS,        324, 80,  688, 382, g_font);
    MoveAndFontCtrl(hwnd, ID_LV_PACKS,         336, 114, 664, 304, g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_PACK_UP,      336, 424, 162, 26,  g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_PACK_DOWN,    504, 424, 161, 26,  g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_PACK_ADD,     671, 424, 161, 26,  g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_PACK_REFRESH, 838, 424, 162, 26,  g_font);

    MoveAndFontCtrl(hwnd, ID_LV_FEATURES,      336, 114, 664, 304, g_font);
    MoveAndFontCtrl(hwnd, ID_STC_FEAT_FILTER,  738, 77,  42,  20,  g_font);
    MoveAndFontCtrl(hwnd, ID_EDIT_FEAT_FILTER, 784, 76,  228, 22,  g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_FEAT_FILTER, 3, 3);
    MoveAndFontCtrl(hwnd, ID_STC_FEAT_VAL,     336, 428, 344, 20,  g_font);
    MoveAndFontCtrl(hwnd, ID_EDIT_FEAT_VAL,    686, 425, 110, 24,  g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_FEAT_VAL, 3, 3);
    MoveAndFontCtrl(hwnd, ID_BTN_FEAT_SET,     804, 424, 92,  26,  g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_FEAT_DEFAULT, 902, 424, 98,  26,  g_font);

    MoveAndFontCtrl(hwnd, ID_LV_MAPS,          336, 114, 664, 304, g_font);
    MoveAndFontCtrl(hwnd, ID_STC_MAP_FILTER,   336, 428, 40,  20,  g_font);
    MoveAndFontCtrl(hwnd, ID_EDIT_MAP_FILTER,  378, 425, 244, 24,  g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_MAP_FILTER, 3, 3);
    MoveAndFontCtrl(hwnd, ID_STC_MAP_COUNT,    630, 428, 264, 20,  g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_MAP_REFRESH,  902, 424, 98,  26,  g_font);

    /* Rescale ListView column widths crisply for new DPI */
    hw = GetDlgItem(hwnd, ID_LV_FEATURES);
    if (hw)
    {
        ListView_SetColumnWidth(hw, 0, S(212));
        ListView_SetColumnWidth(hw, 1, S(76));
        ListView_SetColumnWidth(hw, 2, S(78));
        ListView_SetColumnWidth(hw, 3, S(84));
        ListView_SetColumnWidth(hw, 4, S(48));
        ListView_SetColumnWidth(hw, 5, S(145));
    }
    hw = GetDlgItem(hwnd, ID_LV_PACKS);
    if (hw)
    {
        ListView_SetColumnWidth(hw, 0, S(222));
        ListView_SetColumnWidth(hw, 1, S(100));
        ListView_SetColumnWidth(hw, 2, S(104));
        ListView_SetColumnWidth(hw, 3, S(217));
    }
    hw = GetDlgItem(hwnd, ID_LV_MAPS);
    if (hw)
    {
        ListView_SetColumnWidth(hw, 0, S(216));
        ListView_SetColumnWidth(hw, 1, S(236));
        ListView_SetColumnWidth(hw, 2, S(86));
        ListView_SetColumnWidth(hw, 3, S(102));
    }

    /* Bottom bar */
    MoveAndFontCtrl(hwnd, ID_EDIT_DESC,        14,  472, 998, 44, g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_DESC, 3, 3);
    MoveAndFontCtrl(hwnd, ID_EDIT_PREVIEW,     14,  524, 576, 34, g_font);
    SetEditMarginsDpi(hwnd, ID_EDIT_PREVIEW, 3, 3);
    MoveAndFontCtrl(hwnd, ID_CHK_VR_MODE,      598, 529, 82,  24, g_font);
    MoveAndFontCtrl(hwnd, ID_CHK_CLOSE_LAUNCH, 686, 529, 134, 24, g_font);
    MoveAndFontCtrl(hwnd, ID_BTN_LAUNCH,       826, 520, 186, 40, g_font_btn);

    SwitchListTab(g_active_tab);
}

static LRESULT CALLBACK LauncherWndProc (HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    switch (msg)
    {
    case WM_CREATE:
    {
        HWND cmb, tab_hw;
        TCITEMA tie;
        HICON hico;
        HFONT old_fonts[9];
        int i;
        g_hwnd = hwnd;
        InterlockedExchange(&g_maps_closing, 0);
        g_dpi = QueryWindowDpi(hwnd);
        CreateLauncherFonts(g_dpi, old_fonts);
        DestroyOldFonts(old_fonts);

        hico = LoadIconA(GetModuleHandle(NULL), MAKEINTRESOURCEA(IDI_KPX_ICON));
        if (hico)
        {
            SendMessageA(hwnd, WM_SETICON, ICON_BIG, (LPARAM)hico);
            SendMessageA(hwnd, WM_SETICON, ICON_SMALL, (LPARAM)hico);
        }
        g_logo_bmp = (HBITMAP)LoadImageA(GetModuleHandle(NULL), MAKEINTRESOURCEA(IDB_KPX_LOGO), IMAGE_BITMAP, 0, 0, LR_DEFAULTCOLOR);
        g_brush_panel = CreateSolidBrush(RGB(224, 224, 224));

        /* Header actions (right side of dark gold banner) */
        MakeCtrl("BUTTON", "Check Updates", BS_PUSHBUTTON | WS_TABSTOP, 0, 624, 19, 130, 26, ID_BTN_UPDATE);
        SendMessageA(MakeCtrl("BUTTON", "6", BS_PUSHBUTTON | WS_TABSTOP, 0, 754, 19, 20, 26, ID_BTN_UPDATE_MENU),
                     WM_SETFONT, (WPARAM)g_font_arrow, TRUE);
        MakeCtrl("BUTTON", "Load Profile...", BS_PUSHBUTTON | WS_TABSTOP, 0, 780, 19, 98, 26, ID_BTN_LOAD_PROF);
        MakeCtrl("BUTTON", "Save Profile...", BS_PUSHBUTTON | WS_TABSTOP, 0, 884, 19, 98, 26, ID_BTN_SAVE_PROF);
        {
            HWND btn_info = MakeCtrl("BUTTON", "i", BS_OWNERDRAW | WS_TABSTOP, 0, 986, 19, 26, 26, ID_BTN_INFO);
            g_hwnd_tip = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, NULL,
                                         WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                                         CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                         hwnd, NULL, GetModuleHandle(NULL), NULL);
            if (g_hwnd_tip && btn_info)
            {
                TOOLINFOA ti;
                memset(&ti, 0, sizeof(ti));
                ti.cbSize = sizeof(ti);
                ti.uFlags = TTF_SUBCLASS | TTF_IDISHWND;
                ti.hwnd = hwnd;
                ti.uId = (UINT_PTR)btn_info;
                ti.lpszText = "KPX Attributions & Credits";
                SendMessageA(g_hwnd_tip, TTM_ADDTOOLA, 0, (LPARAM)&ti);
            }
        }

        /* Left column: essentials */
        MakeCtrl("STATIC", "Mode:", 0, 0, 14, 80, 294, 18, ID_STC_MODE);
        cmb = MakeCtrl("COMBOBOX", "", CBS_DROPDOWNLIST | WS_TABSTOP, 0, 14, 99, 294, 120, ID_CMB_TARGET);
        SendMessageA(cmb, CB_ADDSTRING, 0, (LPARAM)"Play Game");
        SendMessageA(cmb, CB_ADDSTRING, 0, (LPARAM)"Host Dedicated Server");

        MakeCtrl("STATIC", "Preset:", 0, 0, 14, 132, 294, 18, ID_STC_PRESET);
        cmb = MakeCtrl("COMBOBOX", "", CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_TABSTOP, 0, 14, 151, 294, 180, ID_CMB_PRESET);
        SendMessageA(cmb, CB_SETDROPPEDWIDTH, (WPARAM)S(450), 0);
        SendMessageA(cmb, CB_SETITEMHEIGHT, (WPARAM)-1, (LPARAM)S(18));
        SendMessageA(cmb, CB_SETITEMHEIGHT, 0, (LPARAM)S(20));
        for (i = 0; i <= KP_PRESET_CUSTOM; i++)
            SendMessageA(cmb, CB_ADDSTRING, 0, (LPARAM)KP_PresetName((kp_preset_t)i));

        MakeCtrl("STATIC", "Base Mod (Game Rules):", 0, 0, 14, 184, 294, 18, ID_STC_BASE);
        MakeCtrl("COMBOBOX", "", CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP, 0, 14, 203, 294, 320, ID_CMB_BASE);

        MakeCtrl("STATIC", "Kingpin Folder:", 0, 0, 14, 236, 294, 18, ID_STC_GAMEDIR);
        SendMessageA(MakeCtrl("EDIT", g_game_root, ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 14, 255, 212, 22, ID_EDIT_GAMEDIR),
                     EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(1), S(3)));
        MakeCtrl("BUTTON", "Browse...", BS_PUSHBUTTON | WS_TABSTOP, 0, 232, 254, 76, 24, ID_BTN_BROWSE);

        SendMessageA(MakeCtrl("STATIC", "Match / Server Options", 0, 0, 18, 294, 286, 18, ID_STC_OPT_TITLE),
                     WM_SETFONT, (WPARAM)g_font_bold, TRUE);
        MakeCtrl("STATIC", "Map:", 0, 0, 18, 320, 76, 18, ID_STC_OPT_MAP);
        SendMessageA(MakeCtrl("EDIT", "", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 98, 317, 206, 22, ID_EDIT_MAP),
                     EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
        MakeCtrl("STATIC", "Max Players:", SS_LEFTNOWORDWRAP, 0, 18, 350, 78, 18, ID_STC_OPT_MAXC);
        SendMessageA(MakeCtrl("EDIT", "32", ES_NUMBER | WS_TABSTOP, WS_EX_CLIENTEDGE, 98, 347, 56, 22, ID_EDIT_MAXCLIENTS),
                     EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
        MakeCtrl("STATIC", "Port:", 0, 0, 164, 350, 34, 18, ID_STC_OPT_PORT);
        SendMessageA(MakeCtrl("EDIT", "31510", ES_NUMBER | WS_TABSTOP, WS_EX_CLIENTEDGE, 200, 347, 104, 22, ID_EDIT_PORT),
                     EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
        MakeCtrl("STATIC", "Extra Args:", 0, 0, 18, 380, 76, 18, ID_STC_OPT_EXTRA);
        SendMessageA(MakeCtrl("EDIT", "", ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 98, 377, 206, 22, ID_EDIT_EXTRA),
                     EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
        MakeCtrl("STATIC", "Leave Map blank to open the main menu. Pick a Map to jump right in or host.", 0, 0, 18, 412, 286, 40, ID_STC_OPT_HINT);

        /* Right column: single tabbed list */
        tab_hw = MakeCtrl(WC_TABCONTROLA, "", WS_CLIPSIBLINGS | WS_TABSTOP, 0, 324, 80, 688, 382, ID_TAB_LISTS);
        memset(&tie, 0, sizeof(tie));
        tie.mask = TCIF_TEXT;
        tie.pszText = "Mods && Stack";
        TabCtrl_InsertItem(tab_hw, 0, &tie);
        tie.pszText = "Features && Settings";
        TabCtrl_InsertItem(tab_hw, 1, &tie);
        tie.pszText = "Maps";
        TabCtrl_InsertItem(tab_hw, 2, &tie);

        InitPackListView(MakeCtrl(WC_LISTVIEWA, "", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_CLIPSIBLINGS | WS_TABSTOP,
                                  WS_EX_CLIENTEDGE, 336, 114, 664, 304, ID_LV_PACKS));
        MakeCtrl("BUTTON", "Move Up", BS_PUSHBUTTON | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 336, 424, 162, 26, ID_BTN_PACK_UP);
        MakeCtrl("BUTTON", "Move Down", BS_PUSHBUTTON | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 504, 424, 161, 26, ID_BTN_PACK_DOWN);
        MakeCtrl("BUTTON", "Add Folder", BS_PUSHBUTTON | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 671, 424, 161, 26, ID_BTN_PACK_ADD);
        MakeCtrl("BUTTON", "Refresh", BS_PUSHBUTTON | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 838, 424, 162, 26, ID_BTN_PACK_REFRESH);

        InitFeatureListView(MakeCtrl(WC_LISTVIEWA, "", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | WS_CLIPSIBLINGS | WS_TABSTOP,
                                     WS_EX_CLIENTEDGE, 336, 114, 664, 304, ID_LV_FEATURES));
        MakeCtrl("STATIC", "Filter:", SS_RIGHT | SS_CENTERIMAGE | WS_CLIPSIBLINGS, 0, 738, 77, 42, 20, ID_STC_FEAT_FILTER);
        {
            HWND h_ff = MakeCtrl("EDIT", "", ES_AUTOHSCROLL | WS_CLIPSIBLINGS | WS_TABSTOP,
                                 WS_EX_CLIENTEDGE, 784, 76, 228, 22, ID_EDIT_FEAT_FILTER);
            SendMessageA(h_ff, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
            SendMessageW(h_ff, EM_SETCUEBANNER, TRUE, (LPARAM)L"Filter features or cvars...");
        }
        MakeCtrl("STATIC", "Numeric value (select a numeric row above to edit):",
                 SS_LEFTNOWORDWRAP | WS_CLIPSIBLINGS, 0, 336, 428, 344, 20, ID_STC_FEAT_VAL);
        SendMessageA(MakeCtrl("EDIT", "", ES_AUTOHSCROLL | WS_CLIPSIBLINGS | WS_TABSTOP,
                              WS_EX_CLIENTEDGE, 686, 425, 110, 24, ID_EDIT_FEAT_VAL),
                     EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
        MakeCtrl("BUTTON", "Set", BS_PUSHBUTTON | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 804, 424, 92, 26, ID_BTN_FEAT_SET);
        MakeCtrl("BUTTON", "Default", BS_PUSHBUTTON | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 902, 424, 98, 26, ID_BTN_FEAT_DEFAULT);

        InitMapsListView(MakeCtrl(WC_LISTVIEWA, "", LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_OWNERDATA | WS_CLIPSIBLINGS | WS_TABSTOP,
                                  WS_EX_CLIENTEDGE, 336, 114, 664, 304, ID_LV_MAPS));
        MakeCtrl("STATIC", "Filter:", SS_LEFTNOWORDWRAP | WS_CLIPSIBLINGS, 0, 336, 428, 40, 20, ID_STC_MAP_FILTER);
        {
            HWND h_mf = MakeCtrl("EDIT", "", ES_AUTOHSCROLL | WS_CLIPSIBLINGS | WS_TABSTOP,
                                 WS_EX_CLIENTEDGE, 378, 425, 244, 24, ID_EDIT_MAP_FILTER);
            SendMessageA(h_mf, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
            SendMessageW(h_mf, EM_SETCUEBANNER, TRUE, (LPARAM)L"Filter maps or locations...");
        }
        MakeCtrl("STATIC", "0 maps (double-click to use)", SS_LEFTNOWORDWRAP | WS_CLIPSIBLINGS, 0, 630, 428, 264, 20, ID_STC_MAP_COUNT);
        MakeCtrl("BUTTON", "Refresh", BS_PUSHBUTTON | WS_CLIPSIBLINGS | WS_TABSTOP, 0, 902, 424, 98, 26, ID_BTN_MAP_REFRESH);

        /* Bottom bar: item description, launch command preview, Kingpin Gold action button */
        SendMessageA(MakeCtrl("EDIT", "Select any mod layer or feature above to inspect what it does and whether it is KPX-compatible.",
                              ES_MULTILINE | ES_READONLY, WS_EX_CLIENTEDGE, 14, 472, 998, 44, ID_EDIT_DESC),
                     EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
        SendMessageA(MakeCtrl("EDIT", "", ES_AUTOHSCROLL | ES_READONLY, WS_EX_CLIENTEDGE, 14, 524, 576, 34, ID_EDIT_PREVIEW),
                     EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(3), S(3)));
        MakeCtrl("BUTTON", "VR Mode", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 598, 529, 82, 24, ID_CHK_VR_MODE);
        SendMessageA(MakeCtrl("BUTTON", "Close after launch", BS_AUTOCHECKBOX | WS_TABSTOP, 0, 686, 529, 134, 24, ID_CHK_CLOSE_LAUNCH),
                     BM_SETCHECK, g_close_after_launch ? BST_CHECKED : BST_UNCHECKED, 0);
        MakeCtrl("BUTTON", "LAUNCH GAME", BS_OWNERDRAW | WS_TABSTOP, 0, 826, 520, 186, 40, ID_BTN_LAUNCH);

        SwitchListTab(0);
        {
            LoadStartupProfile();
            PopulateGameplayBases();
            ScanPackFolder();
            RefreshControlsFromProfile();
            StartUpdateCheck(0);
        }
        return 0;
    }

    case WM_DPICHANGED:
    {
        UINT new_dpi = HIWORD(wparam);
        const RECT *prc = (const RECT *)lparam;
        if (new_dpi >= 72 && new_dpi <= 480)
        {
            HFONT old_fonts[9];
            g_dpi = new_dpi;
            CreateLauncherFonts(g_dpi, old_fonts);
            if (prc)
            {
                int ww = prc->right - prc->left;
                int wh = prc->bottom - prc->top;
                CalcWindowSizeForDpi(g_dpi, KPX_BASE_CLIENT_W, KPX_BASE_CLIENT_H,
                                     (DWORD)GetWindowLongPtrA(hwnd, GWL_STYLE),
                                     (DWORD)GetWindowLongPtrA(hwnd, GWL_EXSTYLE),
                                     &ww, &wh);
                SetWindowPos(hwnd, NULL, prc->left, prc->top, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
            }
            LayoutControlsForDpi(hwnd);
            DestroyOldFonts(old_fonts);
            InvalidateRect(hwnd, NULL, TRUE);
        }
        return 0;
    }

    case WM_PAINT:
    {
        PAINTSTRUCT ps;
        HDC hdc = BeginPaint(hwnd, &ps);
        RECT cr, hdr, bar, panel, rt;
        HBRUSH b_dark = CreateSolidBrush(RGB(20, 18, 16));
        HBRUSH b_gold = CreateSolidBrush(RGB(221, 161, 62));
        HBRUSH b_border = CreateSolidBrush(RGB(196, 196, 196));
        HFONT oldf;

        GetClientRect(hwnd, &cr);
        hdr.left = 0; hdr.top = 0; hdr.right = cr.right; hdr.bottom = S(64);
        bar.left = 0; bar.top = S(64); bar.right = cr.right; bar.bottom = S(66);
        FillRect(hdc, &hdr, b_dark);
        FillRect(hdc, &bar, b_gold);
        DeleteObject(b_dark);
        DeleteObject(b_gold);

        panel.left = S(8); panel.top = S(286); panel.right = S(314); panel.bottom = S(462);
        if (g_brush_panel)
            FillRect(hdc, &panel, g_brush_panel);
        FrameRect(hdc, &panel, b_border);
        DeleteObject(b_border);

        if (g_logo_bmp)
        {
            HDC mem = CreateCompatibleDC(hdc);
            BITMAP bm;
            HBITMAP oldb = (HBITMAP)SelectObject(mem, g_logo_bmp);
            GetObjectA(g_logo_bmp, sizeof(bm), &bm);
            if (g_dpi == 96)
            {
                BitBlt(hdc, 12, (64 - bm.bmHeight) / 2, bm.bmWidth, bm.bmHeight, mem, 0, 0, SRCCOPY);
            }
            else
            {
                int dw = S(bm.bmWidth);
                int dh = S(bm.bmHeight);
                int prev_mode = SetStretchBltMode(hdc, HALFTONE);
                SetBrushOrgEx(hdc, 0, 0, NULL);
                StretchBlt(hdc, S(12), (S(64) - dh) / 2, dw, dh, mem, 0, 0, bm.bmWidth, bm.bmHeight, SRCCOPY);
                SetStretchBltMode(hdc, prev_mode);
            }
            SelectObject(mem, oldb);
            DeleteDC(mem);
        }

        SetBkMode(hdc, TRANSPARENT);
        oldf = (HFONT)SelectObject(hdc, g_font_header);
        SetTextColor(hdc, RGB(239, 223, 154));
        rt.left = S(198); rt.top = S(11); rt.right = S(620); rt.bottom = S(34);
        DrawTextA(hdc, "KINGPIN KPX LAUNCHER", -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        {
            SIZE sz_title;
            GetTextExtentPoint32A(hdc, "KINGPIN KPX LAUNCHER", 20, &sz_title);
            SelectObject(hdc, g_font_byline);
            SetTextColor(hdc, RGB(172, 158, 130));
            rt.left = S(198) + sz_title.cx + S(8); rt.top = S(15); rt.right = S(620); rt.bottom = S(34);
            DrawTextA(hdc, "(by Joyeuse)", -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        }

        SelectObject(hdc, g_font_sub);
        SetTextColor(hdc, RGB(178, 170, 158));
        rt.left = S(198); rt.top = S(34); rt.right = S(472); rt.bottom = S(53);
        DrawTextA(hdc, "Multi-Mod Stacking & Extended Engine  -  v" KPX_VERSION_STR, -1, &rt,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(hdc, oldf);

        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_NOTIFY:
    {
        LPNMHDR hdr = (LPNMHDR)lparam;
        if (!g_updating && hdr->idFrom == ID_LV_FEATURES && hdr->code == LVN_ITEMCHANGED)
        {
            LPNMLISTVIEW pnm = (LPNMLISTVIEW)lparam;
            int fi = (pnm->iItem >= 0 && pnm->iItem < g_feat_view_count) ? g_feat_view[pnm->iItem] : -1;
            if (fi >= 0 && fi < KP_FeatureCount())
            {
                if ((pnm->uChanged & LVIF_STATE) && ((pnm->uNewState ^ pnm->uOldState) & LVIS_STATEIMAGEMASK))
                {
                    const kp_feature_t *f = KP_FeatureGet(fi);
                    int checked = ((pnm->uNewState & LVIS_STATEIMAGEMASK) >> 12) == 2;
                    if (KP_FeatureIsNumeric(f))
                    {
                        if (_stricmp(f->cvar, "sv_auto_balance") == 0)
                            KP_ProfileSetFloat(&g_prof, fi, checked ? 1.0f : 0.0f);
                        else if (_stricmp(f->cvar, "cl_autorecord") == 0)
                            KP_ProfileSetFloat(&g_prof, fi, checked ? 20.0f : 0.0f);
                        else if (_stricmp(f->cvar, "sv_autorecord") == 0)
                            KP_ProfileSetFloat(&g_prof, fi, checked ? 50.0f : 0.0f);
                        else if (!checked)
                            KP_ProfileResetFeature(&g_prof, fi);
                        else
                            g_prof.enabled[fi] = 1;
                    }
                    else
                    {
                        g_prof.enabled[fi] = checked ? 1 : 0;
                    }
                    g_prof_dirty = 1;
                    KP_ProfileNormalize(&g_prof);
                    RefreshControlsFromProfile();
                }
                if ((pnm->uNewState & LVIS_SELECTED) && !(pnm->uOldState & LVIS_SELECTED))
                {
                    const kp_feature_t *f = KP_FeatureGet(fi);
                    char info[512];
                    g_feat_sel_idx = fi;
                    _snprintf(info, sizeof(info), "%s (%s) - %s [%s | %s | %s | By: %s]",
                              f->label, f->cvar, f->description, KP_ApplyLabel(f->apply),
                              KP_FeatureIsServerOpt(f) ? "Server Option" : "Client Feature",
                              (f->compat_flags & KP_COMPAT_STOCK_NET) ? "Stock/kpded2 Net Safe" : "KPX Protocol Required",
                              (f->contributor && f->contributor[0]) ? f->contributor : "-");
                    info[sizeof(info) - 1] = 0;
                    SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, info);
                    UpdateFeatureNumericBar(fi);
                }
            }
        }
        else if (!g_updating && hdr->idFrom == ID_LV_PACKS && hdr->code == LVN_ITEMCHANGED)
        {
            LPNMLISTVIEW pnm = (LPNMLISTVIEW)lparam;
            if (pnm->iItem >= 0 && pnm->iItem < g_prof.num_packs)
            {
                if ((pnm->uChanged & LVIF_STATE) && ((pnm->uNewState ^ pnm->uOldState) & LVIS_STATEIMAGEMASK))
                {
                    int checked = ((pnm->uNewState & LVIS_STATEIMAGEMASK) >> 12) == 2;
                    g_prof.pack_enabled[pnm->iItem] = checked ? 1 : 0;
                    g_prof_dirty = 1;
                    UpdatePreview();
                }
                if ((pnm->uNewState & LVIS_SELECTED) && !(pnm->uOldState & LVIS_SELECTED))
                {
                    char info[512], cbuf[128];
                    const char *name = g_prof.pack_dirs[pnm->iItem];
                    const char *mtype = ClassifyModLayer(name);
                    const char *kpx_s = ClassifyModKpx(name);
                    const char *contrib = ClassifyModContributor(name, cbuf, sizeof(cbuf));
                    if (contrib && contrib[0] && strcmp(contrib, "-") != 0)
                        _snprintf(info, sizeof(info), "%s - %s | KPX: %s | By: %s", name, mtype, kpx_s, contrib);
                    else
                        _snprintf(info, sizeof(info), "%s - %s | KPX: %s", name, mtype, kpx_s);
                    info[sizeof(info) - 1] = 0;
                    SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, info);
                }
            }
        }
        else if (hdr->idFrom == ID_LV_MAPS && hdr->code == LVN_GETDISPINFOA)
        {
            NMLVDISPINFOA *di = (NMLVDISPINFOA *)lparam;
            if ((di->item.mask & LVIF_TEXT) && di->item.pszText && di->item.cchTextMax > 0)
            {
                if (g_maps_scanning)
                {
                    if (di->item.iItem == 0 && di->item.iSubItem == 0)
                        lstrcpynA(di->item.pszText, "Scanning maps...", di->item.cchTextMax);
                    else
                        di->item.pszText[0] = 0;
                }
                else if (di->item.iItem >= 0 && di->item.iItem < g_maps.view_count)
                {
                    const kp_lmap_entry_t *e = &g_maps.items[g_maps.view[di->item.iItem]];
                    if (di->item.iSubItem == 0)
                        lstrcpynA(di->item.pszText, e->bsp, di->item.cchTextMax);
                    else if (di->item.iSubItem == 1)
                        lstrcpynA(di->item.pszText, e->rel_loc, di->item.cchTextMax);
                    else if (di->item.iSubItem == 2)
                    {
                        _snprintf(di->item.pszText, (size_t)di->item.cchTextMax, "%d", e->plays);
                        di->item.pszText[di->item.cchTextMax - 1] = 0;
                    }
                    else if (di->item.iSubItem == 3)
                        KP_LMaps_FormatDate(e->mtime, di->item.pszText, di->item.cchTextMax);
                }
            }
        }
        else if (hdr->idFrom == ID_LV_MAPS && hdr->code == LVN_COLUMNCLICK)
        {
            LPNMLISTVIEW pnm = (LPNMLISTVIEW)lparam;
            KP_LMaps_ToggleSortColumn(&g_maps, pnm->iSubItem);
            RefreshMapsListView();
        }
        else if (!g_updating && !g_maps_scanning && hdr->idFrom == ID_LV_MAPS && hdr->code == LVN_ITEMCHANGED)
        {
            LPNMLISTVIEW pnm = (LPNMLISTVIEW)lparam;
            if ((pnm->uNewState & LVIS_SELECTED) && !(pnm->uOldState & LVIS_SELECTED) &&
                pnm->iItem >= 0 && pnm->iItem < g_maps.view_count)
            {
                char info[512];
                KP_LMaps_FormatDetail(&g_maps.items[g_maps.view[pnm->iItem]], info, sizeof(info));
                SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, info);
            }
        }
        else if (!g_updating && !g_maps_scanning && hdr->idFrom == ID_LV_MAPS && (hdr->code == NM_DBLCLK || hdr->code == LVN_ITEMACTIVATE))
        {
            LPNMITEMACTIVATE pia = (LPNMITEMACTIVATE)lparam;
            int idx = (pia && pia->iItem >= 0) ? pia->iItem : ListView_GetNextItem(hdr->hwndFrom, -1, LVNI_SELECTED);
            if (idx >= 0)
                SelectMapIntoField(idx);
        }
        else if (hdr->idFrom == ID_TAB_LISTS && hdr->code == TCN_SELCHANGE)
        {
            int cur = TabCtrl_GetCurSel(hdr->hwndFrom);
            SwitchListTab((cur >= 0 && cur <= 2) ? cur : 0);
        }
        break;
    }

    case WM_COMMAND:
    {
        int id = LOWORD(wparam);
        int code = HIWORD(wparam);
        if (g_updating)
            break;

        if (id == ID_BTN_BROWSE)
            BrowseGameDir();
        else if (id == ID_BTN_PACK_UP)
            MoveSelectedPack(-1);
        else if (id == ID_BTN_PACK_DOWN)
            MoveSelectedPack(1);
        else if (id == ID_BTN_PACK_ADD)
            AddCustomPackFolder();
        else if (id == ID_BTN_PACK_REFRESH)
        {
            GetDlgItemTextA(g_hwnd, ID_EDIT_GAMEDIR, g_game_root, sizeof(g_game_root));
            PopulateGameplayBases();
            ScanPackFolder();
            InvalidateMapsCache();
            RefreshControlsFromProfile();
        }
        else if (id == ID_BTN_MAP_REFRESH && code == BN_CLICKED)
        {
            GetDlgItemTextA(g_hwnd, ID_EDIT_GAMEDIR, g_game_root, sizeof(g_game_root));
            StartAsyncMapsScan();
        }
        else if (id == ID_EDIT_MAP_FILTER && code == EN_CHANGE)
        {
            if (!g_maps_scanning)
                RefreshMapsListView();
        }
        else if (id == ID_EDIT_FEAT_FILTER && code == EN_CHANGE)
        {
            RebuildFeatureListView();
        }
        else if (id == ID_BTN_FEAT_SET && code == BN_CLICKED)
        {
            HWND lv_f = GetDlgItem(g_hwnd, ID_LV_FEATURES);
            int sel = GetSelectedFeatureIndex(lv_f);
            const kp_feature_t *f = (sel >= 0 && sel < KP_FeatureCount()) ? KP_FeatureGet(sel) : NULL;
            if (f && KP_FeatureIsNumeric(f))
            {
                char buf[64];
                GetDlgItemTextA(g_hwnd, ID_EDIT_FEAT_VAL, buf, sizeof(buf));
                KP_ProfileSetFloat(&g_prof, sel, (float)atof(buf));
                g_prof_dirty = 1;
                KP_ProfileNormalize(&g_prof);
                RefreshControlsFromProfile();
            }
        }
        else if (id == ID_BTN_FEAT_DEFAULT && code == BN_CLICKED)
        {
            HWND lv_f = GetDlgItem(g_hwnd, ID_LV_FEATURES);
            int sel = GetSelectedFeatureIndex(lv_f);
            const kp_feature_t *f = (sel >= 0 && sel < KP_FeatureCount()) ? KP_FeatureGet(sel) : NULL;
            if (f && KP_FeatureIsNumeric(f))
            {
                KP_ProfileResetFeature(&g_prof, sel);
                g_prof_dirty = 1;
                KP_ProfileNormalize(&g_prof);
                RefreshControlsFromProfile();
            }
        }
        else if (id == ID_BTN_UPDATE && code == BN_CLICKED)
            HandleUpdateButton();
        else if (id == ID_BTN_UPDATE_MENU && code == BN_CLICKED)
            ShowUpdateOptionsMenu();
        else if (id == ID_BTN_LOAD_PROF)
            LoadProfileDialog();
        else if (id == ID_BTN_SAVE_PROF)
            SaveProfileDialog();
        else if (id == ID_BTN_INFO && code == BN_CLICKED)
            ShowAttributionsDialog();
        else if (id == ID_BTN_LAUNCH)
            LaunchGame();
        else if (id == ID_CHK_VR_MODE && code == BN_CLICKED)
        {
            int vr_idx = KP_FeatureFind("vr_enable");
            if (vr_idx >= 0)
            {
                g_prof.enabled[vr_idx] = (SendDlgItemMessageA(g_hwnd, ID_CHK_VR_MODE, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
                g_prof_dirty = 1;
                KP_ProfileNormalize(&g_prof);
                RefreshControlsFromProfile();
            }
        }
        else if (id == ID_CHK_CLOSE_LAUNCH && code == BN_CLICKED)
        {
            g_close_after_launch = (SendDlgItemMessageA(g_hwnd, ID_CHK_CLOSE_LAUNCH, BM_GETCHECK, 0, 0) == BST_CHECKED) ? 1 : 0;
            SaveLauncherGameRoot();
        }
        else if (id == ID_CMB_TARGET && code == CBN_SELCHANGE)
        {
            int sel = (int)SendDlgItemMessageA(g_hwnd, ID_CMB_TARGET, CB_GETCURSEL, 0, 0);
            if (sel == 1)
                g_prof.target = KP_TARGET_KPDED2_KPX;
            else
                g_prof.target = (g_prof.map[0]) ? KP_TARGET_LISTEN : KP_TARGET_CLIENT;
            KP_ProfileNormalize(&g_prof);
            RefreshControlsFromProfile();
            ShowBaseKpxStatus();
            SaveLauncherStateProfile();
        }
        else if (id == ID_CMB_PRESET && code == CBN_SELCHANGE)
        {
            int sel = (int)SendDlgItemMessageA(g_hwnd, ID_CMB_PRESET, CB_GETCURSEL, 0, 0);
            if (sel >= 0 && sel < KP_PRESET_CUSTOM)
            {
                ApplyPresetPreservingUserFields((kp_preset_t)sel);
                ShowBaseKpxStatus();
                SaveLauncherStateProfile();
            }
        }
        else if (id == ID_CMB_BASE && code == CBN_SELCHANGE)
        {
            SyncOptionsFromEdits();
            g_prof_dirty = 1;
            ScanPackFolder();
            InvalidateMapsCache();
            RefreshControlsFromProfile();
            ShowBaseKpxStatus();
            SaveLauncherStateProfile();
        }
        else if (id == ID_EDIT_GAMEDIR && code == EN_KILLFOCUS)
        {
            char cur_root[KPX_PATH_MAX];
            GetDlgItemTextA(g_hwnd, ID_EDIT_GAMEDIR, cur_root, sizeof(cur_root));
            if (cur_root[0] && lstrcmpiA(cur_root, g_game_root) != 0)
            {
                lstrcpynA(g_game_root, cur_root, sizeof(g_game_root));
                SaveLauncherGameRoot();
                LoadStartupProfile();
                PopulateGameplayBases();
                ScanPackFolder();
                InvalidateMapsCache();
                RefreshControlsFromProfile();
            }
        }
        else if ((id == ID_EDIT_MAP || id == ID_EDIT_MAXCLIENTS || id == ID_EDIT_PORT || id == ID_EDIT_EXTRA) &&
                 code == EN_CHANGE)
        {
            SyncOptionsFromEdits();
            g_prof_dirty = 1;
        }
        break;
    }

    case WM_ACTIVATE:
        if (LOWORD(wparam) != WA_INACTIVE)
        {
            if (g_ignore_initial_activate)
                g_ignore_initial_activate = 0;
            else
            {
                ReloadActiveProfileIfChanged();
                MaybeEventUpdateCheck(0);
            }
        }
        break;

    case WM_APP_MAPS_READY:
    {
        maps_scan_res_t *res = (maps_scan_res_t *)lparam;
        if (!res)
            return 0;
        if (InterlockedCompareExchange(&g_maps_closing, 0, 0) != 0 ||
            res->gen != InterlockedCompareExchange(&g_maps_scan_gen, 0, 0))
        {
            KP_LMaps_Free(&res->list);
            free(res);
            return 0;
        }
        {
            int prev_col = g_maps_inited ? g_maps.sort_col : KP_LMAP_SORT_NAME;
            int prev_desc = g_maps_inited ? g_maps.sort_desc : 0;
            if (g_maps_inited)
                KP_LMaps_Free(&g_maps);
            g_maps = res->list;
            g_maps.sort_col = prev_col;
            g_maps.sort_desc = prev_desc;
            g_maps_inited = 1;
        }
        free(res);
        g_maps_scanning = 0;
        g_maps_scanned = 1;
        RefreshMapsListView();
        return 0;
    }

    case WM_KPX_GAME_EXITED:
        if (g_game_running > 0)
            g_game_running--;
        if (g_game_running == 0)
        {
            ReloadActiveProfileIfChanged();
            if (g_upd_deferred_busy && g_upd_available && !g_upd_busy &&
                KPX_ShouldAutoUpdate(g_beta_branch ? KPX_CHANNEL_BETA : KPX_CHANNEL_STABLE,
                                     g_auto_update, &g_upd_manifest))
            {
                g_upd_deferred_busy = 0;
                g_auto_attempted_ver[0] = 0;
                StartUpdateInstall(1);
            }
            else
            {
                MaybeEventUpdateCheck(0);
            }
        }
        return 0;

    case WM_KPX_UPDATE_CHECK_DONE:
    {
        upd_check_res_t *res = (upd_check_res_t *)lparam;
        HWND btn = GetDlgItem(g_hwnd, ID_BTN_UPDATE);
        int cur_channel = g_beta_branch ? KPX_CHANNEL_BETA : KPX_CHANNEL_STABLE;
        g_upd_busy = 0;
        EnableWindow(btn, TRUE);
        if (res && res->channel != cur_channel)
        {
            /* User switched Stable/Beta branch while check was in-flight; re-check active branch. */
            free(res);
            StartUpdateCheck(1);
            return 0;
        }
        if (res && res->ok && res->not_modified)
        {
            char btxt[64];
            FormatUpdateButtonText(btxt, sizeof(btxt));
            SetUpdateButtonLabel(btxt, g_upd_available);
            if (g_upd_available &&
                KPX_ShouldAutoUpdate(cur_channel, g_auto_update, &g_upd_manifest) &&
                strcmp(g_auto_attempted_ver, g_upd_manifest.version) != 0)
                StartUpdateInstall(1);
        }
        else if (res && res->ok)
        {
            if (res->etag[0])
                lstrcpynA(g_upd_etag, res->etag, sizeof(g_upd_etag));
            g_upd_manifest = res->manifest;
            g_upd_available = res->has_update;
            if (cur_channel == KPX_CHANNEL_STABLE && !KPX_IsBetaManifest(&res->manifest) &&
                KPX_ParseSemVer(res->manifest.version, NULL, NULL, NULL))
            {
                lstrcpynA(g_latest_ver, res->manifest.version, sizeof(g_latest_ver));
                SaveLauncherGameRoot();
            }
            if (res->has_update)
            {
                char btxt[64], dtxt[640];
                int allow_auto = KPX_ShouldAutoUpdate(cur_channel, g_auto_update, &res->manifest);
                FormatUpdateButtonText(btxt, sizeof(btxt));
                SetUpdateButtonLabel(btxt, 1);
                if (cur_channel == KPX_CHANNEL_BETA || KPX_IsBetaManifest(&res->manifest))
                {
                    _snprintf(dtxt, sizeof(dtxt),
                              "Beta available: KPX v%s%s%s (Auto-update is disabled for beta builds; click '%s' above to install.)",
                              res->manifest.version,
                              res->manifest.notes[0] ? " - " : "",
                              res->manifest.notes,
                              btxt);
                }
                else
                {
                    _snprintf(dtxt, sizeof(dtxt),
                              "Update available: KPX v%s%s%s (%s)",
                              res->manifest.version,
                              res->manifest.notes[0] ? " - " : "",
                              res->manifest.notes,
                              allow_auto ? "Auto-updating..." : "Click the update button above to install.");
                }
                dtxt[sizeof(dtxt) - 1] = 0;
                SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, dtxt);
                if (allow_auto && strcmp(g_auto_attempted_ver, res->manifest.version) != 0)
                    StartUpdateInstall(1);
            }
            else
            {
                char btxt[64];
                g_upd_deferred_busy = 0;
                FormatUpdateButtonText(btxt, sizeof(btxt));
                SetUpdateButtonLabel(btxt, 0);
                if (g_upd_manual_check)
                    SetDlgItemTextA(g_hwnd, ID_EDIT_DESC,
                                    g_beta_branch
                                        ? "You are running the latest KPX Beta build."
                                        : "You are running the latest KPX release (v" KPX_VERSION_STR ").");
            }
        }
        else
        {
            if (g_upd_manual_check || !g_upd_available)
            {
                g_upd_available = 0;
                SetUpdateButtonLabel(g_beta_branch ? "Check Beta" : "Check Updates", 0);
            }
            else
            {
                char btxt[64];
                FormatUpdateButtonText(btxt, sizeof(btxt));
                SetUpdateButtonLabel(btxt, 1);
            }
            if (g_upd_manual_check)
            {
                char msg[320];
                _snprintf(msg, sizeof(msg), "Could not check for %s updates: %s",
                          g_beta_branch ? "Beta" : "Stable",
                          (res && res->err[0]) ? res->err : "Unknown error");
                msg[sizeof(msg) - 1] = 0;
                SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, msg);
            }
        }
        g_upd_manual_check = 0;
        free(res);
        return 0;
    }

    case WM_KPX_UPDATE_PROGRESS:
    {
        char *txt = (char *)lparam;
        if (txt)
        {
            SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, txt);
            free(txt);
        }
        return 0;
    }

    case WM_KPX_UPDATE_DONE:
    {
        upd_apply_res_t *res = (upd_apply_res_t *)lparam;
        int was_auto = g_upd_auto_mode;
        g_upd_busy = 0;
        g_upd_auto_mode = 0;
        EnableWindow(GetDlgItem(g_hwnd, ID_BTN_LAUNCH), TRUE);
        EnableWindow(GetDlgItem(g_hwnd, ID_BTN_UPDATE), TRUE);
        EnableWindow(GetDlgItem(g_hwnd, ID_BTN_UPDATE_MENU), TRUE);
        if (res && res->ok)
        {
            char msg[256], self_exe[KPX_PATH_MAX];
            STARTUPINFOA si;
            PROCESS_INFORMATION pi;

            if (res->is_beta && res->sha256[0])
                lstrcpynA(g_installed_beta_sha, res->sha256, sizeof(g_installed_beta_sha));
            else
                g_installed_beta_sha[0] = 0;
            SaveLauncherGameRoot();

            if (!was_auto)
            {
                _snprintf(msg, sizeof(msg), "KPX has been updated to %sv%s!\nThe launcher will now restart.",
                          res->is_beta ? "Beta " : "", res->version);
                msg[sizeof(msg) - 1] = 0;
                MessageBoxA(g_hwnd, msg, "Kingpin KPX Update", MB_OK | MB_ICONINFORMATION);
            }

            if (g_prof_dirty)
            {
                SyncOptionsFromEdits();
                SaveLauncherStateProfile();
            }

            GetModuleFileNameA(NULL, self_exe, sizeof(self_exe));
            self_exe[sizeof(self_exe) - 1] = 0;
            memset(&si, 0, sizeof(si));
            si.cb = sizeof(si);
            memset(&pi, 0, sizeof(pi));
            if (CreateProcessA(self_exe, NULL, NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi))
            {
                CloseHandle(pi.hThread);
                CloseHandle(pi.hProcess);
            }
            free(res);
            PostQuitMessage(0);
            return 0;
        }
        else
        {
            char msg[320];
            _snprintf(msg, sizeof(msg), "Update failed: %s", (res && res->err[0]) ? res->err : "Unknown error");
            msg[sizeof(msg) - 1] = 0;
            SetDlgItemTextA(g_hwnd, ID_EDIT_DESC, msg);
            if (!was_auto)
                MessageBoxA(g_hwnd, msg, "Kingpin KPX Update", MB_OK | MB_ICONERROR);
            SetUpdateButtonLabel(g_upd_available ? "Retry Update" : (g_beta_branch ? "Check Beta" : "Check Updates"), g_upd_available);
            free(res);
        }
        return 0;
    }

    case WM_DRAWITEM:
    {
        LPDRAWITEMSTRUCT dis = (LPDRAWITEMSTRUCT)lparam;
        if (dis->CtlID == ID_BTN_LAUNCH)
        {
            char caption[64];
            HDC hdc = dis->hDC;
            RECT rc = dis->rcItem, hi, lo, r_focus;
            int pressed = (dis->itemState & ODS_SELECTED) != 0;
            int focused = (dis->itemState & ODS_FOCUS) != 0;
            int bw = S(1) > 0 ? S(1) : 1;
            int hi_h = S(2) > 0 ? S(2) : 2;
            HBRUSH b_edge = CreateSolidBrush(RGB(122, 81, 16));
            HBRUSH b_fill = CreateSolidBrush(pressed ? RGB(181, 124, 34) : RGB(221, 161, 62));
            HBRUSH b_hi = CreateSolidBrush(pressed ? RGB(160, 108, 28) : RGB(239, 223, 154));
            HBRUSH b_lo = CreateSolidBrush(RGB(150, 102, 24));
            HFONT oldf;

            FillRect(hdc, &rc, b_edge);
            InflateRect(&rc, -bw, -bw);
            FillRect(hdc, &rc, b_fill);

            hi = rc; hi.bottom = hi.top + hi_h;
            FillRect(hdc, &hi, b_hi);
            lo = rc; lo.top = lo.bottom - bw;
            FillRect(hdc, &lo, b_lo);

            DeleteObject(b_edge);
            DeleteObject(b_fill);
            DeleteObject(b_hi);
            DeleteObject(b_lo);

            caption[0] = 0;
            GetWindowTextA(dis->hwndItem, caption, sizeof(caption));
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(24, 20, 14));
            oldf = (HFONT)SelectObject(hdc, g_font_btn);
            if (pressed)
                OffsetRect(&rc, bw, bw);
            DrawTextA(hdc, caption, -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, oldf);

            if (focused && !(dis->itemState & ODS_NOFOCUSRECT))
            {
                r_focus = dis->rcItem;
                InflateRect(&r_focus, -S(4), -S(4));
                DrawFocusRect(hdc, &r_focus);
            }
            return TRUE;
        }
        if (dis->CtlID == ID_BTN_INFO)
        {
            HDC hdc = dis->hDC;
            RECT rc = dis->rcItem;
            int pressed = (dis->itemState & ODS_SELECTED) != 0;
            int focused = (dis->itemState & ODS_FOCUS) != 0;
            int inset = S(2) > 0 ? S(2) : 2;
            int pen_w = focused ? (S(2) > 0 ? S(2) : 2) : (S(1) > 0 ? S(1) : 1);
            HBRUSH b_bg = CreateSolidBrush(RGB(20, 18, 16));
            HBRUSH b_circ = CreateSolidBrush(pressed ? RGB(64, 54, 38) : RGB(40, 35, 28));
            HPEN p_ring = CreatePen(PS_SOLID, pen_w, pressed ? RGB(248, 214, 126) : RGB(221, 161, 62));
            HBRUSH oldb;
            HPEN oldp;
            HFONT oldf;

            FillRect(hdc, &rc, b_bg);
            DeleteObject(b_bg);

            oldb = (HBRUSH)SelectObject(hdc, b_circ);
            oldp = (HPEN)SelectObject(hdc, p_ring);
            Ellipse(hdc, rc.left + inset, rc.top + inset, rc.right - inset, rc.bottom - inset);
            SelectObject(hdc, oldb);
            SelectObject(hdc, oldp);
            DeleteObject(b_circ);
            DeleteObject(p_ring);

            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, pressed ? RGB(255, 244, 198) : RGB(239, 223, 154));
            oldf = (HFONT)SelectObject(hdc, g_font_info ? g_font_info : g_font_bold);
            if (pressed)
                OffsetRect(&rc, 0, S(1) > 0 ? S(1) : 1);
            rc.left -= (S(1) > 0 ? S(1) : 1); /* optically center italic serif 'i' inside circle */
            DrawTextA(hdc, "i", 1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, oldf);
            return TRUE;
        }
        if (dis->CtlID == ID_CMB_PRESET && dis->itemID != (UINT)-1)
        {
            char text[256], title[128], desc[160];
            const char *p;
            HDC hdc = dis->hDC;
            RECT rc = dis->rcItem, r_title, r_desc;
            int sel = (dis->itemState & ODS_SELECTED) != 0;
            HBRUSH br = GetSysColorBrush(sel ? COLOR_HIGHLIGHT : COLOR_WINDOW);
            HFONT oldf;
            SIZE sz;
            int desc_x;

            text[0] = 0;
            SendMessageA(dis->hwndItem, CB_GETLBTEXT, (WPARAM)dis->itemID, (LPARAM)text);
            text[sizeof(text) - 1] = 0;

            desc[0] = 0;
            p = strstr(text, " (");
            if (p)
            {
                size_t tlen = (size_t)(p - text);
                if (tlen >= sizeof(title)) tlen = sizeof(title) - 1;
                memcpy(title, text, tlen);
                title[tlen] = 0;
                lstrcpynA(desc, p + 2, sizeof(desc));
                tlen = strlen(desc);
                if (tlen > 0 && desc[tlen - 1] == ')')
                    desc[tlen - 1] = 0;
            }
            else
            {
                lstrcpynA(title, text, sizeof(title));
            }

            FillRect(hdc, &rc, br);
            SetBkMode(hdc, TRANSPARENT);

            oldf = (HFONT)SelectObject(hdc, g_font);
            GetTextExtentPoint32A(hdc, "Vanilla 1.21", 12, &sz);
            {
                int pad = (dis->itemState & ODS_COMBOBOXEDIT) ? S(1) : S(5);
                desc_x = rc.left + pad + sz.cx + S(18);

                r_title = rc;
                r_title.left += pad;
                r_title.right = desc[0] ? (desc_x - S(6)) : (rc.right - S(4));
            }
            SetTextColor(hdc, GetSysColor(sel ? COLOR_HIGHLIGHTTEXT : COLOR_WINDOWTEXT));
            DrawTextA(hdc, title, -1, &r_title, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            if (desc[0])
            {
                SelectObject(hdc, g_font_italic);
                SetTextColor(hdc, sel ? RGB(215, 228, 245) : RGB(115, 115, 115));
                r_desc = rc;
                r_desc.left = desc_x;
                r_desc.right -= S(4);
                DrawTextA(hdc, desc, -1, &r_desc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }

            SelectObject(hdc, oldf);
            if ((dis->itemState & ODS_FOCUS) && !(dis->itemState & ODS_NOFOCUSRECT))
                DrawFocusRect(hdc, &rc);
            return TRUE;
        }
        break;
    }

    case WM_CTLCOLORSTATIC:
    {
        int cid = GetDlgCtrlID((HWND)lparam);
        if (cid >= ID_STC_OPT_TITLE && cid <= ID_STC_OPT_HINT && g_brush_panel)
        {
            SetBkColor((HDC)wparam, RGB(224, 224, 224));
            SetTextColor((HDC)wparam, (cid == ID_STC_OPT_HINT) ? RGB(80, 80, 80) : GetSysColor(COLOR_WINDOWTEXT));
            return (LRESULT)g_brush_panel;
        }
        break;
    }

    case WM_CLOSE:
        if (g_prof_dirty)
        {
            SyncOptionsFromEdits();
            SaveLauncherStateProfile();
        }
        DestroyWindow(hwnd);
        return 0;

    case WM_DESTROY:
    {
        MSG pend;
        InterlockedExchange(&g_maps_closing, 1);
        InterlockedIncrement(&g_maps_scan_gen);
        while (PeekMessageA(&pend, hwnd, WM_APP_MAPS_READY, WM_APP_MAPS_READY, PM_REMOVE))
        {
            maps_scan_res_t *stale = (maps_scan_res_t *)pend.lParam;
            if (stale)
            {
                KP_LMaps_Free(&stale->list);
                free(stale);
            }
        }
        g_hwnd = NULL;
        KP_LMaps_Free(&g_maps);
        g_maps_inited = 0;
        g_maps_scanned = 0;
        g_maps_scanning = 0;
        if (g_font) { DeleteObject(g_font); g_font = NULL; }
        if (g_font_bold) { DeleteObject(g_font_bold); g_font_bold = NULL; }
        if (g_font_italic) { DeleteObject(g_font_italic); g_font_italic = NULL; }
        if (g_font_header) { DeleteObject(g_font_header); g_font_header = NULL; }
        if (g_font_byline) { DeleteObject(g_font_byline); g_font_byline = NULL; }
        if (g_font_sub) { DeleteObject(g_font_sub); g_font_sub = NULL; }
        if (g_font_btn) { DeleteObject(g_font_btn); g_font_btn = NULL; }
        if (g_font_arrow) { DeleteObject(g_font_arrow); g_font_arrow = NULL; }
        if (g_font_info) { DeleteObject(g_font_info); g_font_info = NULL; }
        if (g_hwnd_tip) { DestroyWindow(g_hwnd_tip); g_hwnd_tip = NULL; }
        if (g_logo_bmp) { DeleteObject(g_logo_bmp); g_logo_bmp = NULL; }
        if (g_brush_panel) { DeleteObject(g_brush_panel); g_brush_panel = NULL; }
        PostQuitMessage(0);
        return 0;
    }
    }

    return DefWindowProcA(hwnd, msg, wparam, lparam);
}

int WINAPI WinMain (HINSTANCE hinst, HINSTANCE hprev, LPSTR cmdline, int show)
{
    INITCOMMONCONTROLSEX icc;
    WNDCLASSA wc;
    MSG msg;
    char self_exe[KPX_PATH_MAX];
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_VISIBLE;
    int win_w = 1036, win_h = 610;
    HWND hwnd_main;

    (void)hprev;
    (void)cmdline;
    (void)show;

    InitProcessDpiAwareness();

    GetModuleFileNameA(NULL, self_exe, sizeof(self_exe));
    self_exe[sizeof(self_exe) - 1] = 0;
    KPX_CleanupOldLauncher(self_exe);

    DetectInitialGameRoot();

    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES | ICC_TAB_CLASSES;
    InitCommonControlsEx(&icc);
    CoInitialize(NULL);

    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = LauncherWndProc;
    wc.hInstance = hinst;
    wc.hIcon = LoadIconA(hinst, MAKEINTRESOURCEA(IDI_KPX_ICON));
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = "KPLauncherWnd";
    RegisterClassA(&wc);

    g_dpi = QueryWindowDpi(NULL);
    CalcWindowSizeForDpi(g_dpi, KPX_BASE_CLIENT_W, KPX_BASE_CLIENT_H, style, 0, &win_w, &win_h);

    hwnd_main = CreateWindowExA(0, "KPLauncherWnd", "Kingpin KPX Launcher",
                                style,
                                CW_USEDEFAULT, CW_USEDEFAULT, win_w, win_h,
                                NULL, NULL, hinst, NULL);
    if (hwnd_main)
    {
        /* If CW_USEDEFAULT placed the window on a monitor with a different DPI than system DPI, snap cleanly. */
        UINT actual_dpi = QueryWindowDpi(hwnd_main);
        int want_w = win_w, want_h = win_h;
        if (actual_dpi != g_dpi)
        {
            HFONT old_fonts[9];
            g_dpi = actual_dpi;
            CreateLauncherFonts(g_dpi, old_fonts);
            CalcWindowSizeForDpi(g_dpi, KPX_BASE_CLIENT_W, KPX_BASE_CLIENT_H, style, 0, &want_w, &want_h);
            SetWindowPos(hwnd_main, NULL, 0, 0, want_w, want_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            LayoutControlsForDpi(hwnd_main);
            DestroyOldFonts(old_fonts);
            InvalidateRect(hwnd_main, NULL, TRUE);
        }
        else
        {
            RECT cr;
            GetClientRect(hwnd_main, &cr);
            if ((cr.right - cr.left) != S(KPX_BASE_CLIENT_W) || (cr.bottom - cr.top) != S(KPX_BASE_CLIENT_H))
            {
                CalcWindowSizeForDpi(g_dpi, KPX_BASE_CLIENT_W, KPX_BASE_CLIENT_H, style, 0, &want_w, &want_h);
                SetWindowPos(hwnd_main, NULL, 0, 0, want_w, want_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
    }

    while (GetMessageA(&msg, NULL, 0, 0) > 0)
    {
        if (!IsDialogMessageA(g_hwnd, &msg))
        {
            TranslateMessage(&msg);
            DispatchMessageA(&msg);
        }
    }

    ShutdownAsyncMapsWin32(1500);
    CoUninitialize();
    return (int)msg.wParam;
}
