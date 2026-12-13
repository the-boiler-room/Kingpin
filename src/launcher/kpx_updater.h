/*
 * kpx_updater.h: Manifest check, SHA-256 verification, and atomic in-place updater
 * shared by kpx_launcher.exe and updater_test.exe.
 */
#ifndef KPX_UPDATER_H
#define KPX_UPDATER_H

typedef struct {
    char            version[32];
    char            released[32];
    char            notes[512];
    char            package_url[512];
    char            package_sha256[65];
    unsigned long   package_bytes;
} kpx_manifest_t;

typedef void (*kpx_progress_fn)(unsigned long bytes_done, unsigned long bytes_total, const char *stage, void *ctx);

const char *KPX_GetManifestUrl (void);
int KPX_ParseManifestJSON (const char *json, kpx_manifest_t *out, char *err, int err_size);
int KPX_HttpGetToBuffer (const char *url, char *out_buf, int buf_size, int *out_len, char *err, int err_size);
int KPX_HttpDownloadToFile (const char *url, const char *dest_path, kpx_progress_fn cb, void *ctx, char *err, int err_size);
int KPX_Sha256FileHex (const char *path, char out_hex[65], char *err, int err_size);
int KPX_IsFileLockedByRunningProcess (const char *path);

/* Fetch manifest, parse, and compare against current KPX_VERSION_STR. Returns 1 on HTTP/parse success. */
int KPX_CheckForUpdate (kpx_manifest_t *out_manifest, int *out_has_update, char *err, int err_size);

/* Conditional update check supporting HTTP ETag / If-None-Match (304 Not Modified).
 * When HTTP 304 is returned, sets *out_not_modified = 1 and returns 1 without overwriting out_manifest. */
int KPX_CheckForUpdateConditional (const char *if_none_match,
                                   char *out_etag, int etag_size,
                                   int *out_not_modified,
                                   kpx_manifest_t *out_manifest,
                                   int *out_has_update,
                                   char *err, int err_size);

/* Download zip, verify SHA-256, extract, stage over install_dir, and self-replace current_launcher_exe (.old). */
int KPX_ApplyUpdateZip (const kpx_manifest_t *m, const char *install_dir, const char *current_launcher_exe,
                        kpx_progress_fn cb, void *ctx, char *err, int err_size);

/* Remove stale <current_launcher_exe>.old from an earlier self-update. */
void KPX_CleanupOldLauncher (const char *current_launcher_exe);

#endif /* KPX_UPDATER_H */
