/*
 * kpx_updater.h: Manifest check, SHA-256 verification, and atomic in-place updater
 * shared by kpx_launcher.exe and updater_test.exe.
 */
#ifndef KPX_UPDATER_H
#define KPX_UPDATER_H

#define KPX_CHANNEL_STABLE 0
#define KPX_CHANNEL_BETA   1

typedef struct {
    char            version[32];
    char            channel[16];
    int             is_beta;
    char            released[32];
    char            notes[512];
    char            package_url[512];
    char            package_sha256[65];
    unsigned long   package_bytes;
} kpx_manifest_t;

typedef void (*kpx_progress_fn)(unsigned long bytes_done, unsigned long bytes_total, const char *stage, void *ctx);

const char *KPX_GetManifestUrl (void);
const char *KPX_GetManifestUrlForChannel (int channel);
int KPX_IsBetaVersion (const char *version);
int KPX_IsBetaManifest (const kpx_manifest_t *m);
int KPX_ShouldAutoUpdate (int channel, int auto_update_enabled, const kpx_manifest_t *m);
int KPX_IsValidUpdateUrl (const char *url, char *err, int err_size);
int KPX_IsAllowedUpdateDir (const char *rel);
int KPX_IsAllowedUpdateRelPath (const char *rel);
int KPX_ParseManifestJSON (const char *json, kpx_manifest_t *out, char *err, int err_size);
int KPX_HttpGetToBuffer (const char *url, char *out_buf, int buf_size, int *out_len, char *err, int err_size);
int KPX_HttpDownloadToFile (const char *url, const char *dest_path, kpx_progress_fn cb, void *ctx, char *err, int err_size);
int KPX_Sha256FileHex (const char *path, char out_hex[65], char *err, int err_size);
int KPX_IsFileLockedByRunningProcess (const char *path);

/* Fetch manifest, parse, and compare against current KPX_VERSION_STR. Returns 1 on HTTP/parse success. */
int KPX_CheckForUpdate (kpx_manifest_t *out_manifest, int *out_has_update, char *err, int err_size);

/* Conditional update check supporting HTTP ETag / If-None-Match (304 Not Modified) on the Stable channel. */
int KPX_CheckForUpdateConditional (const char *if_none_match,
                                   char *out_etag, int etag_size,
                                   int *out_not_modified,
                                   kpx_manifest_t *out_manifest,
                                   int *out_has_update,
                                   char *err, int err_size);

/* Channel-aware conditional update check (KPX_CHANNEL_STABLE or KPX_CHANNEL_BETA).
 * For Beta, compares installed_beta_sha against package_sha256 so hotfix beta builds are always detected. */
int KPX_CheckForUpdateChannel (int channel,
                               const char *installed_beta_sha,
                               const char *if_none_match,
                               char *out_etag, int etag_size,
                               int *out_not_modified,
                               kpx_manifest_t *out_manifest,
                               int *out_has_update,
                               char *err, int err_size);

/* Verify SHA-256 of a local update zip, extract, stage over install_dir, and self-replace current_launcher_exe (.old). */
int KPX_ApplyUpdateZipFile (const char *zip_path, const char *expected_sha256,
                            const char *install_dir, const char *current_launcher_exe,
                            kpx_progress_fn cb, void *ctx, char *err, int err_size);

/* Download zip, verify SHA-256, extract, stage over install_dir, and self-replace current_launcher_exe (.old). */
int KPX_ApplyUpdateZip (const kpx_manifest_t *m, const char *install_dir, const char *current_launcher_exe,
                        kpx_progress_fn cb, void *ctx, char *err, int err_size);

/* Remove stale <current_launcher_exe>.old from an earlier self-update. */
void KPX_CleanupOldLauncher (const char *current_launcher_exe);

#endif /* KPX_UPDATER_H */
