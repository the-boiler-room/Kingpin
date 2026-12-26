/*
 * kp_launcher_maps.h: Cross-platform map discovery, catalog metadata lookup,
 * filtering, and multi-column sorting for KPX Win32 & Linux launchers.
 */
#ifndef KP_LAUNCHER_MAPS_H
#define KP_LAUNCHER_MAPS_H

#ifdef __cplusplus
extern "C" {
#endif

#define KP_LMAP_BSP_LEN     64
#define KP_LMAP_TITLE_LEN   96
#define KP_LMAP_LOC_LEN     128
#define KP_LMAP_MOD_LEN     64

enum {
    KP_LMAP_SORT_NAME  = 0,
    KP_LMAP_SORT_LOC   = 1,
    KP_LMAP_SORT_PLAYS = 2,
    KP_LMAP_SORT_DATE  = 3
};

typedef struct {
    char            bsp[KP_LMAP_BSP_LEN];
    char            title[KP_LMAP_TITLE_LEN];
    char            rel_loc[KP_LMAP_LOC_LEN];   /* e.g. "main/maps", "main/pak0.pak", "crash/maps" */
    char            mod_dir[KP_LMAP_MOD_LEN];   /* e.g. "main", "crash", "packs/hd" */
    int             plays;                      /* catalog baseline + local kpx_mapplays.dat */
    unsigned int    mtime;                      /* Unix epoch seconds (0 = unknown) */
    unsigned char   from_pak;                   /* 1 if inside a .pak archive, 0 if loose .bsp */
} kp_lmap_entry_t;

typedef struct {
    kp_lmap_entry_t *items;
    int              count;
    int              cap;
    int             *view;          /* filtered & sorted indices into items[] */
    int              view_count;
    int              view_cap;
    int              sort_col;      /* KP_LMAP_SORT_* */
    int              sort_desc;     /* 0 = ascending, 1 = descending */
} kp_lmap_list_t;

void KP_LMaps_Init (kp_lmap_list_t *list);
void KP_LMaps_Free (kp_lmap_list_t *list);

/* Optional cooperative-cancellation callback. Returning non-zero aborts KP_LMaps_ScanEx early. */
typedef int (*kp_lmap_cancel_fn) (void *ctx);

/* Scans game_root (and optional extra_root when launcher uses a separate write dir)
 * for maps in main, top-level mod folders, and packs/<pack> folders, covering both
 * loose BSP files under maps/ and BSP entries inside .pak archives.
 * Returns total number of discovered map entries. */
int  KP_LMaps_Scan (kp_lmap_list_t *list, const char *game_root, const char *extra_root);

/* Cooperative-cancel variant of KP_LMaps_Scan for background worker threads.
 * Returns -1 if aborted early via should_cancel(cancel_ctx), else discovered map count (>= 0). */
int  KP_LMaps_ScanEx (kp_lmap_list_t *list, const char *game_root, const char *extra_root,
                      kp_lmap_cancel_fn should_cancel, void *cancel_ctx);

/* Rebuilds list->view matching filter (case-insensitive substring of bsp, title, or rel_loc)
 * and sorts list->view using list->sort_col / list->sort_desc. Returns list->view_count. */
int  KP_LMaps_ApplyFilterAndSort (kp_lmap_list_t *list, const char *filter);

/* Handles a column header click: flips direction if clicking the active column, otherwise
 * activates the clicked column in its natural default order (Asc for Name/Location,
 * Desc for Popularity/Date Added). */
void KP_LMaps_ToggleSortColumn (kp_lmap_list_t *list, int col);

/* Formats mtime as UTC "YYYY-MM-DD", or "-" when 0 / invalid. */
void KP_LMaps_FormatDate (unsigned int mtime, char *out, int out_size);

/* Formats a human-readable single-line detail string for the launcher status/description box. */
void KP_LMaps_FormatDetail (const kp_lmap_entry_t *e, char *out, int out_size);

#ifdef __cplusplus
}
#endif

#endif /* KP_LAUNCHER_MAPS_H */
