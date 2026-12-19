/*
 * kp_entcolor.h: Map entity "_color" parsing and lookup table shared by ref_gl and client.
 *
 * Parses LUMP_ENTITIES once on map load so KPX can tint brush models (*N), point models
 * (dm_safebag, props_*, misc_model, item_*, weapon_*, cast_*, etc.), sprites, target_laser
 * beams, lightflares, fire/smoke emitters, and rain/snow clouds without altering any frozen
 * network protocol, entity_t layout, or renderer ABI.
 */
#ifndef KP_ENTCOLOR_H
#define KP_ENTCOLOR_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Point-entity classification flags */
#define KP_EC_SAFEBAG		(1u << 0)
#define KP_EC_CASHSPAWN		(1u << 1)
#define KP_EC_ITEM			(1u << 2)
#define KP_EC_CAST			(1u << 3)
#define KP_EC_PROP			(1u << 4)
#define KP_EC_FIRE_SMOKE	(1u << 5)
#define KP_EC_DROP			(1u << 6)

typedef struct
{
	float			rgb[3];
	unsigned char	valid;
} kp_ec_bmodel_t;

typedef struct
{
	float			origin[3];
	float			rgb[3];
	unsigned int	flags;
	char			model_hint[64];
} kp_ec_point_t;

typedef struct
{
	float			origin[3];
	float			rgb[3];
	unsigned char	is_fire;
	unsigned char	is_smoke;
} kp_ec_emitter_t;

typedef struct
{
	float			origin[3];
	float			rgb[3];
	unsigned char	is_sun;
} kp_ec_flare_t;

typedef struct
{
	float			origin[3];
	float			rgb[3];
} kp_ec_beam_t;

typedef struct
{
	int				submodel;
	float			mins[3];
	float			maxs[3];
	float			rgb[3];
	unsigned char	has_bounds;
	unsigned char	is_snow;
} kp_ec_weather_t;

#define KP_EC_MAX_TRACKED	128

typedef struct
{
	const void		*model_ptr;
	float			origin[3];
	float			rgb[3];
	int				last_frame;
	unsigned char	active;
} kp_ec_tracked_t;

typedef struct
{
	kp_ec_bmodel_t	*bmodels;
	int				bmodel_cap;
	int				num_bmodels;

	kp_ec_point_t	*points;
	int				num_points;
	int				point_cap;

	kp_ec_emitter_t	*emitters;
	int				num_emitters;
	int				emitter_cap;

	kp_ec_flare_t	*flares;
	int				num_flares;
	int				flare_cap;

	kp_ec_beam_t	*beams;
	int				num_beams;
	int				beam_cap;

	kp_ec_weather_t	*weather;
	int				num_weather;
	int				weather_cap;

	kp_ec_tracked_t	tracked[KP_EC_MAX_TRACKED];
	int				num_tracked;
} kp_entcolor_table_t;

/* Parse an "_color" value string ("r g b" in 0..1 or 0..255). Returns 1 if valid non-white tint. */
int		KP_EntColor_Parse (const char *val, float out_rgb[3]);

void	KP_EntColor_Init (kp_entcolor_table_t *tbl);
void	KP_EntColor_Free (kp_entcolor_table_t *tbl);

/* Load entity colors from BSP LUMP_ENTITIES (entlen may be 0 if entstring is NUL-terminated). */
void	KP_EntColor_Load (kp_entcolor_table_t *tbl, const char *entstring, size_t entlen);

/* Populate world-space bounds of an elements_raincloud/elements_snowcloud inline submodel. */
void	KP_EntColor_SetWeatherBounds (kp_entcolor_table_t *tbl, int submodel,
			const float mins[3], const float maxs[3]);

/* Clear dynamic moving-entity tracker (e.g. on map change). */
void	KP_EntColor_ResetTracker (kp_entcolor_table_t *tbl);

/* Lookup helpers (all return 1 and write out_rgb[0..2] on match, 0 otherwise). */
int		KP_EntColor_MatchSubmodel (const kp_entcolor_table_t *tbl, int submodel, float out_rgb[3]);
int		KP_EntColor_MatchBrush (const kp_entcolor_table_t *tbl, const char *model_name, float out_rgb[3]);
int		KP_EntColor_MatchPoint (kp_entcolor_table_t *tbl, const float origin[3],
			const float oldorigin[3], const char *model_name, const void *model_ptr,
			int frame, float out_rgb[3]);
int		KP_EntColor_MatchBeam (const kp_entcolor_table_t *tbl, const float origin[3], float out_rgb[3]);
int		KP_EntColor_MatchEmitter (const kp_entcolor_table_t *tbl, const float origin[3],
			int is_fire, float out_rgb[3]);
int		KP_EntColor_MatchFlare (const kp_entcolor_table_t *tbl, const float origin[3],
			int is_sun, float out_rgb[3]);
int		KP_EntColor_MatchWeather (const kp_entcolor_table_t *tbl, const float origin[3], float out_rgb[3]);

#ifdef __cplusplus
}
#endif

#endif /* KP_ENTCOLOR_H */
