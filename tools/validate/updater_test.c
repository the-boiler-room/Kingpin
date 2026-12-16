#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kpx_updater.h"
#include "../engine/qcommon/kpx_version.h"

static int g_fails = 0;

static void check (int cond, const char *msg)
{
    if (!cond)
    {
        fprintf(stderr, "FAIL: %s\n", msg);
        g_fails++;
    }
}

static void write_file_str (const char *path, const char *text)
{
    FILE *f = fopen(path, "wb");
    if (f)
    {
        fwrite(text, 1, strlen(text), f);
        fclose(f);
    }
}

static void read_file_str (const char *path, char *buf, size_t buf_sz)
{
    FILE *f = fopen(path, "rb");
    size_t n = 0;
    if (f)
    {
        n = fread(buf, 1, buf_sz - 1, f);
        fclose(f);
    }
    buf[n] = 0;
}

int main (int argc, char **argv)
{
    char temp_base[MAX_PATH], sandbox[MAX_PATH], install_dir[MAX_PATH];
    char launcher_exe[MAX_PATH], old_exe[MAX_PATH], game_exe[MAX_PATH], ref_dll[MAX_PATH], ini_path[MAX_PATH];
    char buf[256], err[256], hex[65], expected_ver[32], msg_buf[128];
    kpx_manifest_t m, bad_m;
    int has_upd = 0;

    if (argc < 2 || !argv[1][0])
    {
        fprintf(stderr, "Usage: updater_test.exe <http://127.0.0.1:port/manifest.json>\n");
        return 2;
    }

    _snprintf(expected_ver, sizeof(expected_ver), "%d.%d.%d", KPX_VER_MAJOR, KPX_VER_MINOR, KPX_VER_PATCH + 1);
    expected_ver[sizeof(expected_ver) - 1] = 0;

    _putenv_s("KPX_MANIFEST_URL", argv[1]);

    /* 1. Manifest check & parsing */
    check(KPX_CheckForUpdate(&m, &has_upd, err, sizeof(err)) == 1, "KPX_CheckForUpdate HTTP 200 succeeds");
    _snprintf(msg_buf, sizeof(msg_buf), "%s manifest marks update available over " KPX_VERSION_STR, expected_ver);
    check(has_upd == 1, msg_buf);
    _snprintf(msg_buf, sizeof(msg_buf), "parsed version %s", expected_ver);
    check(strcmp(m.version, expected_ver) == 0, msg_buf);

    /* 1b. Conditional ETag check (200 + ETag followed by If-None-Match -> 304 Not Modified) */
    {
        char etag[128], etag2[128];
        int not_mod = 0, has_upd_cond = 0;
        kpx_manifest_t m_cond;

        etag[0] = 0;
        etag2[0] = 0;
        check(KPX_CheckForUpdateConditional(NULL, etag, sizeof(etag), &not_mod, &m_cond, &has_upd_cond, err, sizeof(err)) == 1,
              "KPX_CheckForUpdateConditional initial 200 succeeds");
        check(not_mod == 0, "initial conditional fetch is not 304");
        check(has_upd_cond == 1, "initial conditional fetch detects update");
        check(strcmp(m_cond.version, expected_ver) == 0, "conditional fetch parses expected version");
        check(etag[0] != 0, "conditional fetch captures server ETag");
        if (etag[0])
        {
            check(KPX_CheckForUpdateConditional(etag, etag2, sizeof(etag2), &not_mod, &m_cond, &has_upd_cond, err, sizeof(err)) == 1,
                  "KPX_CheckForUpdateConditional with If-None-Match succeeds");
            check(not_mod == 1, "matching If-None-Match returns HTTP 304 not_modified");
        }
    }

    /* 1c. Beta branch detection & strict auto-updater exclusion */
    {
        kpx_manifest_t stable_m = m;
        kpx_manifest_t beta_m;
        char berr[256];
        int beta_upd = 0;

        check(KPX_IsBetaVersion("0.4.26-beta.1") == 1, "KPX_IsBetaVersion detects -beta.1");
        check(KPX_IsBetaVersion("0.4.26-rc1") == 1, "KPX_IsBetaVersion detects -rc1");
        check(KPX_IsBetaVersion("0.4.25") == 0, "KPX_IsBetaVersion treats clean semver as stable");

        check(KPX_IsBetaManifest(&stable_m) == 0, "stable manifest is not beta");
        check(KPX_ShouldAutoUpdate(KPX_CHANNEL_STABLE, 1, &stable_m) == 1,
              "newer stable manifest on Stable channel allows auto-update");
        check(KPX_ShouldAutoUpdate(KPX_CHANNEL_STABLE, 0, &stable_m) == 0,
              "auto-update disabled blocks stable auto-update");
        check(KPX_ShouldAutoUpdate(KPX_CHANNEL_BETA, 1, &stable_m) == 0,
              "Beta branch strictly excludes auto-update even for plain semver");

        check(KPX_ParseManifestJSON(
                  "{\"version\":\"0.4.26-beta.1\",\"channel\":\"beta\","
                  "\"package_url\":\"http://127.0.0.1/beta.zip\","
                  "\"package_sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\","
                  "\"package_bytes\":1234}",
                  &beta_m, berr, sizeof(berr)) == 1,
              "beta manifest JSON parses cleanly");
        check(KPX_IsBetaManifest(&beta_m) == 1, "parsed beta manifest flagged as beta");
        check(KPX_ShouldAutoUpdate(KPX_CHANNEL_STABLE, 1, &beta_m) == 0,
              "beta manifest excluded from auto-update even on Stable channel");
        check(KPX_ShouldAutoUpdate(KPX_CHANNEL_BETA, 1, &beta_m) == 0,
              "beta manifest excluded from auto-update on Beta channel");

        /* Optional live mock HTTP beta manifest check when KPX_BETA_MANIFEST_URL is set */
        if (getenv("KPX_BETA_MANIFEST_URL") && getenv("KPX_BETA_MANIFEST_URL")[0])
        {
            kpx_manifest_t live_b;
            check(KPX_CheckForUpdateChannel(KPX_CHANNEL_BETA, NULL, NULL, NULL, 0, NULL,
                                            &live_b, &beta_upd, berr, sizeof(berr)) == 1,
                  "live beta manifest check succeeds");
            check(beta_upd == 1 && KPX_IsBetaManifest(&live_b) == 1,
                  "fresh beta check flags beta update available");
            check(KPX_ShouldAutoUpdate(KPX_CHANNEL_BETA, 1, &live_b) == 0,
                  "live beta build excluded from auto-update");
            check(KPX_CheckForUpdateChannel(KPX_CHANNEL_BETA, live_b.package_sha256, NULL, NULL, 0, NULL,
                                            &live_b, &beta_upd, berr, sizeof(berr)) == 1 && beta_upd == 0,
                  "matching installed_beta_sha reports Beta up to date");
            check(KPX_CheckForUpdateChannel(KPX_CHANNEL_BETA,
                                            "ffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffffff",
                                            NULL, NULL, 0, NULL, &live_b, &beta_upd, berr, sizeof(berr)) == 1 && beta_upd == 1,
                  "different installed_beta_sha detects new Beta build");
        }
    }

    /* 2. Prepare dummy install directory */
    GetTempPathA(sizeof(temp_base), temp_base);
    _snprintf(sandbox, sizeof(sandbox), "%skpx_updtest_%lu", temp_base, (unsigned long)GetCurrentProcessId());
    sandbox[sizeof(sandbox) - 1] = 0;
    CreateDirectoryA(sandbox, NULL);
    _snprintf(install_dir, sizeof(install_dir), "%s\\install", sandbox);
    CreateDirectoryA(install_dir, NULL);

    _snprintf(game_exe, sizeof(game_exe), "%s\\kingpin_kpx.exe", install_dir);
    _snprintf(ref_dll, sizeof(ref_dll), "%s\\ref_kpx.dll", install_dir);
    _snprintf(launcher_exe, sizeof(launcher_exe), "%s\\kpx_launcher.exe", install_dir);
    _snprintf(old_exe, sizeof(old_exe), "%s\\kpx_launcher.exe.old", install_dir);
    _snprintf(ini_path, sizeof(ini_path), "%s\\kpx_launcher.ini", install_dir);

    write_file_str(game_exe, "OLD_GAME");
    write_file_str(ref_dll, "OLD_REF");
    write_file_str(launcher_exe, "OLD_LAUNCHER");
    write_file_str(ini_path, "C:\\Games\\kingpin2\n");

    /* 2b. Antivirus/Explorer shared reader must NOT trip lock detection; exclusive reader MUST */
    {
        HANDLE hScan = CreateFileA(game_exe, GENERIC_READ,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                   NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        check(hScan != INVALID_HANDLE_VALUE, "open shared reader handle on game_exe");
        if (hScan != INVALID_HANDLE_VALUE)
        {
            check(KPX_IsFileLockedByRunningProcess(game_exe) == 0,
                  "shared reader handle does not falsely flag game_exe as open");
            CloseHandle(hScan);
        }
    }
    {
        HANDLE hBlock = CreateFileA(game_exe, GENERIC_READ, FILE_SHARE_READ,
                                    NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        check(hBlock != INVALID_HANDLE_VALUE, "open write-blocking handle on game_exe");
        if (hBlock != INVALID_HANDLE_VALUE)
        {
            check(KPX_IsFileLockedByRunningProcess(game_exe) == 1,
                  "write-blocking handle detects locked game_exe");
            CloseHandle(hBlock);
        }
    }

    check(KPX_Sha256FileHex(game_exe, hex, err, sizeof(err)) == 1 && strlen(hex) == 64, "SHA-256 hex digest computed");

    /* 3. Bad SHA-256 must reject without modifying install files */
    bad_m = m;
    bad_m.package_sha256[0] = (bad_m.package_sha256[0] == 'a') ? 'b' : 'a';
    check(KPX_ApplyUpdateZip(&bad_m, install_dir, launcher_exe, NULL, NULL, err, sizeof(err)) == 0,
          "tampered SHA-256 rejected");
    read_file_str(game_exe, buf, sizeof(buf));
    check(strcmp(buf, "OLD_GAME") == 0, "failed SHA-256 check leaves existing game binary untouched");

    /* 4. Valid update zip succeeds, stages files, renames launcher to .old, preserves ini */
    if (!KPX_ApplyUpdateZip(&m, install_dir, launcher_exe, NULL, NULL, err, sizeof(err)))
    {
        fprintf(stderr, "ApplyUpdateZip error: %s\n", err);
        check(0, "valid update zip applied");
    }
    else
    {
        check(1, "valid update zip applied");
    }

    read_file_str(game_exe, buf, sizeof(buf));
    check(strcmp(buf, "NEW_GAME_032") == 0, "kingpin_kpx.exe updated");
    read_file_str(ref_dll, buf, sizeof(buf));
    check(strcmp(buf, "NEW_REF_032") == 0, "ref_kpx.dll updated");
    read_file_str(launcher_exe, buf, sizeof(buf));
    check(strcmp(buf, "NEW_LAUNCHER_032") == 0, "kpx_launcher.exe updated");
    read_file_str(old_exe, buf, sizeof(buf));
    check(strcmp(buf, "OLD_LAUNCHER") == 0, "previous launcher preserved as .old");
    read_file_str(ini_path, buf, sizeof(buf));
    check(strcmp(buf, "C:\\Games\\kingpin2\n") == 0, "kpx_launcher.ini preserved across update");

    KPX_CleanupOldLauncher(launcher_exe);
    check(GetFileAttributesA(old_exe) == INVALID_FILE_ATTRIBUTES, "KPX_CleanupOldLauncher deletes .old");

    /* 4b. Already-up-to-date launcher on disk skips rename even when .old is locked */
    {
        HANDLE hOldLock;
        char old_pid_exe[MAX_PATH];

        write_file_str(old_exe, "LOCKED_PREV_LAUNCHER");
        hOldLock = CreateFileA(old_exe, GENERIC_READ, FILE_SHARE_READ,
                               NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        check(hOldLock != INVALID_HANDLE_VALUE, "lock .old file to simulate running previous launcher");
        if (hOldLock != INVALID_HANDLE_VALUE)
        {
            check(KPX_ApplyUpdateZip(&m, install_dir, launcher_exe, NULL, NULL, err, sizeof(err)) == 1,
                  "already-current launcher on disk succeeds even when .old is locked");

            /* 4c. Outdated launcher on disk with locked .old falls back to .old.<pid> */
            write_file_str(launcher_exe, "OLDER_LAUNCHER_2");
            if (!KPX_ApplyUpdateZip(&m, install_dir, launcher_exe, NULL, NULL, err, sizeof(err)))
            {
                fprintf(stderr, "ApplyUpdateZip fallback error: %s\n", err);
                check(0, "locked .old falls back to .old.<pid>");
            }
            else
            {
                check(1, "locked .old falls back to .old.<pid>");
            }
            read_file_str(launcher_exe, buf, sizeof(buf));
            check(strcmp(buf, "NEW_LAUNCHER_032") == 0, "launcher updated after .old.<pid> fallback");

            _snprintf(old_pid_exe, sizeof(old_pid_exe), "%s.old.%lu",
                      launcher_exe, (unsigned long)GetCurrentProcessId());
            old_pid_exe[sizeof(old_pid_exe) - 1] = 0;
            read_file_str(old_pid_exe, buf, sizeof(buf));
            check(strcmp(buf, "OLDER_LAUNCHER_2") == 0, "previous launcher moved to .old.<pid>");

            CloseHandle(hOldLock);
            KPX_CleanupOldLauncher(launcher_exe);
            check(GetFileAttributesA(old_exe) == INVALID_FILE_ATTRIBUTES,
                  "KPX_CleanupOldLauncher cleans up .old after unlock");
            check(GetFileAttributesA(old_pid_exe) == INVALID_FILE_ATTRIBUTES,
                  "KPX_CleanupOldLauncher cleans up .old.<pid> fallback");
        }
    }

    DeleteFileA(game_exe);
    DeleteFileA(ref_dll);
    DeleteFileA(launcher_exe);
    DeleteFileA(ini_path);
    RemoveDirectoryA(install_dir);
    RemoveDirectoryA(sandbox);

    if (g_fails == 0)
    {
        printf("updater_test: ALL PASSED\n");
        return 0;
    }
    fprintf(stderr, "updater_test: %d FAILURE(S)\n", g_fails);
    return 1;
}
