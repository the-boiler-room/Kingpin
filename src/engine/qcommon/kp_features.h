/*
 * kp_features.h: Shared declarative feature registry, presets, and profile I/O
 * for kingpin.exe, kp_launcher.exe, and offline validation tests.
 * Standalone C: no engine/renderer/OS-UI dependencies.
 */
#ifndef KP_FEATURES_H
#define KP_FEATURES_H

#define KP_MAX_FEATURES     256
#define KP_MAX_PACKS        256
#define KP_PROFILE_STR      512

typedef enum {
    KP_FEAT_BOOL  = 0,
    KP_FEAT_FLOAT = 1
} kp_feat_kind_t;

typedef enum {
    KP_SYNC_CLIENT     = 0, /* client/local KPX feature */
    KP_SYNC_SERVER_OPT = 1  /* remote KPX server overrides; vanilla server -> stock default */
} kp_feat_sync_t;

typedef enum {
    KP_SCOPE_CLIENT = 1,
    KP_SCOPE_SERVER = 2,
    KP_SCOPE_BOTH   = 3,
    KP_SCOPE_KPDED2 = 4,
    KP_SCOPE_MMOD   = 5
} kp_feat_scope_t;

typedef enum {
    KP_APPLY_LIVE    = 0,   /* takes effect immediately */
    KP_APPLY_MAP     = 1,   /* takes effect on next map load */
    KP_APPLY_VID     = 2,   /* requires vid_restart */
    KP_APPLY_SND     = 3,   /* requires snd_restart or map load */
    KP_APPLY_STARTUP = 4    /* latched before Qcommon_Init allocs & DLL load */
} kp_feat_apply_t;

enum {
    KP_COMPAT_STOCK_NET     = 1 << 0,   /* safe on 1999 / stock kpded2 servers */
    KP_COMPAT_STOCK_SAVES   = 1 << 1,   /* retail 1.21 saves remain loadable */
    KP_COMPAT_STOCK_GAMEDLL = 1 << 2    /* compatible with stock API v3 gamex86.dll */
};

typedef enum {
    KP_PRESET_VANILLA       = 0,
    KP_PRESET_MODERN_ONLINE = 1,
    KP_PRESET_EXT_FULL      = 2,
    KP_PRESET_CUSTOM        = 3
} kp_preset_t;

typedef enum {
    KP_TARGET_CLIENT       = 0,
    KP_TARGET_LISTEN       = 1,
    KP_TARGET_KPDED2_KPX   = 2,
    KP_TARGET_KPDED2_STOCK = 3
} kp_target_t;

typedef struct {
    const char      *cvar;
    const char      *label;
    const char      *category;
    const char      *description;
    const char      *contributor;
    kp_feat_scope_t  scope;
    kp_feat_apply_t  apply;
    unsigned         compat_flags;
    const char      *val_off;
    const char      *val_on;
    unsigned         preset_on_mask;    /* bit (1 << kp_preset_t) */
    const char      *requires_cvar;     /* NULL if none */
    const char      *conflicts_cvar;    /* NULL if none */
    kp_feat_kind_t   kind;              /* KP_FEAT_BOOL or KP_FEAT_FLOAT */
    kp_feat_sync_t   sync;              /* KP_SYNC_CLIENT or KP_SYNC_SERVER_OPT */
    const char      *val_default;       /* default numeric value string (NULL for bool) */
    float            min_val;           /* minimum allowed value for KP_FEAT_FLOAT */
    float            max_val;           /* maximum allowed value for KP_FEAT_FLOAT */
    float            step;              /* UI step increment for KP_FEAT_FLOAT */
} kp_feature_t;

typedef struct {
    kp_target_t     target;
    kp_preset_t     preset;
    char            gamedir[64];        /* "" or "main" = Base Kingpin, "mmod" = Monkey Mod, etc. */
    char            map[64];
    int             maxclients;
    int             port;
    char            extra_args[256];
    unsigned char   enabled[KP_MAX_FEATURES];
    unsigned char   has_custom[KP_MAX_FEATURES];
    char            custom_val[KP_MAX_FEATURES][32];
    int             num_packs;
    char            pack_dirs[KP_MAX_PACKS][64];
    unsigned char   pack_enabled[KP_MAX_PACKS];
} kp_profile_t;

int                 KP_FeatureCount (void);
const kp_feature_t *KP_FeatureGet (int idx);
int                 KP_FeatureFind (const char *cvar);
int                 KP_FeatureIsNumeric (const kp_feature_t *f);
int                 KP_FeatureIsServerOpt (const kp_feature_t *f);
void                KP_FormatFloat (float v, char *out, int out_size);
void                KP_ProfileGetValue (const kp_profile_t *prof, int idx, char *out, int out_size);
float               KP_ProfileGetFloat (const kp_profile_t *prof, int idx);
void                KP_ProfileSetFloat (kp_profile_t *prof, int idx, float v);
void                KP_ProfileResetFeature (kp_profile_t *prof, int idx);
const char         *KP_ApplyLabel (kp_feat_apply_t apply);
const char         *KP_ScopeLabel (kp_feat_scope_t scope);
const char         *KP_PresetName (kp_preset_t preset);
const char         *KP_TargetName (kp_target_t target);
const char         *KP_TargetExe (kp_target_t target);

void                KP_ProfileInitPreset (kp_profile_t *prof, kp_preset_t preset, kp_target_t target);
void                KP_ProfileNormalize (kp_profile_t *prof);
int                 KP_ProfileMatchesPreset (const kp_profile_t *prof, kp_preset_t preset);
kp_preset_t         KP_ProfileDetectPreset (const kp_profile_t *prof);
void                KP_ProfileFormatPackDirs (const kp_profile_t *prof, char *out, int out_size);

int                 KP_ProfileSave (const kp_profile_t *prof, const char *path);
int                 KP_ProfileLoad (kp_profile_t *prof, const char *path);
int                 KP_ProfileLastLoadRecoveredFromBak (void);
int                 KP_ProfileBuildArgs (const kp_profile_t *prof, const char *profile_rel,
                                         char *out_exe, int exe_size,
                                         char *out_args, int args_size);

int                 KP_FeaturesWriteJSON (const char *path);

#endif /* KP_FEATURES_H */
