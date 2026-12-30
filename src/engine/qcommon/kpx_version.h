/*
 * kpx_version.h: Shared KPX release version, update endpoint, and semver checks
 * used by kingpin.exe, kpx_launcher.exe, and offline tests.
 */
#ifndef KPX_VERSION_H
#define KPX_VERSION_H

#define KPX_VER_MAJOR 0
#define KPX_VER_MINOR 4
#define KPX_VER_PATCH 33

#define KPX_VERSION_STR         "0.4.33-beta.5"
#define KPX_UPDATE_MANIFEST_URL "https://theboilerroom.party/downloads/kpx/manifest.json"
#define KPX_BETA_MANIFEST_URL   "https://theboilerroom.party/downloads/kpx/manifest-beta.json"
#define KPX_UPDATE_SITE_URL     "https://theboilerroom.party/"

/* Parse "[v]M.m[.p][...]" into integer components. Returns 1 if valid, 0 otherwise. */
int KPX_ParseSemVer (const char *s, int *out_maj, int *out_min, int *out_pat);

/* Compare two valid semvers: -1 if a < b, 0 if a == b or either invalid, +1 if a > b. */
int KPX_CompareSemVer (const char *a, const char *b);

/*
 * Check whether current_ver fails a server's kpx_minversion requirement while guarding
 * against non-version words ("block", etc.) and unreachable/fake anti-KPX version caps.
 * Returns 1 if client should refuse and prompt the user to update, 0 if allowed.
 */
int KPX_CheckMinVersion (const char *current_ver, const char *server_min_ver, const char *latest_published_ver);

/*
 * Detect and heal a main/kpx_config.cfg polluted by leaked Crash mod weapon binds.
 * Restores clean binds from config.cfg, kpx_config.cfg.bak, or stock defaults while preserving cvars.
 * Returns 1 if repaired, 0 otherwise.
 */
int KPX_HealPollutedMainKpxConfig (const char *gamedir);

#endif /* KPX_VERSION_H */
