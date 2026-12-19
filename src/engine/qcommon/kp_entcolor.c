/*
 * kp_entcolor.c: Pure C BSP entity-lump "_color" parser and matcher (shared by ref_gl and client).
 */
#include "kp_entcolor.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define KP_EC_MAX_BMODELS	65536
#define KP_EC_MAX_LIST		8192

static int ec_stricmp (const char *a, const char *b)
{
	unsigned char ca, cb;

	if (!a || !b)
		return (a == b) ? 0 : (a ? 1 : -1);
	for (;;)
	{
		ca = (unsigned char)tolower ((unsigned char)*a++);
		cb = (unsigned char)tolower ((unsigned char)*b++);
		if (ca != cb)
			return (int)ca - (int)cb;
		if (ca == 0)
			return 0;
	}
}

static int ec_strnicmp (const char *a, const char *b, size_t n)
{
	unsigned char ca, cb;

	if (!a || !b)
		return (a == b) ? 0 : (a ? 1 : -1);
	while (n--)
	{
		ca = (unsigned char)tolower ((unsigned char)*a++);
		cb = (unsigned char)tolower ((unsigned char)*b++);
		if (ca != cb)
			return (int)ca - (int)cb;
		if (ca == 0)
			return 0;
	}
	return 0;
}

static int ec_stristr (const char *hay, const char *needle)
{
	size_t nlen;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (; *hay; hay++)
	{
		if (ec_strnicmp (hay, needle, nlen) == 0)
			return 1;
	}
	return 0;
}

static void ec_norm_path (char *dst, size_t dst_size, const char *src)
{
	size_t i = 0;

	if (!dst || dst_size == 0)
		return;
	if (!src)
	{
		dst[0] = '\0';
		return;
	}
	while (*src && i + 1 < dst_size)
	{
		char c = *src++;
		if (c == '\\')
			c = '/';
		dst[i++] = (char)tolower ((unsigned char)c);
	}
	dst[i] = '\0';
}

int KP_EntColor_Parse (const char *val, float out_rgb[3])
{
	const char	*p = val;
	char		*end = NULL;
	double		c[3];
	double		peak;
	int			i;

	if (!val || !out_rgb)
		return 0;

	for (i = 0; i < 3; i++)
	{
		while (*p && isspace ((unsigned char)*p))
			p++;
		if (!*p)
			return 0;
		c[i] = strtod (p, &end);
		if (end == p || !isfinite (c[i]))
			return 0;
		p = end;
	}

	for (i = 0; i < 3; i++)
	{
		if (c[i] < 0.0)
			c[i] = 0.0;
	}

	peak = c[0];
	if (c[1] > peak) peak = c[1];
	if (c[2] > peak) peak = c[2];

	/* Auto-normalize 0..255 color triplets (TrenchBroom color255 / Radiant) */
	if (peak > 1.0)
	{
		for (i = 0; i < 3; i++)
			c[i] /= 255.0;
	}

	for (i = 0; i < 3; i++)
	{
		if (c[i] < 0.0) c[i] = 0.0;
		if (c[i] > 1.0) c[i] = 1.0;
		out_rgb[i] = (float)c[i];
	}

	/* Pure white is a no-op so untinted fast paths stay active */
	if (fabsf (out_rgb[0] - 1.0f) < 1e-4f &&
		fabsf (out_rgb[1] - 1.0f) < 1e-4f &&
		fabsf (out_rgb[2] - 1.0f) < 1e-4f)
	{
		return 0;
	}

	return 1;
}

static int ec_parse_vec3 (const char *val, float out[3])
{
	const char	*p = val;
	char		*end = NULL;
	int			i;

	if (!val || !out)
		return 0;
	for (i = 0; i < 3; i++)
	{
		double v;
		while (*p && isspace ((unsigned char)*p))
			p++;
		if (!*p)
			return 0;
		v = strtod (p, &end);
		if (end == p || !isfinite (v))
			return 0;
		out[i] = (float)v;
		p = end;
	}
	return 1;
}

void KP_EntColor_Init (kp_entcolor_table_t *tbl)
{
	if (!tbl)
		return;
	memset (tbl, 0, sizeof (*tbl));
}

void KP_EntColor_Free (kp_entcolor_table_t *tbl)
{
	if (!tbl)
		return;
	free (tbl->bmodels);
	free (tbl->points);
	free (tbl->emitters);
	free (tbl->flares);
	free (tbl->beams);
	free (tbl->weather);
	memset (tbl, 0, sizeof (*tbl));
}

void KP_EntColor_ResetTracker (kp_entcolor_table_t *tbl)
{
	if (!tbl)
		return;
	memset (tbl->tracked, 0, sizeof (tbl->tracked));
	tbl->num_tracked = 0;
}

static void ec_set_bmodel (kp_entcolor_table_t *tbl, int submodel, const float rgb[3])
{
	if (submodel <= 0 || submodel >= KP_EC_MAX_BMODELS)
		return;
	if (submodel >= tbl->bmodel_cap)
	{
		int new_cap = tbl->bmodel_cap ? tbl->bmodel_cap : 64;
		kp_ec_bmodel_t *nb;

		while (new_cap <= submodel)
			new_cap *= 2;
		if (new_cap > KP_EC_MAX_BMODELS)
			new_cap = KP_EC_MAX_BMODELS;
		nb = (kp_ec_bmodel_t *)realloc (tbl->bmodels, (size_t)new_cap * sizeof (*nb));
		if (!nb)
			return;
		memset (nb + tbl->bmodel_cap, 0, (size_t)(new_cap - tbl->bmodel_cap) * sizeof (*nb));
		tbl->bmodels = nb;
		tbl->bmodel_cap = new_cap;
	}
	if (!tbl->bmodels[submodel].valid)
		tbl->num_bmodels++;
	tbl->bmodels[submodel].rgb[0] = rgb[0];
	tbl->bmodels[submodel].rgb[1] = rgb[1];
	tbl->bmodels[submodel].rgb[2] = rgb[2];
	tbl->bmodels[submodel].valid = 1;
}

static void ec_add_point (kp_entcolor_table_t *tbl, const float origin[3], const float rgb[3],
	unsigned int flags, const char *model_hint)
{
	kp_ec_point_t *pt;

	if (tbl->num_points >= KP_EC_MAX_LIST)
		return;
	if (tbl->num_points >= tbl->point_cap)
	{
		int new_cap = tbl->point_cap ? tbl->point_cap * 2 : 64;
		kp_ec_point_t *np;

		if (new_cap > KP_EC_MAX_LIST)
			new_cap = KP_EC_MAX_LIST;
		np = (kp_ec_point_t *)realloc (tbl->points, (size_t)new_cap * sizeof (*np));
		if (!np)
			return;
		tbl->points = np;
		tbl->point_cap = new_cap;
	}
	pt = &tbl->points[tbl->num_points++];
	pt->origin[0] = origin[0];
	pt->origin[1] = origin[1];
	pt->origin[2] = origin[2];
	pt->rgb[0] = rgb[0];
	pt->rgb[1] = rgb[1];
	pt->rgb[2] = rgb[2];
	pt->flags = flags;
	ec_norm_path (pt->model_hint, sizeof (pt->model_hint), model_hint ? model_hint : "");
}

static void ec_add_emitter (kp_entcolor_table_t *tbl, const float origin[3], const float rgb[3],
	int is_fire, int is_smoke)
{
	kp_ec_emitter_t *em;

	if (tbl->num_emitters >= KP_EC_MAX_LIST)
		return;
	if (tbl->num_emitters >= tbl->emitter_cap)
	{
		int new_cap = tbl->emitter_cap ? tbl->emitter_cap * 2 : 32;
		kp_ec_emitter_t *ne;

		if (new_cap > KP_EC_MAX_LIST)
			new_cap = KP_EC_MAX_LIST;
		ne = (kp_ec_emitter_t *)realloc (tbl->emitters, (size_t)new_cap * sizeof (*ne));
		if (!ne)
			return;
		tbl->emitters = ne;
		tbl->emitter_cap = new_cap;
	}
	em = &tbl->emitters[tbl->num_emitters++];
	em->origin[0] = origin[0];
	em->origin[1] = origin[1];
	em->origin[2] = origin[2];
	em->rgb[0] = rgb[0];
	em->rgb[1] = rgb[1];
	em->rgb[2] = rgb[2];
	em->is_fire = (unsigned char)(is_fire ? 1 : 0);
	em->is_smoke = (unsigned char)(is_smoke ? 1 : 0);
}

static void ec_add_flare (kp_entcolor_table_t *tbl, const float origin[3], const float rgb[3], int is_sun)
{
	kp_ec_flare_t *fl;

	if (tbl->num_flares >= KP_EC_MAX_LIST)
		return;
	if (tbl->num_flares >= tbl->flare_cap)
	{
		int new_cap = tbl->flare_cap ? tbl->flare_cap * 2 : 32;
		kp_ec_flare_t *nf;

		if (new_cap > KP_EC_MAX_LIST)
			new_cap = KP_EC_MAX_LIST;
		nf = (kp_ec_flare_t *)realloc (tbl->flares, (size_t)new_cap * sizeof (*nf));
		if (!nf)
			return;
		tbl->flares = nf;
		tbl->flare_cap = new_cap;
	}
	fl = &tbl->flares[tbl->num_flares++];
	fl->origin[0] = origin[0];
	fl->origin[1] = origin[1];
	fl->origin[2] = origin[2];
	fl->rgb[0] = rgb[0];
	fl->rgb[1] = rgb[1];
	fl->rgb[2] = rgb[2];
	fl->is_sun = (unsigned char)(is_sun ? 1 : 0);
}

static void ec_add_beam (kp_entcolor_table_t *tbl, const float origin[3], const float rgb[3])
{
	kp_ec_beam_t *bm;

	if (tbl->num_beams >= KP_EC_MAX_LIST)
		return;
	if (tbl->num_beams >= tbl->beam_cap)
	{
		int new_cap = tbl->beam_cap ? tbl->beam_cap * 2 : 16;
		kp_ec_beam_t *nb;

		if (new_cap > KP_EC_MAX_LIST)
			new_cap = KP_EC_MAX_LIST;
		nb = (kp_ec_beam_t *)realloc (tbl->beams, (size_t)new_cap * sizeof (*nb));
		if (!nb)
			return;
		tbl->beams = nb;
		tbl->beam_cap = new_cap;
	}
	bm = &tbl->beams[tbl->num_beams++];
	bm->origin[0] = origin[0];
	bm->origin[1] = origin[1];
	bm->origin[2] = origin[2];
	bm->rgb[0] = rgb[0];
	bm->rgb[1] = rgb[1];
	bm->rgb[2] = rgb[2];
}

static void ec_add_weather (kp_entcolor_table_t *tbl, int submodel, const float rgb[3], int is_snow)
{
	kp_ec_weather_t *wt;

	if (submodel <= 0 || tbl->num_weather >= KP_EC_MAX_LIST)
		return;
	if (tbl->num_weather >= tbl->weather_cap)
	{
		int new_cap = tbl->weather_cap ? tbl->weather_cap * 2 : 8;
		kp_ec_weather_t *nw;

		if (new_cap > KP_EC_MAX_LIST)
			new_cap = KP_EC_MAX_LIST;
		nw = (kp_ec_weather_t *)realloc (tbl->weather, (size_t)new_cap * sizeof (*nw));
		if (!nw)
			return;
		tbl->weather = nw;
		tbl->weather_cap = new_cap;
	}
	wt = &tbl->weather[tbl->num_weather++];
	memset (wt, 0, sizeof (*wt));
	wt->submodel = submodel;
	wt->rgb[0] = rgb[0];
	wt->rgb[1] = rgb[1];
	wt->rgb[2] = rgb[2];
	wt->is_snow = (unsigned char)(is_snow ? 1 : 0);
}

/* Parse next Quake-style token (quoted string or bare word) bounded by end. */
static const char *ec_next_token (const char *p, const char *end, char *out, size_t out_size)
{
	size_t len = 0;

	if (out && out_size > 0)
		out[0] = '\0';

	while (p < end)
	{
		/* Skip whitespace */
		while (p < end && (unsigned char)*p <= ' ')
			p++;
		if (p >= end)
			return NULL;

		/* Skip // comments */
		if (p[0] == '/' && p + 1 < end && p[1] == '/')
		{
			while (p < end && *p != '\n')
				p++;
			continue;
		}
		break;
	}
	if (p >= end)
		return NULL;

	if (*p == '"')
	{
		p++;
		while (p < end && *p != '"')
		{
			if (len + 1 < out_size)
				out[len++] = *p;
			p++;
		}
		if (p < end && *p == '"')
			p++;
		if (out && out_size > 0)
			out[len] = '\0';
		return p;
	}

	if (*p == '{' || *p == '}')
	{
		if (out && out_size > 1)
		{
			out[0] = *p;
			out[1] = '\0';
		}
		return p + 1;
	}

	while (p < end && (unsigned char)*p > ' ' && *p != '{' && *p != '}' && *p != '"')
	{
		if (len + 1 < out_size)
			out[len++] = *p;
		p++;
	}
	if (out && out_size > 0)
		out[len] = '\0';
	return p;
}

static int ec_is_excluded_point_class (const char *cn)
{
	if (!cn || !cn[0])
		return 1;
	if (!ec_stricmp (cn, "worldspawn") ||
		!ec_stricmp (cn, "light") ||
		!ec_stricmp (cn, "junior") ||
		!ec_stricmp (cn, "lightflare") ||
		!ec_stricmp (cn, "light_sconce") ||
		!ec_stricmp (cn, "light_bulb") ||
		!ec_stricmp (cn, "light_pendant") ||
		!ec_stricmp (cn, "light_deco_sconce") ||
		!ec_stricmp (cn, "light_chandelier") ||
		!ec_stricmp (cn, "elps") ||
		!ec_stricmp (cn, "refl") ||
		!ec_stricmp (cn, "func_areaportal") ||
		!ec_stricmp (cn, "func_timer") ||
		!ec_stricmp (cn, "func_clock") ||
		!ec_stricmp (cn, "func_killbox") ||
		!ec_stricmp (cn, "func_group") ||
		!ec_stricmp (cn, "target_speaker") ||
		!ec_stricmp (cn, "target_relay") ||
		!ec_stricmp (cn, "target_timer") ||
		!ec_stricmp (cn, "target_changelevel") ||
		!ec_stricmp (cn, "target_earthquake") ||
		!ec_stricmp (cn, "target_crosslevel_trigger") ||
		!ec_stricmp (cn, "target_crosslevel_target") ||
		!ec_stricmp (cn, "target_lightramp") ||
		!ec_stricmp (cn, "target_secret") ||
		!ec_stricmp (cn, "target_goal") ||
		!ec_stricmp (cn, "target_spawner") ||
		!ec_stricmp (cn, "target_splash") ||
		!ec_stricmp (cn, "target_temp_entity") ||
		!ec_stricmp (cn, "target_explosion") ||
		!ec_stricmp (cn, "target_blaster") ||
		!ec_stricmp (cn, "target_laser") ||
		!ec_stricmp (cn, "target_mal_laser"))
	{
		return 1;
	}
	if (!ec_strnicmp (cn, "info_", 5) ||
		!ec_strnicmp (cn, "trigger_", 8) ||
		!ec_strnicmp (cn, "path_", 5) ||
		!ec_strnicmp (cn, "ai_", 3) ||
		!ec_strnicmp (cn, "elements_", 9))
	{
		return 1;
	}
	return 0;
}

static void ec_classify_and_store (kp_entcolor_table_t *tbl,
	const char *classname, const char *model, const float origin[3], int has_origin,
	int spawnflags, int dmg, const float rgb[3])
{
	int is_fire = 0;
	int is_smoke = 0;

	if (!classname || !classname[0])
		return;

	/* 1. Flares: lightflare or light with FLARE spawnflag (2) */
	if (!ec_stricmp (classname, "lightflare") ||
		(!ec_stricmp (classname, "light") && (spawnflags & 2)))
	{
		if (has_origin)
			ec_add_flare (tbl, origin, rgb, (dmg == 1) ? 1 : 0);
		return;
	}

	/* 2. Weather clouds (brush entities whose submodel bounds define the particle box) */
	if (!ec_stricmp (classname, "elements_raincloud") ||
		!ec_stricmp (classname, "elements_snowcloud"))
	{
		if (model && model[0] == '*')
		{
			int sub = atoi (model + 1);
			if (sub > 0)
				ec_add_weather (tbl, sub, rgb, !ec_stricmp (classname, "elements_snowcloud"));
		}
		return;
	}

	/* 3. Laser beams */
	if (!ec_stricmp (classname, "target_laser") ||
		!ec_stricmp (classname, "target_mal_laser"))
	{
		if (has_origin)
			ec_add_beam (tbl, origin, rgb);
		return;
	}

	/* 4. Fire and smoke temp-entity emitters */
	if (!ec_strnicmp (classname, "light_fire_", 11))
		is_fire = 1;
	else if (!ec_strnicmp (classname, "smoke_", 6) || !ec_stricmp (classname, "misc_smoke"))
		is_smoke = 1;

	if (is_fire || is_smoke)
	{
		if (has_origin)
		{
			ec_add_emitter (tbl, origin, rgb, is_fire, is_smoke);
			ec_add_point (tbl, origin, rgb, KP_EC_FIRE_SMOKE, model);
		}
		return;
	}

	/* 5. Inline brush models (*1, *2, ...) except invisible triggers / portals / killboxes */
	if (model && model[0] == '*')
	{
		int sub = atoi (model + 1);
		if (sub > 0 &&
			ec_strnicmp (classname, "trigger_", 8) != 0 &&
			ec_stricmp (classname, "func_areaportal") != 0 &&
			ec_stricmp (classname, "func_killbox") != 0 &&
			ec_stricmp (classname, "func_group") != 0)
		{
			ec_set_bmodel (tbl, sub, rgb);
		}
		return;
	}

	/* 6. Point visual entities (models / sprites) */
	if (!has_origin || ec_is_excluded_point_class (classname))
		return;

	{
		unsigned int flags = 0;

		if (!ec_stricmp (classname, "dm_safebag"))
			flags = KP_EC_SAFEBAG;
		else if (!ec_stricmp (classname, "dm_cashspawn"))
			flags = KP_EC_CASHSPAWN | KP_EC_DROP;
		else if (!ec_strnicmp (classname, "item_", 5) ||
				 !ec_strnicmp (classname, "weapon_", 7) ||
				 !ec_strnicmp (classname, "ammo_", 5) ||
				 !ec_strnicmp (classname, "pistol_mod_", 11) ||
				 !ec_strnicmp (classname, "hmg_mod_", 8))
			flags = KP_EC_ITEM | KP_EC_DROP;
		else if (!ec_strnicmp (classname, "cast_", 5))
			flags = KP_EC_CAST | KP_EC_DROP;
		else
			flags = KP_EC_PROP | KP_EC_DROP;

		ec_add_point (tbl, origin, rgb, flags, model);
	}
}

void KP_EntColor_Load (kp_entcolor_table_t *tbl, const char *entstring, size_t entlen)
{
	const char	*p, *end;
	char		tok[256];

	if (!tbl)
		return;
	KP_EntColor_Free (tbl);

	if (!entstring || !entstring[0])
		return;

	p = entstring;
	end = entlen ? (entstring + entlen) : (entstring + strlen (entstring));

	while ((p = ec_next_token (p, end, tok, sizeof (tok))) != NULL)
	{
		char	classname[64];
		char	model[128];
		float	origin[3];
		float	rgb[3];
		int		has_origin = 0;
		int		has_color = 0;
		int		spawnflags = 0;
		int		dmg = 0;

		if (tok[0] != '{' || tok[1] != '\0')
			continue;

		classname[0] = '\0';
		model[0] = '\0';
		origin[0] = origin[1] = origin[2] = 0.0f;
		rgb[0] = rgb[1] = rgb[2] = 1.0f;

		while ((p = ec_next_token (p, end, tok, sizeof (tok))) != NULL)
		{
			char key[128];
			char val[256];

			if (tok[0] == '}' && tok[1] == '\0')
				break;

			strncpy (key, tok, sizeof (key) - 1);
			key[sizeof (key) - 1] = '\0';

			p = ec_next_token (p, end, val, sizeof (val));
			if (!p)
				break;
			if (val[0] == '}' && val[1] == '\0')
				break;

			if (!ec_stricmp (key, "classname"))
			{
				strncpy (classname, val, sizeof (classname) - 1);
				classname[sizeof (classname) - 1] = '\0';
			}
			else if (!ec_stricmp (key, "model"))
			{
				strncpy (model, val, sizeof (model) - 1);
				model[sizeof (model) - 1] = '\0';
			}
			else if (!ec_stricmp (key, "origin"))
			{
				if (ec_parse_vec3 (val, origin))
					has_origin = 1;
			}
			else if (!ec_stricmp (key, "_color"))
			{
				if (KP_EntColor_Parse (val, rgb))
					has_color = 1;
			}
			else if (!ec_stricmp (key, "spawnflags"))
			{
				spawnflags = atoi (val);
			}
			else if (!ec_stricmp (key, "dmg"))
			{
				dmg = atoi (val);
			}
		}

		if (has_color && classname[0])
			ec_classify_and_store (tbl, classname, model, origin, has_origin, spawnflags, dmg, rgb);
	}
}

void KP_EntColor_SetWeatherBounds (kp_entcolor_table_t *tbl, int submodel,
	const float mins[3], const float maxs[3])
{
	int i;

	if (!tbl || submodel <= 0 || !mins || !maxs)
		return;
	for (i = 0; i < tbl->num_weather; i++)
	{
		if (tbl->weather[i].submodel == submodel)
		{
			tbl->weather[i].mins[0] = mins[0];
			tbl->weather[i].mins[1] = mins[1];
			tbl->weather[i].mins[2] = mins[2];
			tbl->weather[i].maxs[0] = maxs[0];
			tbl->weather[i].maxs[1] = maxs[1];
			tbl->weather[i].maxs[2] = maxs[2];
			tbl->weather[i].has_bounds = 1;
		}
	}
}

int KP_EntColor_MatchSubmodel (const kp_entcolor_table_t *tbl, int submodel, float out_rgb[3])
{
	if (!tbl || !tbl->num_bmodels || submodel <= 0 || submodel >= tbl->bmodel_cap || !out_rgb)
		return 0;
	if (!tbl->bmodels[submodel].valid)
		return 0;
	out_rgb[0] = tbl->bmodels[submodel].rgb[0];
	out_rgb[1] = tbl->bmodels[submodel].rgb[1];
	out_rgb[2] = tbl->bmodels[submodel].rgb[2];
	return 1;
}

int KP_EntColor_MatchBrush (const kp_entcolor_table_t *tbl, const char *model_name, float out_rgb[3])
{
	if (!model_name || model_name[0] != '*')
		return 0;
	return KP_EntColor_MatchSubmodel (tbl, atoi (model_name + 1), out_rgb);
}

static int ec_is_player_model (const char *m)
{
	if (!m || !m[0])
		return 0;
	return (!ec_strnicmp (m, "players/", 8) || ec_stristr (m, "/players/")) ? 1 : 0;
}

static int ec_model_matches_point (const kp_ec_point_t *pt, const char *norm_model)
{
	if (pt->model_hint[0])
	{
		if (!norm_model[0] || !ec_stristr (norm_model, pt->model_hint))
			return 0;
	}
	if (pt->flags & KP_EC_SAFEBAG)
	{
		/* dm_safebag uses money_lg.md2; avoid tinting a dropped gun sitting on the safe */
		if (!norm_model[0] || (!ec_stristr (norm_model, "money") && !ec_stristr (norm_model, "safe") && !ec_stristr (norm_model, "bag")))
			return 0;
	}
	else if (pt->flags & KP_EC_CASHSPAWN)
	{
		if (!norm_model[0] || (!ec_stristr (norm_model, "money") && !ec_stristr (norm_model, "cash")))
			return 0;
	}
	else if (pt->flags & KP_EC_CAST)
	{
		if (!norm_model[0] || !ec_stristr (norm_model, "actors/"))
			return 0;
	}
	else if (pt->flags & KP_EC_ITEM)
	{
		if (!pt->model_hint[0] && norm_model[0])
		{
			if (!ec_stristr (norm_model, "pu_icon/") &&
				!ec_stristr (norm_model, "weapons/") &&
				!ec_stristr (norm_model, "items/") &&
				!ec_stristr (norm_model, "cash") &&
				!ec_stristr (norm_model, "money") &&
				!ec_stristr (norm_model, "ammo") &&
				!ec_stristr (norm_model, "armor") &&
				!ec_stristr (norm_model, "health"))
			{
				return 0;
			}
		}
	}
	return 1;
}

static void ec_tracker_record (kp_entcolor_table_t *tbl, const void *model_ptr,
	const float origin[3], const float rgb[3], int frame)
{
	int i, free_slot = -1, oldest_slot = 0, oldest_frame = 0x7fffffff;

	if (!model_ptr || frame <= 0)
		return;

	for (i = 0; i < KP_EC_MAX_TRACKED; i++)
	{
		kp_ec_tracked_t *tr = &tbl->tracked[i];
		if (!tr->active)
		{
			if (free_slot < 0)
				free_slot = i;
			continue;
		}
		if (tr->model_ptr == model_ptr)
		{
			float dx = fabsf (tr->origin[0] - origin[0]);
			float dy = fabsf (tr->origin[1] - origin[1]);
			float dz = fabsf (tr->origin[2] - origin[2]);
			if (dx <= 12.0f && dy <= 12.0f && dz <= 12.0f)
			{
				tr->origin[0] = origin[0];
				tr->origin[1] = origin[1];
				tr->origin[2] = origin[2];
				tr->rgb[0] = rgb[0];
				tr->rgb[1] = rgb[1];
				tr->rgb[2] = rgb[2];
				tr->last_frame = frame;
				return;
			}
		}
		if (tr->last_frame < oldest_frame)
		{
			oldest_frame = tr->last_frame;
			oldest_slot = i;
		}
	}

	i = (free_slot >= 0) ? free_slot : oldest_slot;
	tbl->tracked[i].model_ptr = model_ptr;
	tbl->tracked[i].origin[0] = origin[0];
	tbl->tracked[i].origin[1] = origin[1];
	tbl->tracked[i].origin[2] = origin[2];
	tbl->tracked[i].rgb[0] = rgb[0];
	tbl->tracked[i].rgb[1] = rgb[1];
	tbl->tracked[i].rgb[2] = rgb[2];
	tbl->tracked[i].last_frame = frame;
	tbl->tracked[i].active = 1;
	if (i >= tbl->num_tracked)
		tbl->num_tracked = i + 1;
}

int KP_EntColor_MatchPoint (kp_entcolor_table_t *tbl, const float origin[3],
	const float oldorigin[3], const char *model_name, const void *model_ptr,
	int frame, float out_rgb[3])
{
	char	norm_model[128];
	int		i, best = -1;
	int		best_exact = 0;
	float	best_d2 = 1e30f;

	if (!tbl || !tbl->num_points || !origin || !out_rgb)
		return 0;

	ec_norm_path (norm_model, sizeof (norm_model), model_name ? model_name : "");

	/* Never tint multiplayer player models or viewmodels from map point entities */
	if (ec_is_player_model (norm_model) || ec_stristr (norm_model, "v_wep"))
		return 0;

	for (i = 0; i < tbl->num_points; i++)
	{
		const kp_ec_point_t *pt = &tbl->points[i];
		float dx, dy, dz, drop, d2;
		int exact = 0;

		if (!ec_model_matches_point (pt, norm_model))
			continue;

		dx = fabsf (origin[0] - pt->origin[0]);
		dy = fabsf (origin[1] - pt->origin[1]);
		dz = fabsf (origin[2] - pt->origin[2]);

		if (dx <= 4.0f && dy <= 4.0f && dz <= 8.0f)
		{
			exact = 1;
		}
		else if (pt->flags & KP_EC_CASHSPAWN)
		{
			/* Cash spawned by dm_cashspawn drops/bounces near the spawner */
			drop = pt->origin[2] - origin[2];
			if (dx > 36.0f || dy > 36.0f || drop < -12.0f || drop > 128.0f)
				continue;
		}
		else if (pt->flags & KP_EC_DROP)
		{
			/* Items, weapons, props, misc_model, cast_* often droptofloor downward in Z */
			drop = pt->origin[2] - origin[2];
			if (dx > 6.0f || dy > 6.0f || drop < -4.0f || drop > 128.0f)
				continue;
		}
		else
		{
			continue;
		}

		d2 = dx * dx + dy * dy + dz * dz;
		if (best < 0 || (exact && !best_exact) || (exact == best_exact && d2 < best_d2))
		{
			best = i;
			best_exact = exact;
			best_d2 = d2;
		}
	}

	if (best >= 0)
	{
		const kp_ec_point_t *pt = &tbl->points[best];
		out_rgb[0] = pt->rgb[0];
		out_rgb[1] = pt->rgb[1];
		out_rgb[2] = pt->rgb[2];
		if (model_ptr && frame > 0 && !(pt->flags & KP_EC_SAFEBAG))
			ec_tracker_record (tbl, model_ptr, origin, out_rgb, frame);
		return 1;
	}

	/* Follow moving/pushed/animated tinted entities (pushable chairs, falling cans, walking cast_*) */
	if (model_ptr && oldorigin && tbl->num_tracked > 0 && frame > 0)
	{
		int best_tr = -1;
		float tr_d2 = 1e30f;

		for (i = 0; i < tbl->num_tracked; i++)
		{
			kp_ec_tracked_t *tr = &tbl->tracked[i];
			float dx, dy, dz, d2;

			if (!tr->active)
				continue;
			if (frame - tr->last_frame > 30)
			{
				tr->active = 0;
				continue;
			}
			if (tr->model_ptr != model_ptr)
				continue;

			dx = fabsf (oldorigin[0] - tr->origin[0]);
			dy = fabsf (oldorigin[1] - tr->origin[1]);
			dz = fabsf (oldorigin[2] - tr->origin[2]);
			if (dx <= 16.0f && dy <= 16.0f && dz <= 16.0f)
			{
				d2 = dx * dx + dy * dy + dz * dz;
				if (d2 < tr_d2)
				{
					tr_d2 = d2;
					best_tr = i;
				}
			}
		}

		if (best_tr >= 0)
		{
			kp_ec_tracked_t *tr = &tbl->tracked[best_tr];
			out_rgb[0] = tr->rgb[0];
			out_rgb[1] = tr->rgb[1];
			out_rgb[2] = tr->rgb[2];
			tr->origin[0] = origin[0];
			tr->origin[1] = origin[1];
			tr->origin[2] = origin[2];
			tr->last_frame = frame;
			return 1;
		}
	}

	return 0;
}

int KP_EntColor_MatchBeam (const kp_entcolor_table_t *tbl, const float origin[3], float out_rgb[3])
{
	int		i, best = -1;
	float	best_d2 = 1e30f;

	if (!tbl || !tbl->num_beams || !origin || !out_rgb)
		return 0;

	for (i = 0; i < tbl->num_beams; i++)
	{
		float dx = fabsf (origin[0] - tbl->beams[i].origin[0]);
		float dy = fabsf (origin[1] - tbl->beams[i].origin[1]);
		float dz = fabsf (origin[2] - tbl->beams[i].origin[2]);
		if (dx <= 6.0f && dy <= 6.0f && dz <= 6.0f)
		{
			float d2 = dx * dx + dy * dy + dz * dz;
			if (d2 < best_d2)
			{
				best_d2 = d2;
				best = i;
			}
		}
	}
	if (best < 0)
		return 0;
	out_rgb[0] = tbl->beams[best].rgb[0];
	out_rgb[1] = tbl->beams[best].rgb[1];
	out_rgb[2] = tbl->beams[best].rgb[2];
	return 1;
}

int KP_EntColor_MatchEmitter (const kp_entcolor_table_t *tbl, const float origin[3],
	int is_fire, float out_rgb[3])
{
	int		i, best = -1;
	float	best_d2 = 1e30f;

	if (!tbl || !tbl->num_emitters || !origin || !out_rgb)
		return 0;

	for (i = 0; i < tbl->num_emitters; i++)
	{
		const kp_ec_emitter_t *em = &tbl->emitters[i];
		float dx, dy, dz, d2;

		if (is_fire && !em->is_fire)
			continue;
		if (!is_fire && !em->is_smoke)
			continue;

		dx = fabsf (origin[0] - em->origin[0]);
		dy = fabsf (origin[1] - em->origin[1]);
		dz = fabsf (origin[2] - em->origin[2]);
		if (dx <= 8.0f && dy <= 8.0f && dz <= 8.0f)
		{
			d2 = dx * dx + dy * dy + dz * dz;
			if (d2 < best_d2)
			{
				best_d2 = d2;
				best = i;
			}
		}
	}
	if (best < 0)
		return 0;
	out_rgb[0] = tbl->emitters[best].rgb[0];
	out_rgb[1] = tbl->emitters[best].rgb[1];
	out_rgb[2] = tbl->emitters[best].rgb[2];
	return 1;
}

int KP_EntColor_MatchFlare (const kp_entcolor_table_t *tbl, const float origin[3],
	int is_sun, float out_rgb[3])
{
	int		i, best = -1;
	float	best_d2 = 1e30f;

	if (!tbl || !tbl->num_flares || !origin || !out_rgb)
		return 0;

	for (i = 0; i < tbl->num_flares; i++)
	{
		const kp_ec_flare_t *fl = &tbl->flares[i];

		if (is_sun)
		{
			float len_a, len_b, dot;
			if (!fl->is_sun)
				continue;
			len_a = sqrtf (origin[0] * origin[0] + origin[1] * origin[1] + origin[2] * origin[2]);
			len_b = sqrtf (fl->origin[0] * fl->origin[0] + fl->origin[1] * fl->origin[1] + fl->origin[2] * fl->origin[2]);
			if (len_a < 1e-4f || len_b < 1e-4f)
				continue;
			dot = (origin[0] * fl->origin[0] + origin[1] * fl->origin[1] + origin[2] * fl->origin[2]) / (len_a * len_b);
			if (dot > 0.995f)
			{
				float err = 1.0f - dot;
				if (err < best_d2)
				{
					best_d2 = err;
					best = i;
				}
			}
		}
		else
		{
			float dx, dy, dz, d2;
			if (fl->is_sun)
				continue;
			dx = fabsf (origin[0] - fl->origin[0]);
			dy = fabsf (origin[1] - fl->origin[1]);
			dz = fabsf (origin[2] - fl->origin[2]);
			if (dx <= 4.0f && dy <= 4.0f && dz <= 4.0f)
			{
				d2 = dx * dx + dy * dy + dz * dz;
				if (d2 < best_d2)
				{
					best_d2 = d2;
					best = i;
				}
			}
		}
	}
	if (best < 0)
		return 0;
	out_rgb[0] = tbl->flares[best].rgb[0];
	out_rgb[1] = tbl->flares[best].rgb[1];
	out_rgb[2] = tbl->flares[best].rgb[2];
	return 1;
}

int KP_EntColor_MatchWeather (const kp_entcolor_table_t *tbl, const float origin[3], float out_rgb[3])
{
	int		i, best = -1;
	float	best_dz = 1e30f;

	if (!tbl || !tbl->num_weather || !origin || !out_rgb)
		return 0;

	for (i = 0; i < tbl->num_weather; i++)
	{
		const kp_ec_weather_t *wt = &tbl->weather[i];
		float dz;

		if (!wt->has_bounds)
			continue;
		if (origin[0] < wt->mins[0] - 4.0f || origin[0] > wt->maxs[0] + 4.0f)
			continue;
		if (origin[1] < wt->mins[1] - 4.0f || origin[1] > wt->maxs[1] + 4.0f)
			continue;
		if (origin[2] > wt->maxs[2] + 16.0f)
			continue;

		dz = wt->maxs[2] - origin[2];
		if (dz < 0.0f)
			dz = -dz;
		if (dz < best_dz)
		{
			best_dz = dz;
			best = i;
		}
	}
	if (best < 0)
		return 0;
	out_rgb[0] = tbl->weather[best].rgb[0];
	out_rgb[1] = tbl->weather[best].rgb[1];
	out_rgb[2] = tbl->weather[best].rgb[2];
	return 1;
}
