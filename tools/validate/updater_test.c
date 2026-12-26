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

typedef struct {
    const char *name;
    const char *data;
} test_zip_entry_t;

static unsigned int test_crc32 (const unsigned char *buf, size_t len)
{
    unsigned int crc = 0xFFFFFFFFu;
    size_t i;
    int b;
    for (i = 0; i < len; i++)
    {
        crc ^= buf[i];
        for (b = 0; b < 8; b++)
            crc = (crc & 1u) ? (0xEDB88320u ^ (crc >> 1)) : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}

static void put_le16 (FILE *f, unsigned short v)
{
    unsigned char b[2];
    b[0] = (unsigned char)(v & 0xFFu);
    b[1] = (unsigned char)((v >> 8) & 0xFFu);
    fwrite(b, 1, 2, f);
}

static void put_le32 (FILE *f, unsigned int v)
{
    unsigned char b[4];
    b[0] = (unsigned char)(v & 0xFFu);
    b[1] = (unsigned char)((v >> 8) & 0xFFu);
    b[2] = (unsigned char)((v >> 16) & 0xFFu);
    b[3] = (unsigned char)((v >> 24) & 0xFFu);
    fwrite(b, 1, 4, f);
}

static int write_stored_zip (const char *zip_path, const test_zip_entry_t *entries, int count)
{
    FILE *f = fopen(zip_path, "wb");
    unsigned int lh_offs[32];
    unsigned int crcs[32];
    unsigned int cd_off, cd_size;
    int i;

    if (!f || count <= 0 || count > 32)
    {
        if (f) fclose(f);
        return 0;
    }

    for (i = 0; i < count; i++)
    {
        size_t nlen = strlen(entries[i].name);
        size_t dlen = strlen(entries[i].data);
        crcs[i] = test_crc32((const unsigned char *)entries[i].data, dlen);
        lh_offs[i] = (unsigned int)ftell(f);

        put_le32(f, 0x04034b50u);
        put_le16(f, 20u);
        put_le16(f, 0u);
        put_le16(f, 0u); /* stored */
        put_le16(f, 0u);
        put_le16(f, 0u);
        put_le32(f, crcs[i]);
        put_le32(f, (unsigned int)dlen);
        put_le32(f, (unsigned int)dlen);
        put_le16(f, (unsigned short)nlen);
        put_le16(f, 0u);
        fwrite(entries[i].name, 1, nlen, f);
        if (dlen > 0)
            fwrite(entries[i].data, 1, dlen, f);
    }

    cd_off = (unsigned int)ftell(f);
    for (i = 0; i < count; i++)
    {
        size_t nlen = strlen(entries[i].name);
        size_t dlen = strlen(entries[i].data);

        put_le32(f, 0x02014b50u);
        put_le16(f, 20u);
        put_le16(f, 20u);
        put_le16(f, 0u);
        put_le16(f, 0u);
        put_le16(f, 0u);
        put_le16(f, 0u);
        put_le32(f, crcs[i]);
        put_le32(f, (unsigned int)dlen);
        put_le32(f, (unsigned int)dlen);
        put_le16(f, (unsigned short)nlen);
        put_le16(f, 0u);
        put_le16(f, 0u);
        put_le16(f, 0u);
        put_le16(f, 0u);
        put_le32(f, 0u);
        put_le32(f, lh_offs[i]);
        fwrite(entries[i].name, 1, nlen, f);
    }
    cd_size = (unsigned int)ftell(f) - cd_off;

    put_le32(f, 0x06054b50u);
    put_le16(f, 0u);
    put_le16(f, 0u);
    put_le16(f, (unsigned short)count);
    put_le16(f, (unsigned short)count);
    put_le32(f, cd_size);
    put_le32(f, cd_off);
    put_le16(f, 0u);

    return fclose(f) == 0;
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

    /* 5. Allowlist (mmod/, crash/, main/, packs/, kpx_*.pak) & path traversal rejection */
    {
        check(KPX_IsAllowedUpdateDir("main") == 1, "allow dir: main");
        check(KPX_IsAllowedUpdateDir("mmod") == 1, "allow dir: mmod");
        check(KPX_IsAllowedUpdateDir("crash") == 1, "allow dir: crash");
        check(KPX_IsAllowedUpdateDir("packs") == 1, "allow dir: packs");
        check(KPX_IsAllowedUpdateDir("packs/kpx_hd") == 1, "allow dir: packs/kpx_hd");
        check(KPX_IsAllowedUpdateDir("packs/a/b") == 0, "reject nested dir: packs/a/b");
        check(KPX_IsAllowedUpdateDir("../mmod") == 0, "reject traversal dir: ../mmod");
        check(KPX_IsAllowedUpdateDir("evil") == 0, "reject unknown dir: evil");

        check(KPX_IsAllowedUpdateRelPath("kingpin_kpx.exe") == 1, "allow: kingpin_kpx.exe");
        check(KPX_IsAllowedUpdateRelPath("mmod/gamex86_kpx.dll") == 1, "allow: mmod/gamex86_kpx.dll");
        check(KPX_IsAllowedUpdateRelPath("mmod\\gamex86_kpx.dll") == 1, "allow: mmod\\gamex86_kpx.dll");
        check(KPX_IsAllowedUpdateRelPath("crash/gamex86_kpx.dll") == 1, "allow: crash/gamex86_kpx.dll");
        check(KPX_IsAllowedUpdateRelPath("main/gamex86_kpx.dll") == 1, "allow: main/gamex86_kpx.dll");
        check(KPX_IsAllowedUpdateRelPath("kpx_crash_gman.pak") == 1, "allow: kpx_crash_gman.pak");
        check(KPX_IsAllowedUpdateRelPath("kpx_crash_stock_arms.pak") == 1, "allow: kpx_crash_stock_arms.pak");
        check(KPX_IsAllowedUpdateRelPath("kpx_future_assets.pak") == 1, "allow wildcard: kpx_future_assets.pak");
        check(KPX_IsAllowedUpdateRelPath("main/kpx_patch1.pak") == 1, "allow wildcard: main/kpx_patch1.pak");
        check(KPX_IsAllowedUpdateRelPath("crash/kpx_crash_gman.pak") == 1, "allow wildcard: crash/kpx_crash_gman.pak");
        check(KPX_IsAllowedUpdateRelPath("packs/kpx_hd/kpx_hd0.pak") == 1, "allow wildcard: packs/kpx_hd/kpx_hd0.pak");

        check(KPX_IsAllowedUpdateRelPath("pak0.pak") == 0, "reject retail pak0.pak");
        check(KPX_IsAllowedUpdateRelPath("main/pak0.pak") == 0, "reject retail main/pak0.pak");
        check(KPX_IsAllowedUpdateRelPath("kpx_launcher.ini") == 0, "reject user kpx_launcher.ini");
        check(KPX_IsAllowedUpdateRelPath("main/kpx_config.cfg") == 0, "reject user main/kpx_config.cfg");
        check(KPX_IsAllowedUpdateRelPath("../evil.dll") == 0, "reject traversal ../evil.dll");
        check(KPX_IsAllowedUpdateRelPath("mmod/../evil.dll") == 0, "reject traversal mmod/../evil.dll");
        check(KPX_IsAllowedUpdateRelPath("crash/../../kingpin.exe") == 0, "reject traversal crash/../../kingpin.exe");
        check(KPX_IsAllowedUpdateRelPath("C:\\Windows\\evil.dll") == 0, "reject drive-letter path");
        check(KPX_IsAllowedUpdateRelPath("/etc/passwd") == 0, "reject leading slash path");
        check(KPX_IsAllowedUpdateRelPath("kpx_.pak") == 0, "reject empty wildcard stem kpx_.pak");
        check(KPX_IsAllowedUpdateRelPath("kpx_a..b.pak") == 0, "reject double-dot in pak name");
        check(KPX_IsAllowedUpdateRelPath("evil/kpx_test.pak") == 0, "reject kpx_*.pak in disallowed subdir");
    }

    /* 6. HTTPS URL enforcement, shell metacharacters, path traversal, and JSON spoof resistance */
    {
        char uerr[256];
        kpx_manifest_t parsed;

        check(KPX_IsValidUpdateUrl("https://theboilerroom.party/downloads/kpx/KPX-v0.4.30.zip", uerr, sizeof(uerr)) == 1,
              "valid https URL accepted");
        check(KPX_IsValidUpdateUrl("http://127.0.0.1:8080/KPX.zip", uerr, sizeof(uerr)) == 1,
              "loopback test URL accepted");
        check(KPX_IsValidUpdateUrl("http://evil.example.com/KPX.zip", uerr, sizeof(uerr)) == 0,
              "non-loopback http:// URL rejected");
        check(KPX_IsValidUpdateUrl("http://127.0.0.1.evil.com/KPX.zip", uerr, sizeof(uerr)) == 0,
              "spoofed loopback host http://127.0.0.1.evil.com rejected");
        check(KPX_IsValidUpdateUrl("http://127.0.0.1@evil.com/KPX.zip", uerr, sizeof(uerr)) == 0,
              "userinfo http://127.0.0.1@evil.com rejected");
        check(KPX_IsValidUpdateUrl("file:///C:/Windows/win.ini", uerr, sizeof(uerr)) == 0,
              "file:// URL rejected");
        check(KPX_IsValidUpdateUrl("ftp://example.com/KPX.zip", uerr, sizeof(uerr)) == 0,
              "ftp:// URL rejected");
        check(KPX_IsValidUpdateUrl("https://example.com/KPX.zip;calc.exe", uerr, sizeof(uerr)) == 0,
              "shell metachar ';' rejected in URL");
        check(KPX_IsValidUpdateUrl("https://example.com/KPX.zip|whoami", uerr, sizeof(uerr)) == 0,
              "shell metachar '|' rejected in URL");
        check(KPX_IsValidUpdateUrl("https://example.com/downloads/../secret.zip", uerr, sizeof(uerr)) == 0,
              "path traversal '..' rejected in URL");
        check(KPX_IsValidUpdateUrl("https://example.com/%2e%2e/secret.zip", uerr, sizeof(uerr)) == 0,
              "encoded path traversal '%2e%2e' rejected in URL");

        /* Spoofed key inside notes string must not hijack top-level package_url */
        check(KPX_ParseManifestJSON(
                  "{\"version\":\"0.4.99\","
                  "\"notes\":\"ignore \\\"package_url\\\": \\\"http://evil.example.com/pwn.zip\\\"\","
                  "\"package_url\":\"https://theboilerroom.party/downloads/kpx/KPX-v0.4.99.zip\","
                  "\"package_sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}",
                  &parsed, uerr, sizeof(uerr)) == 1 &&
              strcmp(parsed.package_url, "https://theboilerroom.party/downloads/kpx/KPX-v0.4.99.zip") == 0,
              "JSON parser ignores spoofed package_url inside notes text");

        check(KPX_ParseManifestJSON(
                  "{\"version\":\"0.4.99\","
                  "\"package_url\":\"http://evil.example.com/KPX-v0.4.99.zip\","
                  "\"package_sha256\":\"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef\"}",
                  &parsed, uerr, sizeof(uerr)) == 0,
              "manifest with insecure http:// remote URL rejected");
    }

    /* 7. End-to-end local ZIP staging for mmod/, crash/, kpx_*.pak + traversal/disallowed ZIP rejection */
    {
        char extra_zip[MAX_PATH], bad_zip[MAX_PATH], bad_zip2[MAX_PATH];
        char mmod_dll[MAX_PATH], crash_dll[MAX_PATH], gman_pak[MAX_PATH], wild_pak[MAX_PATH], hd_pak[MAX_PATH];
        char mmod_dir[MAX_PATH], crash_dir[MAX_PATH], packs_dir[MAX_PATH], hd_dir[MAX_PATH];
        char zsha[65], zerr[256];
        static const test_zip_entry_t good_entries[] = {
            { "kingpin_kpx.exe", "NEW_GAME_EXT" },
            { "ref_kpx.dll", "NEW_REF_EXT" },
            { "mmod/gamex86_kpx.dll", "NEW_MMOD_DLL" },
            { "crash/gamex86_kpx.dll", "NEW_CRASH_DLL" },
            { "kpx_crash_gman.pak", "PACK_GMAN" },
            { "kpx_custom_wild.pak", "PACK_WILD" },
            { "packs/kpx_hd/kpx_hd0.pak", "PACK_HD0" }
        };
        static const test_zip_entry_t trav_entries[] = {
            { "kingpin_kpx.exe", "TRAV_GAME" },
            { "ref_kpx.dll", "TRAV_REF" },
            { "../escaped.dll", "EVIL" }
        };
        static const test_zip_entry_t dis_entries[] = {
            { "kingpin_kpx.exe", "DIS_GAME" },
            { "ref_kpx.dll", "DIS_REF" },
            { "main/pak0.pak", "CORRUPT_RETAIL_PAK" }
        };

        _snprintf(extra_zip, sizeof(extra_zip), "%s\\extra_ok.zip", sandbox);
        extra_zip[sizeof(extra_zip) - 1] = 0;
        _snprintf(bad_zip, sizeof(bad_zip), "%s\\bad_trav.zip", sandbox);
        bad_zip[sizeof(bad_zip) - 1] = 0;
        _snprintf(bad_zip2, sizeof(bad_zip2), "%s\\bad_dis.zip", sandbox);
        bad_zip2[sizeof(bad_zip2) - 1] = 0;

        check(write_stored_zip(extra_zip, good_entries, (int)(sizeof(good_entries) / sizeof(good_entries[0]))) == 1,
              "write valid extended allowlist ZIP");
        check(KPX_Sha256FileHex(extra_zip, zsha, zerr, sizeof(zerr)) == 1, "hash extended allowlist ZIP");
        if (!KPX_ApplyUpdateZipFile(extra_zip, zsha, install_dir, launcher_exe, NULL, NULL, zerr, sizeof(zerr)))
        {
            fprintf(stderr, "ApplyUpdateZipFile extended error: %s\n", zerr);
            check(0, "extended allowlist ZIP applied cleanly");
        }
        else
        {
            check(1, "extended allowlist ZIP applied cleanly");
        }

        _snprintf(mmod_dll, sizeof(mmod_dll), "%s\\mmod\\gamex86_kpx.dll", install_dir);
        _snprintf(crash_dll, sizeof(crash_dll), "%s\\crash\\gamex86_kpx.dll", install_dir);
        _snprintf(gman_pak, sizeof(gman_pak), "%s\\kpx_crash_gman.pak", install_dir);
        _snprintf(wild_pak, sizeof(wild_pak), "%s\\kpx_custom_wild.pak", install_dir);
        _snprintf(hd_pak, sizeof(hd_pak), "%s\\packs\\kpx_hd\\kpx_hd0.pak", install_dir);
        mmod_dll[sizeof(mmod_dll) - 1] = 0;
        crash_dll[sizeof(crash_dll) - 1] = 0;
        gman_pak[sizeof(gman_pak) - 1] = 0;
        wild_pak[sizeof(wild_pak) - 1] = 0;
        hd_pak[sizeof(hd_pak) - 1] = 0;

        read_file_str(mmod_dll, buf, sizeof(buf));
        check(strcmp(buf, "NEW_MMOD_DLL") == 0, "mmod/gamex86_kpx.dll installed");
        read_file_str(crash_dll, buf, sizeof(buf));
        check(strcmp(buf, "NEW_CRASH_DLL") == 0, "crash/gamex86_kpx.dll installed");
        read_file_str(gman_pak, buf, sizeof(buf));
        check(strcmp(buf, "PACK_GMAN") == 0, "kpx_crash_gman.pak installed");
        read_file_str(wild_pak, buf, sizeof(buf));
        check(strcmp(buf, "PACK_WILD") == 0, "kpx_*.pak wildcard installed");
        read_file_str(hd_pak, buf, sizeof(buf));
        check(strcmp(buf, "PACK_HD0") == 0, "packs/kpx_hd/kpx_hd0.pak installed");

        /* Malicious ZIP with ../ traversal rejected without modifying install_dir */
        check(write_stored_zip(bad_zip, trav_entries, (int)(sizeof(trav_entries) / sizeof(trav_entries[0]))) == 1,
              "write traversal ZIP");
        check(KPX_Sha256FileHex(bad_zip, zsha, zerr, sizeof(zerr)) == 1, "hash traversal ZIP");
        check(KPX_ApplyUpdateZipFile(bad_zip, zsha, install_dir, launcher_exe, NULL, NULL, zerr, sizeof(zerr)) == 0,
              "traversal ZIP rejected");
        read_file_str(game_exe, buf, sizeof(buf));
        check(strcmp(buf, "NEW_GAME_EXT") == 0, "rejected traversal ZIP leaves game_exe untouched");

        /* Disallowed retail file main/pak0.pak rejected without modifying install_dir */
        check(write_stored_zip(bad_zip2, dis_entries, (int)(sizeof(dis_entries) / sizeof(dis_entries[0]))) == 1,
              "write disallowed-file ZIP");
        check(KPX_Sha256FileHex(bad_zip2, zsha, zerr, sizeof(zerr)) == 1, "hash disallowed-file ZIP");
        check(KPX_ApplyUpdateZipFile(bad_zip2, zsha, install_dir, launcher_exe, NULL, NULL, zerr, sizeof(zerr)) == 0,
              "disallowed main/pak0.pak ZIP rejected");
        read_file_str(game_exe, buf, sizeof(buf));
        check(strcmp(buf, "NEW_GAME_EXT") == 0, "rejected disallowed-file ZIP leaves game_exe untouched");

        DeleteFileA(extra_zip);
        DeleteFileA(bad_zip);
        DeleteFileA(bad_zip2);
        DeleteFileA(mmod_dll);
        DeleteFileA(crash_dll);
        DeleteFileA(gman_pak);
        DeleteFileA(wild_pak);
        DeleteFileA(hd_pak);
        _snprintf(mmod_dir, sizeof(mmod_dir), "%s\\mmod", install_dir);
        _snprintf(crash_dir, sizeof(crash_dir), "%s\\crash", install_dir);
        _snprintf(hd_dir, sizeof(hd_dir), "%s\\packs\\kpx_hd", install_dir);
        _snprintf(packs_dir, sizeof(packs_dir), "%s\\packs", install_dir);
        mmod_dir[sizeof(mmod_dir) - 1] = 0;
        crash_dir[sizeof(crash_dir) - 1] = 0;
        hd_dir[sizeof(hd_dir) - 1] = 0;
        packs_dir[sizeof(packs_dir) - 1] = 0;
        RemoveDirectoryA(mmod_dir);
        RemoveDirectoryA(crash_dir);
        RemoveDirectoryA(hd_dir);
        RemoveDirectoryA(packs_dir);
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
