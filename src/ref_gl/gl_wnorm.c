/*
Copyright (C) 2026 The KPX contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.
*/

/*
 * gl_wnorm.c: World BSP normal-map and water-ripple normal subsystem.
 *
 * Loads OpenGL (+Y up) tangent-space normal maps referenced by world texture
 * .tga.props files, extracts static BSP entity lights + bright SURF_LIGHT
 * emissive clusters, assigns unobstructed per-surface lights, feeds active
 * light uniforms to gl_rworld.c's PROPS_NORMAL shader, and renders animated
 * dual-layer rippled water on plain BSP SURF_WARP surfaces.
 */
#define R_LOG_AREA	LA_MAP
#include "gl_local.h"
#include "gl_rmodel.h"
#include "gl_glstate.h"
#include "gl_core.h"
#include "gl_prof.h"
#include "gl_flashlight.h"
#include "gl_wnorm.h"

#include <math.h>
#include <ctype.h>

cvar_t	*r_world_normals;

#define WN_TEX_UNIT_NORMAL		8
#define WN_TEX_UNIT_ENV			5
#define WN_SUNK_TOL				24.0f
#define WN_MAX_SURF_CLUSTERS	96
#define WN_CLUSTER_RADIUS		96.0f
#define WN_WATER_MAX_DLIGHTS	4

typedef struct
{
	float	frame[9];					/* T[3], B[3], N0[3] in submodel/world space */
	short	lights[WN_WATER_LIGHTS];	/* indices into wn_map.lights[], -1 = none */
} wn_water_surf_t;

typedef struct
{
	model_t			*model;
	const void		*surfaces;
	int				num_surfaces;
	int				num_normal_surfs;
	int				num_water_surfs;

	wn_light_t		lights[WN_MAX_MAP_LIGHTS];
	int				num_lights;
	int				num_entity_lights;
	int				num_surf_lights;

	short			*surf_lights;		/* [num_surfaces * WN_SURF_LIGHTS] */
	int				*water_slot;		/* [num_surfaces], -1 = not rippled water */
	wn_water_surf_t	*water_surfs;		/* [num_water_surfs] */

	/* Sticky per-map light palette state to prevent per-frame wl_sshadow re-uploads */
	int				sticky_palette[WN_FRAME_LIGHTS];
	signed char		sticky_map_to_slot[WN_MAX_MAP_LIGHTS];
	int				sticky_last_frame[WN_FRAME_LIGHTS];
	int				sticky_count;
	int				sticky_init;
} wn_map_t;

static wn_map_t	wn_map;

/* ---- Water ripple shader state ---- */
static glprog_t			wn_wprog;
static int				wn_wprog_built;
static int				wn_wprog_ok;
static int				wn_wu_tex, wn_wu_nrm, wn_wu_envtex;
static int				wn_wu_color, wn_wu_flow, wn_wu_ripple, wn_wu_rtile;
static int				wn_wu_spec, wn_wu_env, wn_wu_eye, wn_wu_fogon;
static int				wn_wu_tan, wn_wu_bit, wn_wu_nrmg, wn_wu_xform;
static int				wn_wu_lpos, wn_wu_lcol, wn_wu_ldir, wn_wu_loff;
static int				wn_wu_dlpos, wn_wu_dlcol;
static fl_uniforms_t	wn_wfl;

/* ============================================================================
 * Normal-map upload & caching (per texinfo)
 * ============================================================================ */

static unsigned long long WN_Fnv1a64Lower (const char *s)
{
	unsigned long long	h = 14695981039346656037ull;

	while (*s)
	{
		unsigned char c = (unsigned char)tolower ((unsigned char)*s++);
		h = (h ^ (unsigned long long)c) * 1099511628211ull;
	}
	return h;
}

void WN_LoadTexinfoNormal (const char *texlabel, rm_wmat_t *w, int surf_flags)
{
	int					is_water = (surf_flags & SURF_WARP) != 0;
	int					kind = is_water ? PBR_IMG_WATERN : PBR_IMG_RELIEF;
	char				key[MAX_QPATH], msg[256];
	const char			*reason = NULL;
	unsigned long long	hsh;
	image_t				*img;
	byte				*px;
	int					pw = 0, ph = 0, i, k, cap;
	double				sum[3] = { 0.0, 0.0, 0.0 };

	if (!w || !w->normal_path[0])
		return;

	w->normal_image = NULL;
	w->normal_mean[0] = 0.0f;
	w->normal_mean[1] = 0.0f;
	w->normal_mean[2] = 1.0f;

	hsh = WN_Fnv1a64Lower (w->normal_path);
	if (is_water)
	{
		Com_sprintf (key, sizeof (key), "*wnw_%08x%08x",
			(unsigned)(hsh >> 32), (unsigned)hsh);
	}
	else
	{
		int s1000 = (int)(w->normal_scale * 1000.0f + 0.5f);
		if (s1000 < 0)
			s1000 = 0;
		Com_sprintf (key, sizeof (key), "*wnr_%08x%08x_%d",
			(unsigned)(hsh >> 32), (unsigned)hsh, s1000);
	}

	img = GL_FindPbr (key, kind);
	if (img)
	{
		w->normal_image = img;
		if (!is_water)
		{
			w->normal_mean[0] = img->pbr_mean[0];
			w->normal_mean[1] = img->pbr_mean[1];
			w->normal_mean[2] = img->pbr_mean[2];
		}
		return;
	}

	px = GL_DecodePath (w->normal_path, &pw, &ph, &reason);
	if (!px || pw <= 0 || ph <= 0)
	{
		free (px);
		R_Printf (PRINT_ALL, "%s: normal texture %s: %s (drawn flat)\n",
			texlabel, w->normal_path, reason ? reason : "does not decode");
		w->differs &= ~RMW_D_NORMAL;
		return;
	}

	if (RM_NormalMapCheck (px, pw, ph, msg, sizeof (msg)))
	{
		free (px);
		R_Printf (PRINT_ALL, "%s: normal texture %s: %s (drawn flat)\n",
			texlabel, w->normal_path, msg);
		w->differs &= ~RMW_D_NORMAL;
		return;
	}
	if (!is_water && RM_NormalMapGreen (px, pw, ph, msg, sizeof (msg)))
	{
		free (px);
		R_Printf (PRINT_ALL, "%s: normal texture %s: %s (drawn flat)\n",
			texlabel, w->normal_path, msg);
		w->differs &= ~RMW_D_NORMAL;
		return;
	}

	if (!is_water)
	{
		cvar_t	*cv_cap = ri.Cvar_Get ("r_overlay_reliefmax", "2048", 0);

		/* Bake normal_scale into level-0 vectors in place so PBR_IMG_RELIEF linear mips stay exact */
		if (w->normal_scale != 1.0f)
		{
			float sc = w->normal_scale;
			for (i = 0; i < pw * ph; i++)
			{
				float x = (px[i * 4 + 0] / 255.0f * 2.0f - 1.0f) * sc;
				float y = (px[i * 4 + 1] / 255.0f * 2.0f - 1.0f) * sc;
				float z = (px[i * 4 + 2] / 255.0f * 2.0f - 1.0f);
				float l = sqrtf (x * x + y * y + z * z);
				float v[3];

				if (l < 1e-6f)
				{
					x = 0.0f; y = 0.0f; z = 1.0f; l = 1.0f;
				}
				v[0] = x / l;
				v[1] = y / l;
				v[2] = z / l;
				for (k = 0; k < 3; k++)
				{
					int b = (int)((v[k] * 0.5f + 0.5f) * 255.0f + 0.5f);
					px[i * 4 + k] = (byte)(b < 0 ? 0 : (b > 255 ? 255 : b));
				}
			}
		}

		cap = cv_cap ? (int)cv_cap->value : 2048;
		if (cap < 16) cap = 16;
		if (cap > 4096) cap = 4096;
		while (pw > cap || ph > cap)
		{
			int nw = pw > 1 ? pw >> 1 : 1;
			int nh = ph > 1 ? ph >> 1 : 1;
			int x, y;

			for (y = 0; y < nh; y++)
			{
				for (x = 0; x < nw; x++)
				{
					int x0 = x * 2, y0 = y * 2;
					int x1 = x0 + 1 < pw ? x0 + 1 : x0;
					int y1 = y0 + 1 < ph ? y0 + 1 : y0;
					int d = ((y & 1) << 1) | (x & 1);

					for (k = 0; k < 3; k++)
					{
						px[(y * nw + x) * 4 + k] = (byte)((
							px[(y0 * pw + x0) * 4 + k] +
							px[(y0 * pw + x1) * 4 + k] +
							px[(y1 * pw + x0) * 4 + k] +
							px[(y1 * pw + x1) * 4 + k] + d) >> 2);
					}
				}
			}
			pw = nw;
			ph = nh;
		}

		for (i = 0; i < pw * ph; i++)
		{
			for (k = 0; k < 3; k++)
				sum[k] += (double)((float)(px[i * 4 + k] / 255.0f) * 2.0f - 1.0f);
			px[i * 4 + 3] = 255;
		}
		for (k = 0; k < 3; k++)
			w->normal_mean[k] = (float)(sum[k] / ((double)pw * (double)ph));
	}

	img = GL_LoadPbr (key, px, pw, ph, kind, NULL);
	free (px);
	if (!img)
	{
		R_Printf (PRINT_ALL, "%s: normal texture %s: upload failed (drawn flat)\n",
			texlabel, w->normal_path);
		w->differs &= ~RMW_D_NORMAL;
		return;
	}

	img->pbr_mean[0] = w->normal_mean[0];
	img->pbr_mean[1] = w->normal_mean[1];
	img->pbr_mean[2] = w->normal_mean[2];
	w->normal_image = img;

	R_Printf (PRINT_DEVELOPER, "world normals: %s -> %s (%dx%d, %s)\n",
		texlabel, w->normal_path, img->upload_width, img->upload_height,
		is_water ? "water ripples" : "relief");
}

/* ============================================================================
 * BSP visibility callbacks & SURF_LIGHT emissive face clustering
 * ============================================================================ */

static int wn_bsp_ray_vis (void *ctx, const float p0[3], const float p1[3], float sunk_tol)
{
	model_t	*mod = (model_t *)ctx;
	float	f, d[3], len;

	if (!mod || !mod->nodes || !mod->submodels)
		return 1;
	f = OVL_SolidFrac (mod, p0, p1);
	if (f > 1.0f)
		return 1;
	d[0] = p1[0] - p0[0];
	d[1] = p1[1] - p0[1];
	d[2] = p1[2] - p0[2];
	len = sqrtf (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
	return ((1.0f - f) * len < sunk_tol) ? 1 : 0;
}

static float wn_ray_last_empty (const mnode_t *node, const float p1[3], const float p2[3],
	float f1, float f2, const mleaf_t **last_empty)
{
	float	d1, d2, frac, mid[3], fm, f;
	int		side, k;

	if (node->contents != -1)
	{
		if (node->contents & CONTENTS_SOLID)
			return f1;
		*last_empty = (const mleaf_t *)node;
		return 2.0f;
	}
	d1 = DotProduct (p1, node->plane->normal) - node->plane->dist;
	d2 = DotProduct (p2, node->plane->normal) - node->plane->dist;
	if (d1 >= 0.0f && d2 >= 0.0f)
		return wn_ray_last_empty (node->children[0], p1, p2, f1, f2, last_empty);
	if (d1 < 0.0f && d2 < 0.0f)
		return wn_ray_last_empty (node->children[1], p1, p2, f1, f2, last_empty);
	frac = d1 / (d1 - d2);
	for (k = 0; k < 3; k++)
		mid[k] = p1[k] + frac * (p2[k] - p1[k]);
	fm = f1 + frac * (f2 - f1);
	side = d1 < 0.0f;
	f = wn_ray_last_empty (node->children[side], p1, mid, f1, fm, last_empty);
	if (f <= 1.0f)
		return f;
	return wn_ray_last_empty (node->children[!side], mid, p2, fm, f2, last_empty);
}

static int wn_bsp_sky_vis (void *ctx, const float p0[3], const float to_sky_dir[3])
{
	model_t			*mod = (model_t *)ctx;
	const mleaf_t	*last_empty = NULL;
	float			p1[3], hit[3], f;
	int				i;

	if (!mod || !mod->nodes || !mod->submodels)
		return 1;
	p1[0] = p0[0] + to_sky_dir[0] * 16384.0f;
	p1[1] = p0[1] + to_sky_dir[1] * 16384.0f;
	p1[2] = p0[2] + to_sky_dir[2] * 16384.0f;

	f = wn_ray_last_empty (mod->nodes + mod->submodels[0].headnode, p0, p1, 0.0f, 1.0f, &last_empty);
	if (f > 1.0f)
		return 1;
	if (!last_empty || last_empty->nummarksurfaces <= 0)
		return 0;

	hit[0] = p0[0] + (p1[0] - p0[0]) * f;
	hit[1] = p0[1] + (p1[1] - p0[1]) * f;
	hit[2] = p0[2] + (p1[2] - p0[2]) * f;

	for (i = 0; i < last_empty->nummarksurfaces; i++)
	{
		const msurface_t *s = last_empty->firstmarksurface[i];
		float dist;

		if (!s || !s->texinfo || !(s->texinfo->flags & SURF_SKY) || !s->plane)
			continue;
		dist = fabsf (DotProduct (hit, s->plane->normal) - s->plane->dist);
		if (dist < 12.0f)
			return 1;
	}
	return 0;
}

typedef struct
{
	float	pos_sum[3];
	float	nrm_sum[3];
	float	col_sum[3];
	float	weight_sum;
	float	area_sum;
	float	value_wsum;
	int		style;
} wn_surf_cluster_t;

static int wn_extract_surface_lights (model_t *mod, wn_light_t *out, int start_count, int max_out)
{
	wn_surf_cluster_t	clusters[WN_MAX_SURF_CLUSTERS];
	int					nclusters = 0, i, j, k;
	int					count = start_count;

	if (!mod || !mod->surfaces || count >= max_out)
		return count;

	for (i = 0; i < mod->numsurfaces; i++)
	{
		const msurface_t	*s = &mod->surfaces[i];
		const mtexinfo_t	*ti = s->texinfo;
		const glpoly_t		*p = s->polys;
		float				nrm[3], cent[3] = { 0, 0, 0 }, area = 0.0f;
		float				col[3] = { 1.0f, 0.98f, 0.94f };
		float				val, wt;
		int					best = -1, style = 0;

		if (!ti || !p || p->numverts < 3 || !s->plane)
			continue;
		if (!(ti->flags & SURF_LIGHT))
			continue;
		if (ti->flags & (SURF_SKY | SURF_NODRAW))
			continue;
		if (ti->value < 40)
			continue;

		VectorCopy (s->plane->normal, nrm);
		if (s->flags & SURF_PLANEBACK)
			VectorNegate (nrm, nrm);

		for (j = 0; j < p->numverts; j++)
		{
			cent[0] += p->verts[j][0];
			cent[1] += p->verts[j][1];
			cent[2] += p->verts[j][2];
		}
		cent[0] /= (float)p->numverts;
		cent[1] /= (float)p->numverts;
		cent[2] /= (float)p->numverts;

		for (j = 1; j < p->numverts - 1; j++)
		{
			vec3_t e1, e2, cr;
			VectorSubtract (p->verts[j], p->verts[0], e1);
			VectorSubtract (p->verts[j + 1], p->verts[0], e2);
			CrossProduct (e1, e2, cr);
			area += 0.5f * VectorLength (cr);
		}
		if (area < 4.0f)
			continue;

		/* Pick emission tint from .tga.props rgb if set, else from lightmap sample hue */
		if (ti->wmat && (ti->wmat->differs & RMW_D_RGB))
		{
			col[0] = ti->wmat->rgb[0];
			col[1] = ti->wmat->rgb[1];
			col[2] = ti->wmat->rgb[2];
		}
		else if (s->samples && s->styles[0] != 255)
		{
			int smax = (s->extents[0] >> 4) + 1;
			int tmax = (s->extents[1] >> 4) + 1;
			const byte *mid = s->samples + ((tmax >> 1) * smax + (smax >> 1)) * 3;
			float mx = (float)(mid[0] > mid[1] ? mid[0] : mid[1]);
			if ((float)mid[2] > mx) mx = (float)mid[2];
			if (mx > 12.0f)
			{
				col[0] = (float)mid[0] / mx;
				col[1] = (float)mid[1] / mx;
				col[2] = (float)mid[2] / mx;
			}
		}
		if (s->styles[0] != 255)
			style = s->styles[0];

		val = (float)ti->value;
		wt = val * sqrtf (area);

		for (j = 0; j < nclusters; j++)
		{
			float cx = clusters[j].pos_sum[0] / clusters[j].weight_sum;
			float cy = clusters[j].pos_sum[1] / clusters[j].weight_sum;
			float cz = clusters[j].pos_sum[2] / clusters[j].weight_sum;
			float dx = cent[0] - cx, dy = cent[1] - cy, dz = cent[2] - cz;
			float d2 = dx * dx + dy * dy + dz * dz;
			float nl = sqrtf (clusters[j].nrm_sum[0] * clusters[j].nrm_sum[0] +
				clusters[j].nrm_sum[1] * clusters[j].nrm_sum[1] +
				clusters[j].nrm_sum[2] * clusters[j].nrm_sum[2]);
			float nd = (nl > 1e-6f) ? ((clusters[j].nrm_sum[0] * nrm[0] +
				clusters[j].nrm_sum[1] * nrm[1] +
				clusters[j].nrm_sum[2] * nrm[2]) / nl) : 1.0f;

			if (clusters[j].style == style && d2 <= WN_CLUSTER_RADIUS * WN_CLUSTER_RADIUS && nd > 0.5f)
			{
				best = j;
				break;
			}
		}

		if (best < 0)
		{
			if (nclusters >= WN_MAX_SURF_CLUSTERS)
				continue;
			best = nclusters++;
			memset (&clusters[best], 0, sizeof (clusters[best]));
			clusters[best].style = style;
		}

		for (k = 0; k < 3; k++)
		{
			clusters[best].pos_sum[k] += cent[k] * wt;
			clusters[best].nrm_sum[k] += nrm[k] * area;
			clusters[best].col_sum[k] += col[k] * wt;
		}
		clusters[best].weight_sum += wt;
		clusters[best].area_sum += area;
		clusters[best].value_wsum += val * area;
	}

	for (i = 0; i < nclusters && count < max_out; i++)
	{
		wn_surf_cluster_t	*cl = &clusters[i];
		wn_light_t			*l = &out[count];
		float				nrm[3], col[3], nl, avg_val, area_scale, eff_i, rng, flux;

		if (cl->weight_sum <= 1e-6f || cl->area_sum <= 1e-6f)
			continue;

		nrm[0] = cl->nrm_sum[0];
		nrm[1] = cl->nrm_sum[1];
		nrm[2] = cl->nrm_sum[2];
		nl = sqrtf (nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
		if (nl > 1e-6f)
		{
			nrm[0] /= nl; nrm[1] /= nl; nrm[2] /= nl;
		}
		else
		{
			nrm[0] = 0.0f; nrm[1] = 0.0f; nrm[2] = 1.0f;
		}

		for (k = 0; k < 3; k++)
			col[k] = cl->col_sum[k] / cl->weight_sum;

		avg_val = cl->value_wsum / cl->area_sum;
		area_scale = sqrtf (cl->area_sum) / 64.0f;
		if (area_scale < 0.35f) area_scale = 0.35f;
		if (area_scale > 3.5f) area_scale = 3.5f;
		eff_i = avg_val * area_scale;
		if (eff_i > 2500.0f) eff_i = 2500.0f;

		rng = eff_i * 1.4f;
		if (rng < 192.0f) rng = 192.0f;
		if (rng > 2048.0f) rng = 2048.0f;

		flux = eff_i * 28.0f;

		memset (l, 0, sizeof (*l));
		l->kind = WN_LIGHT_POINT;
		for (k = 0; k < 3; k++)
		{
			/* Offset 4 units off the emissive face so the light isn't trapped in solid */
			l->pos[k] = (cl->pos_sum[k] / cl->weight_sum) + nrm[k] * 4.0f;
			l->rad[k] = col[k] * flux;
		}
		l->range = rng;
		l->style = cl->style;
		count++;
	}

	return count;
}

/* ============================================================================
 * Per-map build, query, and lifecycle
 * ============================================================================ */

static void WN_ClearMap (void)
{
	free (wn_map.surf_lights);
	free (wn_map.water_slot);
	free (wn_map.water_surfs);
	memset (&wn_map, 0, sizeof (wn_map));
}

void WN_BuildMap (model_t *mod, const char *ent_text, size_t ent_len)
{
	int		i, j, k, sub, nwater = 0, nnorm = 0, any_normal = 0;
	int		*surf_sub = NULL;

	WN_ClearMap ();
	if (!mod || !mod->texinfo || !mod->surfaces || mod->numsurfaces <= 0)
		return;

	for (i = 0; i < mod->numtexinfo; i++)
	{
		if (mod->texinfo[i].wmat && mod->texinfo[i].wmat->normal_image)
		{
			any_normal = 1;
			break;
		}
	}
	if (!any_normal)
		return;		/* stock map: zero work, zero allocations */

	wn_map.model = mod;
	wn_map.surfaces = mod->surfaces;
	wn_map.num_surfaces = mod->numsurfaces;

	wn_map.num_entity_lights = WN_ParseEntityLights (ent_text, ent_len, wn_map.lights, WN_MAX_MAP_LIGHTS);
	wn_map.num_lights = wn_extract_surface_lights (mod, wn_map.lights, wn_map.num_entity_lights, WN_MAX_MAP_LIGHTS);
	wn_map.num_surf_lights = wn_map.num_lights - wn_map.num_entity_lights;

	/* Count normal-mapped walls and rippled water faces */
	for (i = 0; i < mod->numsurfaces; i++)
	{
		const msurface_t *s = &mod->surfaces[i];
		if (!s->texinfo || !s->texinfo->wmat || !s->texinfo->wmat->normal_image || !s->polys)
			continue;
		if (s->flags & SURF_DRAWTURB)
			nwater++;
		else
			nnorm++;
	}
	wn_map.num_normal_surfs = nnorm;
	wn_map.num_water_surfs = nwater;

	if (nnorm > 0)
	{
		wn_map.surf_lights = (short *)R_Malloc ((size_t)mod->numsurfaces * WN_SURF_LIGHTS * sizeof (short), "WN_SurfLights");
		for (i = 0; i < mod->numsurfaces * WN_SURF_LIGHTS; i++)
			wn_map.surf_lights[i] = -1;
	}
	if (nwater > 0)
	{
		wn_map.water_slot = (int *)R_Malloc ((size_t)mod->numsurfaces * sizeof (int), "WN_WaterSlot");
		for (i = 0; i < mod->numsurfaces; i++)
			wn_map.water_slot[i] = -1;
		wn_map.water_surfs = (wn_water_surf_t *)R_Calloc ((size_t)nwater, sizeof (wn_water_surf_t), "WN_WaterSurfs");
	}

	/* Map each surface to its submodel so bmodels get origin-adjusted light picking without solid-frame occlusion */
	surf_sub = (int *)R_Calloc ((size_t)mod->numsurfaces, sizeof (int), "WN_SurfSub");
	if (mod->submodels && mod->numsubmodels > 1)
	{
		for (sub = 1; sub < mod->numsubmodels; sub++)
		{
			int f0 = mod->submodels[sub].firstface;
			int fn = mod->submodels[sub].numfaces;
			for (i = 0; i < fn; i++)
			{
				if (f0 + i >= 0 && f0 + i < mod->numsurfaces)
					surf_sub[f0 + i] = sub;
			}
		}
	}

	/* Assign static lights and water tangent frames */
	{
		int wcursor = 0;

		for (i = 0; i < mod->numsurfaces; i++)
		{
			const msurface_t	*s = &mod->surfaces[i];
			const rm_wmat_t		*wm;
			float				sub_org[3] = { 0.0f, 0.0f, 0.0f };
			int					sidx_sub = surf_sub[i];

			if (!s->texinfo || !s->texinfo->wmat || !s->texinfo->wmat->normal_image || !s->polys || !s->plane)
				continue;
			wm = s->texinfo->wmat;
			(void)wm;

			if (sidx_sub > 0 && mod->submodels && sidx_sub < mod->numsubmodels)
			{
				sub_org[0] = mod->submodels[sidx_sub].origin[0];
				sub_org[1] = mod->submodels[sidx_sub].origin[1];
				sub_org[2] = mod->submodels[sidx_sub].origin[2];
			}

			if (s->flags & SURF_DRAWTURB)
			{
				wn_water_surf_t	*ws = &wn_map.water_surfs[wcursor];
				float			nrm[3], tanv[3], bitv[3];
				float			sample_pts[32 * 3];
				float			cent[3] = { 0.0f, 0.0f, 0.0f };
				int				nsamp = 0, total_v = 0;
				const glpoly_t	*p;

				wn_map.water_slot[i] = wcursor++;
				WN_ComputeFaceFrame (s->plane->normal, (s->flags & SURF_PLANEBACK) != 0,
					s->texinfo->vecs[0], s->texinfo->vecs[1], nrm, tanv, bitv, NULL);
				for (k = 0; k < 3; k++)
				{
					ws->frame[0 + k] = tanv[k];
					ws->frame[3 + k] = bitv[k];
					ws->frame[6 + k] = nrm[k];
				}
				for (p = s->polys; p; p = p->next)
				{
					for (j = 0; j < p->numverts; j++)
					{
						float vx = p->verts[j][0] + sub_org[0];
						float vy = p->verts[j][1] + sub_org[1];
						float vz = p->verts[j][2] + sub_org[2];
						cent[0] += vx; cent[1] += vy; cent[2] += vz;
						total_v++;
						if (nsamp < 32)
						{
							sample_pts[nsamp * 3 + 0] = vx;
							sample_pts[nsamp * 3 + 1] = vy;
							sample_pts[nsamp * 3 + 2] = vz;
							nsamp++;
						}
					}
				}
				if (total_v > 0)
				{
					cent[0] /= (float)total_v;
					cent[1] /= (float)total_v;
					cent[2] /= (float)total_v;
				}
				WN_SelectSurfaceLights (cent, nrm, sample_pts, nsamp, 3,
					wn_map.lights, wn_map.num_lights,
					sidx_sub == 0 ? wn_bsp_ray_vis : NULL, wn_bsp_sky_vis, mod,
					WN_WATER_LIGHTS, ws->lights);
			}
			else if (wn_map.surf_lights)
			{
				const glpoly_t	*p = s->polys;
				float			nrm[3], cent[3] = { 0.0f, 0.0f, 0.0f };
				float			sample_pts[32 * 3];
				int				nsamp = 0;

				VectorCopy (s->plane->normal, nrm);
				if (s->flags & SURF_PLANEBACK)
					VectorNegate (nrm, nrm);
				if (p->numverts > 0)
				{
					for (j = 0; j < p->numverts; j++)
					{
						float vx = p->verts[j][0] + sub_org[0];
						float vy = p->verts[j][1] + sub_org[1];
						float vz = p->verts[j][2] + sub_org[2];
						cent[0] += vx; cent[1] += vy; cent[2] += vz;
						if (nsamp < 32)
						{
							sample_pts[nsamp * 3 + 0] = vx;
							sample_pts[nsamp * 3 + 1] = vy;
							sample_pts[nsamp * 3 + 2] = vz;
							nsamp++;
						}
					}
					cent[0] /= (float)p->numverts;
					cent[1] /= (float)p->numverts;
					cent[2] /= (float)p->numverts;
				}
				WN_SelectSurfaceLights (cent, nrm, sample_pts, nsamp, 3,
					wn_map.lights, wn_map.num_lights,
					sidx_sub == 0 ? wn_bsp_ray_vis : NULL, wn_bsp_sky_vis, mod,
					WN_SURF_LIGHTS, wn_map.surf_lights + (size_t)i * WN_SURF_LIGHTS);
			}
		}
	}

	free (surf_sub);

	R_Printf (PRINT_DEVELOPER, "world normals: %s: %d lights (%d entity, %d surface), %d normal surfaces, %d rippled water surfaces\n",
		mod->name, wn_map.num_lights, wn_map.num_entity_lights, wn_map.num_surf_lights,
		wn_map.num_normal_surfs, wn_map.num_water_surfs);
}

void WN_FreeModel (model_t *mod)
{
	if (mod && mod->surfaces && mod->surfaces == wn_map.surfaces)
		WN_ClearMap ();
}

void WN_Shutdown (void)
{
	WN_ClearMap ();
	GLP_Free (&wn_wprog);
	memset (&wn_wprog, 0, sizeof (wn_wprog));
	wn_wprog_built = 0;
	wn_wprog_ok = 0;
}

qboolean WN_Enabled (void)
{
	if (r_world_normals && !r_world_normals->value)
		return false;
	return true;
}

qboolean WN_MapHasNormals (const model_t *mod)
{
	if (!mod || !wn_map.surfaces || mod->surfaces != wn_map.surfaces)
		return false;
	return (wn_map.num_normal_surfs > 0 || wn_map.num_water_surfs > 0) ? true : false;
}

const short *WN_SurfaceLights (int surf_idx)
{
	if (!wn_map.surf_lights || surf_idx < 0 || surf_idx >= wn_map.num_surfaces)
		return NULL;
	return wn_map.surf_lights + (size_t)surf_idx * WN_SURF_LIGHTS;
}

int WN_MapLightCount (void)
{
	return wn_map.num_lights;
}

static void WN_InitStickyPalette (void)
{
	int i;

	for (i = 0; i < WN_FRAME_LIGHTS; i++)
	{
		wn_map.sticky_palette[i] = -1;
		wn_map.sticky_last_frame[i] = -1;
	}
	memset (wn_map.sticky_map_to_slot, -1, sizeof(wn_map.sticky_map_to_slot));
	wn_map.sticky_count = 0;
	wn_map.sticky_init = 1;
}

int WN_BuildStableLightPalette (const short *const *surf_light_ptrs, const unsigned int *surf_weights,
	int num_visible_surfs, int lights_per_surf, int total_map_lights, int is_entity,
	int *out_palette, int max_palette, signed char *out_map_to_slot)
{
	unsigned long long	scores[WN_MAX_MAP_LIGHTS];
	int					missing[WN_MAX_MAP_LIGHTS];
	int					n_missing = 0, s, k, i;

	if (!out_palette || !out_map_to_slot || max_palette <= 0 || total_map_lights <= 0)
		return 0;
	if (total_map_lights > WN_MAX_MAP_LIGHTS)
		total_map_lights = WN_MAX_MAP_LIGHTS;
	if (max_palette > WN_FRAME_LIGHTS)
		max_palette = WN_FRAME_LIGHTS;

	if (!wn_map.sticky_init)
		WN_InitStickyPalette ();

	/* Fast path: when the whole map has <= max_palette lights, pin light id -> slot id permanently (zero churn ever) */
	if (total_map_lights <= max_palette)
	{
		for (i = 0; i < total_map_lights; i++)
		{
			wn_map.sticky_palette[i] = i;
			wn_map.sticky_map_to_slot[i] = (signed char)i;
			wn_map.sticky_last_frame[i] = r_framecount;
			out_palette[i] = i;
			out_map_to_slot[i] = (signed char)i;
		}
		wn_map.sticky_count = total_map_lights;
		return total_map_lights;
	}

	memset (scores, 0, (size_t)total_map_lights * sizeof(scores[0]));
	if (surf_light_ptrs && num_visible_surfs > 0 && lights_per_surf > 0)
	{
		for (s = 0; s < num_visible_surfs; s++)
		{
			const short *sl = surf_light_ptrs[s];
			unsigned long long w = (surf_weights && surf_weights[s] > 0) ? (unsigned long long)surf_weights[s] : 1ull;
			if (!sl)
				continue;
			for (k = 0; k < lights_per_surf; k++)
			{
				int lid = (int)sl[k];
				if (lid < 0 || lid >= total_map_lights)
					continue;
				scores[lid] += w * (unsigned long long)(lights_per_surf - k);
			}
		}
	}

	/* Keep every already-slotted light that is still active in its exact existing slot */
	for (i = 0; i < wn_map.sticky_count; i++)
	{
		int lid = wn_map.sticky_palette[i];
		if (lid >= 0 && lid < total_map_lights && scores[lid] > 0)
			wn_map.sticky_last_frame[i] = r_framecount;
	}

	/* Collect needed lights not currently in the sticky palette */
	for (i = 0; i < total_map_lights; i++)
	{
		if (scores[i] > 0 && wn_map.sticky_map_to_slot[i] < 0)
			missing[n_missing++] = i;
	}

	/* Sort missing lights descending by score so highest-priority lights claim slots first */
	for (i = 0; i < n_missing; i++)
	{
		int best = i, j;
		for (j = i + 1; j < n_missing; j++)
		{
			int bi = missing[best], cj = missing[j];
			if (scores[cj] > scores[bi] || (scores[cj] == scores[bi] && cj < bi))
				best = j;
		}
		if (best != i)
		{
			int tmp = missing[i];
			missing[i] = missing[best];
			missing[best] = tmp;
		}
	}

	for (i = 0; i < n_missing; i++)
	{
		int new_lid = missing[i];
		int slot = -1;

		if (wn_map.sticky_count < max_palette)
		{
			slot = wn_map.sticky_count++;
		}
		else
		{
			/* Prefer evicting an unused slot (oldest last_frame first); during entity flushes never evict world lights from this frame */
			int j, oldest_unused = -1;
			for (j = 0; j < max_palette; j++)
			{
				int old_lid = wn_map.sticky_palette[j];
				if (is_entity && wn_map.sticky_last_frame[j] == r_framecount)
					continue;
				if (old_lid < 0 || old_lid >= total_map_lights || scores[old_lid] == 0)
				{
					if (oldest_unused < 0 || wn_map.sticky_last_frame[j] < wn_map.sticky_last_frame[oldest_unused])
						oldest_unused = j;
				}
			}
			if (oldest_unused >= 0)
			{
				slot = oldest_unused;
			}
			else if (!is_entity)
			{
				/* All slots active this frame: replace lowest-scoring slot only with 2x hysteresis to prevent jitter thrash */
				int lowest = -1;
				for (j = 0; j < max_palette; j++)
				{
					int old_lid = wn_map.sticky_palette[j];
					if (lowest < 0 || scores[old_lid] < scores[wn_map.sticky_palette[lowest]])
						lowest = j;
				}
				if (lowest >= 0 && scores[new_lid] > scores[wn_map.sticky_palette[lowest]] * 2ull)
					slot = lowest;
			}
		}

		if (slot >= 0)
		{
			int old_lid = wn_map.sticky_palette[slot];
			if (old_lid >= 0 && old_lid < total_map_lights)
				wn_map.sticky_map_to_slot[old_lid] = -1;
			wn_map.sticky_palette[slot] = new_lid;
			wn_map.sticky_map_to_slot[new_lid] = (signed char)slot;
			wn_map.sticky_last_frame[slot] = r_framecount;
		}
	}

	memcpy (out_palette, wn_map.sticky_palette, (size_t)wn_map.sticky_count * sizeof(int));
	memcpy (out_map_to_slot, wn_map.sticky_map_to_slot, (size_t)total_map_lights);
	return wn_map.sticky_count;
}

qboolean WN_ResolveSurfaceSlots (const short *sl, int *out_palette, int *out_count, byte out_sidx[4])
{
	int total = wn_map.num_lights;
	int k, out_n = 0;

	out_sidx[0] = out_sidx[1] = out_sidx[2] = out_sidx[3] = 255;
	if (!sl || total <= 0)
	{
		*out_count = 0;
		return false;
	}
	if (!wn_map.sticky_init)
		WN_InitStickyPalette ();
	if (total <= WN_FRAME_LIGHTS && wn_map.sticky_count < total)
	{
		int i;
		for (i = 0; i < total; i++)
		{
			wn_map.sticky_palette[i] = i;
			wn_map.sticky_map_to_slot[i] = (signed char)i;
			wn_map.sticky_last_frame[i] = r_framecount;
		}
		wn_map.sticky_count = total;
	}

	for (k = 0; k < WN_SURF_LIGHTS && out_n < 4; k++)
	{
		int lid = sl[k];
		if (lid < 0 || lid >= total)
			continue;
		if (wn_map.sticky_map_to_slot[lid] < 0)
		{
			if (wn_map.sticky_count < WN_FRAME_LIGHTS)
			{
				int slot = wn_map.sticky_count++;
				wn_map.sticky_palette[slot] = lid;
				wn_map.sticky_map_to_slot[lid] = (signed char)slot;
				wn_map.sticky_last_frame[slot] = r_framecount;
			}
			else
			{
				int j, victim = -1;
				for (j = 0; j < WN_FRAME_LIGHTS; j++)
				{
					if (wn_map.sticky_last_frame[j] != r_framecount
						&& (victim < 0 || wn_map.sticky_last_frame[j] < wn_map.sticky_last_frame[victim]))
						victim = j;
				}
				if (victim >= 0)
				{
					int old_lid = wn_map.sticky_palette[victim];
					if (old_lid >= 0 && old_lid < total)
						wn_map.sticky_map_to_slot[old_lid] = -1;
					wn_map.sticky_palette[victim] = lid;
					wn_map.sticky_map_to_slot[lid] = (signed char)victim;
					wn_map.sticky_last_frame[victim] = r_framecount;
				}
			}
		}
		if (wn_map.sticky_map_to_slot[lid] >= 0)
			out_sidx[out_n++] = (byte)wn_map.sticky_map_to_slot[lid];
	}

	memcpy (out_palette, wn_map.sticky_palette, (size_t)wn_map.sticky_count * sizeof(int));
	*out_count = wn_map.sticky_count;
	return true;
}

void WN_FillLightUniforms (const int *palette, int count, int max_slots,
	float *out_pos, float *out_col, float *out_dir, float *out_off)
{
	const lightstyle_t	*ls = r_newrefdef.lightstyles;
	int					i, n = count < max_slots ? count : max_slots;

	memset (out_pos, 0, (size_t)max_slots * 4 * sizeof (float));
	memset (out_col, 0, (size_t)max_slots * 4 * sizeof (float));
	memset (out_dir, 0, (size_t)max_slots * 4 * sizeof (float));
	memset (out_off, 0, (size_t)max_slots * sizeof (float));

	for (i = 0; i < n; i++)
	{
		int				idx = palette[i];
		const wn_light_t *l;
		float			sr = 1.0f, sg = 1.0f, sb = 1.0f;

		if (idx < 0 || idx >= wn_map.num_lights)
			continue;
		l = &wn_map.lights[idx];
		if (ls && l->style >= 0 && l->style < 256)
		{
			sr = ls[l->style].rgb[0];
			sg = ls[l->style].rgb[1];
			sb = ls[l->style].rgb[2];
		}
		out_pos[i * 4 + 0] = l->pos[0];
		out_pos[i * 4 + 1] = l->pos[1];
		out_pos[i * 4 + 2] = l->pos[2];
		out_pos[i * 4 + 3] = l->range;

		out_col[i * 4 + 0] = l->rad[0] * sr;
		out_col[i * 4 + 1] = l->rad[1] * sg;
		out_col[i * 4 + 2] = l->rad[2] * sb;
		out_col[i * 4 + 3] = (float)l->kind;

		out_dir[i * 4 + 0] = l->dir[0];
		out_dir[i * 4 + 1] = l->dir[1];
		out_dir[i * 4 + 2] = l->dir[2];
		out_dir[i * 4 + 3] = l->spot_scale;

		out_off[i] = l->spot_offset;
	}
}

/* ============================================================================
 * Plain BSP SURF_WARP animated water-ripple shader & draw
 * ============================================================================ */

static const char wn_water_vs[] =
	"uniform vec4 u_fl_xform[3];\n"
	"varying vec2 v_st;\n"
	"varying vec3 v_wpos;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.xy;\n"
	"\tvec4 wp = vec4 (gl_Vertex.xyz, 1.0);\n"
	"\tv_wpos = vec3 (dot (u_fl_xform[0], wp), dot (u_fl_xform[1], wp), dot (u_fl_xform[2], wp));\n"
	"\tfog_vertex (gl_ModelViewMatrix * gl_Vertex);\n"
	"}\n";

static const char wn_water_fs[] =
	"varying vec2 v_st;\n"
	"varying vec3 v_wpos;\n"
	"uniform sampler2D u_tex;\n"
	"uniform sampler2D u_nrm;\n"
	"uniform sampler2D u_envtex;\n"
	"uniform vec4 u_color;\n"			/* rgb tint, a base opacity */
	"uniform vec4 u_flow;\n"			/* x: scroll/64, y: time, z: unused, w: unused */
	"uniform vec4 u_ripple;\n"			/* xy: layer 0 UV scroll, zw: layer 1 UV scroll */
	"uniform vec4 u_rtile;\n"			/* x: tile0, y: tile1, z: normal_scale, w: alpha^2 */
	"uniform vec3 u_spec;\n"			/* relief specular RGB */
	"uniform vec4 u_env;\n"				/* x: env_strength, y: relief_direct*0.4, z: is_translucent, w: dlight_count */
	"uniform vec3 u_eye;\n"				/* world-space eye position */
	"uniform vec3 u_tan, u_bit, u_nrmg;\n"	/* world-space tangent frame */
	"uniform vec4 u_lpos[8];\n"			/* xyz pos, w range */
	"uniform vec4 u_lcol[8];\n"			/* rgb rad, w kind (1 point, 2 spot, 3 dir) */
	"uniform vec4 u_ldir[8];\n"			/* xyz dir, w spot_scale */
	"uniform float u_loff[8];\n"		/* spot_offset */
	"uniform vec4 u_dlpos[4];\n"		/* dynamic lights: xyz world pos, w intensity */
	"uniform vec4 u_dlcol[4];\n"		/* dynamic lights: rgb color, w unused */
	"const float F0 = 0.02;\n"
	"const float PI = 3.14159265;\n"
	"vec3 wn_dec (vec3 c)\n"
	"{\n"
	"\treturn mix (c / 12.92, pow ((c + 0.055) / 1.055, vec3 (2.4)), step (vec3 (0.04045), c));\n"
	"}\n"
	"vec3 wn_enc (vec3 x)\n"
	"{\n"
	"\tx = clamp (x, 0.0, 1.0);\n"
	"\treturn mix (x * 12.92, 1.055 * pow (x, vec3 (1.0 / 2.4)) - 0.055, step (vec3 (0.0031308), x));\n"
	"}\n"
	"void main ()\n"
	"{\n"
	"\tvec2 st = v_st + vec2 (0.0625) * sin (vec2 (v_st.t * 8.0, v_st.s * 8.0) + u_flow.y);\n"
	"\tst.s += u_flow.x;\n"
	"\tvec4 t = texture2D (u_tex, st);\n"
	"\tvec3 base = t.rgb * u_color.rgb;\n"
	/* Dual scrolling Toksvig-filtered ripple normal layers */
	"\tvec4 n1 = texture2D (u_nrm, v_st * u_rtile.x + u_ripple.xy);\n"
	"\tvec4 n2 = texture2D (u_nrm, v_st * u_rtile.y + u_ripple.zw);\n"
	"\tvec3 d1 = n1.xyz * 2.0 - 1.0, d2 = n2.xyz * 2.0 - 1.0;\n"
	"\tvec2 sl = 0.5 * u_rtile.z * (d1.xy / max (d1.z, 0.05) + d2.xy / max (d2.z, 0.05));\n"
	"\tvec3 N = normalize (u_nrmg + sl.x * u_tan + sl.y * u_bit);\n"
	"\tfloat l1 = max (n1.a, 0.05), l2 = max (n2.a, 0.05);\n"
	"\tfloat vtex = 0.25 * u_rtile.z * u_rtile.z * ((1.0 - l1) / l1 + (1.0 - l2) / l2);\n"
	"\tfloat a2 = clamp (u_rtile.w + vtex, 1e-4, 1.0);\n"
	"\tvec3 V = normalize (u_eye - v_wpos);\n"
	"\tvec3 gN = u_nrmg;\n"
	"\tvec3 sN = N;\n"
	"\tif (dot (gN, V) < 0.0)\n"
	"\t{\n"
	"\t\tgN = -gN;\n"
	"\t\tsN = -sN;\n"
	"\t}\n"
	"\tfloat NV = max (dot (sN, V), 1e-4);\n"
	"\tfloat Fg = F0 + (1.0 - F0) * pow (1.0 - clamp (dot (gN, V), 0.0, 1.0), 5.0);\n"
	/* Optional rippled environment reflection (hemisphere-folded Z avoids sphere-map pole underwater) */
	"\tif (u_env.x > 0.0)\n"
	"\t{\n"
	"\t\tvec3 er = reflect (-V, sN);\n"
	"\t\tfloat ez = abs (er.z) + 1.0;\n"
	"\t\tfloat em = 2.0 * sqrt (er.x * er.x + er.y * er.y + ez * ez);\n"
	"\t\tvec3 envc = texture2D (u_envtex, er.xy / max (em, 0.25) + 0.5).rgb;\n"
	"\t\tfloat ef = clamp (u_env.x * (0.35 + 0.65 * Fg), 0.0, 0.85);\n"
	"\t\tbase = mix (base, envc * u_color.rgb * 1.4, ef);\n"
	"\t}\n"
	/* Static BSP lights: GGX specular + subtle mean-preserving wave relief */
	"\tvec3 x = vec3 (0.0);\n"
	"\tvec3 rnum = vec3 (0.0), rden = vec3 (0.0);\n"
	"\tvec3 dN = sN - gN;\n"
	"\tfor (int j = 0; j < 8; j++)\n"
	"\t{\n"
	"\t\tfloat kind = u_lcol[j].w;\n"
	"\t\tif (kind < 0.5)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 L = -u_ldir[j].xyz;\n"
	"\t\tfloat att = 1.0;\n"
	"\t\tif (kind < 2.5)\n"
	"\t\t{\n"
	"\t\t\tvec3 d = u_lpos[j].xyz - v_wpos;\n"
	"\t\t\tfloat dd = max (dot (d, d), 1.0);\n"
	"\t\t\tL = d * inversesqrt (dd);\n"
	"\t\t\tatt = 1.0 / dd;\n"
	"\t\t\tif (u_lpos[j].w > 0.0)\n"
	"\t\t\t{\n"
	"\t\t\t\tfloat r = dd / (u_lpos[j].w * u_lpos[j].w);\n"
	"\t\t\t\tatt *= clamp (1.0 - r * r, 0.0, 1.0);\n"
	"\t\t\t}\n"
	"\t\t\tif (kind > 1.5)\n"
	"\t\t\t{\n"
	"\t\t\t\tfloat c = clamp (dot (u_ldir[j].xyz, -L) * u_ldir[j].w + u_loff[j], 0.0, 1.0);\n"
	"\t\t\t\tatt *= c * c;\n"
	"\t\t\t}\n"
	"\t\t}\n"
	"\t\tfloat c0 = dot (gN, L);\n"
	"\t\tif (c0 <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 E = u_lcol[j].rgb * att;\n"
	"\t\trnum += E * dot (dN, L);\n"
	"\t\trden += E * max (c0, 0.25);\n"
	"\t\tfloat NL = dot (sN, L);\n"
	"\t\tif (NL <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 H = normalize (L + V);\n"
	"\t\tfloat NH = clamp (dot (sN, H), 0.0, 1.0);\n"
	"\t\tfloat F = F0 + (1.0 - F0) * pow (1.0 - clamp (dot (V, H), 0.0, 1.0), 5.0);\n"
	"\t\tfloat q = NH * NH * (a2 - 1.0) + 1.0;\n"
	"\t\tfloat D = a2 / (PI * q * q);\n"
	"\t\tfloat vv = NL * sqrt (NV * NV * (1.0 - a2) + a2) + NV * sqrt (NL * NL * (1.0 - a2) + a2);\n"
	"\t\tx += E * (F * D * (0.5 / max (vv, 1e-4)) * NL);\n"
	"\t}\n"
	"\tif (u_env.y > 0.0)\n"
	"\t{\n"
	"\t\tvec3 rf = clamp (vec3 (1.0) + u_env.y * rnum / max (rden, vec3 (1e-30)), 0.65, 1.45);\n"
	"\t\tbase *= rf;\n"
	"\t}\n"
	/* Live dynamic lights (rockets, explosions, muzzle flashes) */
	"\tfor (int k = 0; k < 4; k++)\n"
	"\t{\n"
	"\t\tif (float (k) >= u_env.w)\n"
	"\t\t\tbreak;\n"
	"\t\tvec3 d = u_dlpos[k].xyz - v_wpos;\n"
	"\t\tfloat dist = max (length (d), 1.0);\n"
	"\t\tfloat att = clamp ((u_dlpos[k].w - dist) / max (u_dlpos[k].w, 1.0), 0.0, 1.0);\n"
	"\t\tif (att <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 L = d / dist;\n"
	"\t\tfloat NL = dot (sN, L);\n"
	"\t\tif (NL <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 H = normalize (L + V);\n"
	"\t\tfloat NH = clamp (dot (sN, H), 0.0, 1.0);\n"
	"\t\tfloat F = F0 + (1.0 - F0) * pow (1.0 - clamp (dot (V, H), 0.0, 1.0), 5.0);\n"
	"\t\tfloat q = NH * NH * (a2 - 1.0) + 1.0;\n"
	"\t\tfloat D = a2 / (PI * q * q);\n"
	"\t\tfloat vv = NL * sqrt (NV * NV * (1.0 - a2) + a2) + NV * sqrt (NL * NL * (1.0 - a2) + a2);\n"
	"\t\tx += u_dlcol[k].rgb * (att * att * F * D * (0.5 / max (vv, 1e-4)) * NL * 2.5);\n"
	"\t\tbase += t.rgb * u_dlcol[k].rgb * (att * att * NL * 0.45);\n"
	"\t}\n"
	/* Projected flashlight on rippled water */
	"\tvec3 fl_d = vec3 (0.0), fl_s = vec3 (0.0);\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t{\n"
	"\t\tfl_eval_bump (v_wpos, gN, sN, V, a2, F0, 1.0, fl_d, fl_s);\n"
	"\t\tbase += t.rgb * fl_d * 0.85;\n"
	"\t\tx += fl_s * 1.35;\n"
	"\t}\n"
	"\tx *= u_spec;\n"
	"\tvec3 b0 = min (max (base, 0.0), vec3 (0.996));\n"
	"\tvec3 bl = wn_dec (b0);\n"
	"\tvec3 xd = bl / (1.0 - bl) + max (x, 0.0);\n"
	"\tvec3 w2 = wn_enc (xd / (1.0 + xd));\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t{\n"
	"\t\tbase = fl_tonemap (base);\n"
	"\t\tw2 = fl_tonemap (w2);\n"
	"\t}\n"
	"\tfloat fog_k = (u_fogon > 0.5) ? clamp (exp (-gl_Fog.density * v_fogz), 0.0, 1.0) : 1.0;\n"
	"\tvec3 wf = mix (gl_Fog.color.rgb, base, fog_k);\n"
	"\tvec3 add = (w2 - b0) * fog_k;\n"
	"\tif (u_env.z > 0.5)\n"
	"\t{\n"
	"\t\tfloat a = mix (t.a * u_color.a, 1.0, Fg);\n"
	"\t\tgl_FragColor = vec4 (a * wf + max (add, 0.0), a);\n"
	"\t}\n"
	"\telse\n"
	"\t{\n"
	"\t\tgl_FragColor = vec4 (wf + max (add, 0.0), 1.0);\n"
	"\t}\n"
	"}\n";

static qboolean WN_EnsureWaterProgram (void)
{
	char	vs[4096], fs[20480];

	if (wn_wprog_built)
		return wn_wprog_ok ? true : false;
	wn_wprog_built = 1;

	if (!glcaps.gpu_ok || !qglSelectTextureSGIS || glcaps.max_texture_image_units < 9)
		return false;

	Com_sprintf (vs, sizeof (vs), "%s%s", glp_snip_fog_vs, wn_water_vs);
	Com_sprintf (fs, sizeof (fs), "%s%s%s", glp_snip_fog_fs, FL_SnipFS (), wn_water_fs);
	wn_wprog_ok = GLP_Build (&wn_wprog, "world_water_ripple", vs, fs, "", NULL, 0);
	if (!wn_wprog_ok)
		return false;

	wn_wu_tex = GLP_Uniform (&wn_wprog, "u_tex");
	wn_wu_nrm = GLP_Uniform (&wn_wprog, "u_nrm");
	wn_wu_envtex = GLP_Uniform (&wn_wprog, "u_envtex");
	wn_wu_color = GLP_Uniform (&wn_wprog, "u_color");
	wn_wu_flow = GLP_Uniform (&wn_wprog, "u_flow");
	wn_wu_ripple = GLP_Uniform (&wn_wprog, "u_ripple");
	wn_wu_rtile = GLP_Uniform (&wn_wprog, "u_rtile");
	wn_wu_spec = GLP_Uniform (&wn_wprog, "u_spec");
	wn_wu_env = GLP_Uniform (&wn_wprog, "u_env");
	wn_wu_eye = GLP_Uniform (&wn_wprog, "u_eye");
	wn_wu_fogon = GLP_Uniform (&wn_wprog, "u_fogon");
	wn_wu_tan = GLP_Uniform (&wn_wprog, "u_tan");
	wn_wu_bit = GLP_Uniform (&wn_wprog, "u_bit");
	wn_wu_nrmg = GLP_Uniform (&wn_wprog, "u_nrmg");
	wn_wu_xform = GLP_Uniform (&wn_wprog, "u_fl_xform");
	wn_wu_lpos = GLP_Uniform (&wn_wprog, "u_lpos");
	wn_wu_lcol = GLP_Uniform (&wn_wprog, "u_lcol");
	wn_wu_ldir = GLP_Uniform (&wn_wprog, "u_ldir");
	wn_wu_loff = GLP_Uniform (&wn_wprog, "u_loff");
	wn_wu_dlpos = GLP_Uniform (&wn_wprog, "u_dlpos");
	wn_wu_dlcol = GLP_Uniform (&wn_wprog, "u_dlcol");
	FL_QueryUniforms (&wn_wprog, &wn_wfl);
	return true;
}

void WN_WarmShaders (void)
{
	unsigned prev_prog;

	if (!WN_Enabled () || wn_map.num_water_surfs <= 0)
		return;
	prev_prog = GLP_Current ();
	WN_EnsureWaterProgram ();
	GLP_UseId (prev_prog);
}

static void WN_RotateVec3ByXform (const float xf[12], const float in[3], float out[3])
{
	out[0] = xf[0] * in[0] + xf[1] * in[1] + xf[2] * in[2];
	out[1] = xf[4] * in[0] + xf[5] * in[1] + xf[6] * in[2];
	out[2] = xf[8] * in[0] + xf[9] * in[1] + xf[10] * in[2];
}

qboolean WN_DrawWater (msurface_t *surf, image_t *image, const float tint[4],
	qboolean is_translucent, const entity_t *ent)
{
	const rm_wmat_t		*w;
	const wn_water_surf_t *ws = NULL;
	wn_water_surf_t		fallback_ws;
	float				xform[12];
	float				wtan[3], wbit[3], wnrm[3];
	float				flow[4], ripple[4], rtile[4], envv[4];
	float				lpos[WN_WATER_LIGHTS * 4], lcol[WN_WATER_LIGHTS * 4];
	float				ldir[WN_WATER_LIGHTS * 4], loff[WN_WATER_LIGHTS];
	float				dlpos[WN_WATER_MAX_DLIGHTS * 4], dlcol[WN_WATER_MAX_DLIGHTS * 4];
	int					palette[WN_WATER_LIGHTS], pcnt = 0;
	int					ndl = 0, i, k, sidx;
	double				sc[2][2];
	float				rough, a;
	image_t				*ei = NULL;
	glpoly_t			*bp;

	if (!WN_Enabled () || gl_lightmap->value)
		return false;
	if (!surf || !image || !surf->texinfo || !surf->texinfo->wmat || !surf->texinfo->wmat->normal_image)
		return false;
	w = surf->texinfo->wmat;
	if (!WN_EnsureWaterProgram ())
		return false;

	if (wn_map.surfaces && r_worldmodel && wn_map.surfaces == r_worldmodel->surfaces && wn_map.water_slot)
	{
		sidx = (int)(surf - r_worldmodel->surfaces);
		if (sidx >= 0 && sidx < wn_map.num_surfaces && wn_map.water_slot[sidx] >= 0)
			ws = &wn_map.water_surfs[wn_map.water_slot[sidx]];
	}
	if (!ws)
	{
		float n0[3], t0[3], b0[3];
		memset (&fallback_ws, 0, sizeof (fallback_ws));
		WN_ComputeFaceFrame (surf->plane->normal, (surf->flags & SURF_PLANEBACK) != 0,
			surf->texinfo->vecs[0], surf->texinfo->vecs[1], n0, t0, b0, NULL);
		for (k = 0; k < 3; k++)
		{
			fallback_ws.frame[0 + k] = t0[k];
			fallback_ws.frame[3 + k] = b0[k];
			fallback_ws.frame[6 + k] = n0[k];
		}
		for (i = 0; i < WN_WATER_LIGHTS; i++)
			fallback_ws.lights[i] = -1;
		ws = &fallback_ws;
	}

	FL_BuildBrushXform (ent, xform);
	WN_RotateVec3ByXform (xform, ws->frame + 0, wtan);
	WN_RotateVec3ByXform (xform, ws->frame + 3, wbit);
	WN_RotateVec3ByXform (xform, ws->frame + 6, wnrm);

	/* Kingpin flow scroll (units/s divided by 64, matching EmitWaterPolys_) */
	flow[0] = 0.0f;
	flow[1] = r_newrefdef.time;
	flow[2] = 0.0f;
	flow[3] = 0.0f;
	if (w->differs & RMW_D_FLOW)
	{
		double cyc = (double)r_newrefdef.time * (double)w->flow / 64.0;
		flow[0] = -(float)(cyc - floor (cyc));
	}
	else if (w->flow != 0.0f)
	{
		double cyc = (double)r_newrefdef.time * 0.5;
		flow[0] = -(float)(cyc - floor (cyc));
	}

	/* Dual ripple layer scroll rates */
	if (w->ripple_scroll_set)
	{
		sc[0][0] = w->ripple_scroll[0][0];
		sc[0][1] = w->ripple_scroll[0][1];
		sc[1][0] = w->ripple_scroll[1][0];
		sc[1][1] = w->ripple_scroll[1][1];
	}
	else if (w->flow != 0.0f)
	{
		double f = (double)w->flow / 64.0;
		sc[0][0] = f;
		sc[0][1] = 0.0;
		sc[1][0] = 0.55 * f;
		sc[1][1] = 0.12 * f;
	}
	else
	{
		/* Gentle crossed wave drift for still water pools / oceans */
		sc[0][0] = 0.035;
		sc[0][1] = 0.015;
		sc[1][0] = -0.022;
		sc[1][1] = 0.030;
	}
	for (k = 0; k < 4; k++)
	{
		double c = sc[k >> 1][k & 1] * (double)w->ripple_tiling[k >> 1] * (double)r_newrefdef.time;
		ripple[k] = -(float)(c - floor (c));
	}

	rtile[0] = w->ripple_tiling[0];
	rtile[1] = w->ripple_tiling[1];
	rtile[2] = w->normal_scale;
	rough = w->roughness_set ? w->roughness : 0.08f;
	if (rough < 0.03f) rough = 0.03f;
	a = rough * rough;
	rtile[3] = a * a;

	/* Optional env reflection */
	if (w->differs & RMW_D_ENV)
		ei = (w->env == 2) ? w->env_image : (w->env == 1 ? env_refl_image : NULL);

	/* Pack up to 8 static lights for this water surface */
	for (i = 0; i < WN_WATER_LIGHTS && ws->lights[i] >= 0; i++)
		palette[pcnt++] = ws->lights[i];
	WN_FillLightUniforms (palette, pcnt, WN_WATER_LIGHTS, lpos, lcol, ldir, loff);

	/* Pack up to 4 positive live dynamic lights affecting this frame */
	memset (dlpos, 0, sizeof (dlpos));
	memset (dlcol, 0, sizeof (dlcol));
	if (gl_dynamic->value && !RW_NoDlights (surf->texinfo))
	{
		int nd = r_newrefdef.num_dlights > MAX_DLIGHTS ? MAX_DLIGHTS : r_newrefdef.num_dlights;
		for (i = 0; i < nd && ndl < WN_WATER_MAX_DLIGHTS; i++)
		{
			const dlight_t *dl = &r_newrefdef.dlights[i];
			if (dl->intensity <= 0.0f || dl->color[0] < 0.0f || dl->color[1] < 0.0f || dl->color[2] < 0.0f)
				continue;
			dlpos[ndl * 4 + 0] = dl->origin[0];
			dlpos[ndl * 4 + 1] = dl->origin[1];
			dlpos[ndl * 4 + 2] = dl->origin[2];
			dlpos[ndl * 4 + 3] = dl->intensity;
			dlcol[ndl * 4 + 0] = dl->color[0];
			dlcol[ndl * 4 + 1] = dl->color[1];
			dlcol[ndl * 4 + 2] = dl->color[2];
			dlcol[ndl * 4 + 3] = 1.0f;
			ndl++;
		}
	}

	envv[0] = ei ? w->env_strength : 0.0f;
	envv[1] = w->relief_direct * 0.45f;
	envv[2] = is_translucent ? 1.0f : 0.0f;
	envv[3] = (float)ndl;

	GLP_Use (&wn_wprog);
	GLP_Set1i (&wn_wprog, wn_wu_tex, 0);
	GLP_Set1i (&wn_wprog, wn_wu_nrm, WN_TEX_UNIT_NORMAL);
	GLP_Set1i (&wn_wprog, wn_wu_envtex, WN_TEX_UNIT_ENV);
	GLP_Set4fv (&wn_wprog, wn_wu_color, tint);
	GLP_Set4fv (&wn_wprog, wn_wu_flow, flow);
	GLP_Set4fv (&wn_wprog, wn_wu_ripple, ripple);
	GLP_Set4fv (&wn_wprog, wn_wu_rtile, rtile);
	GLP_Set3fv (&wn_wprog, wn_wu_spec, w->relief_spec);
	GLP_Set4fv (&wn_wprog, wn_wu_env, envv);
	GLP_Set3fv (&wn_wprog, wn_wu_eye, r_newrefdef.vieworg);
	GLP_Set1f (&wn_wprog, wn_wu_fogon, R_FogOn () ? 1.0f : 0.0f);
	GLP_Set3fv (&wn_wprog, wn_wu_tan, wtan);
	GLP_Set3fv (&wn_wprog, wn_wu_bit, wbit);
	GLP_Set3fv (&wn_wprog, wn_wu_nrmg, wnrm);
	GLP_Set4fvN (&wn_wprog, wn_wu_xform, 3, xform);
	GLP_Set4fvN (&wn_wprog, wn_wu_lpos, WN_WATER_LIGHTS, lpos);
	GLP_Set4fvN (&wn_wprog, wn_wu_lcol, WN_WATER_LIGHTS, lcol);
	GLP_Set4fvN (&wn_wprog, wn_wu_ldir, WN_WATER_LIGHTS, ldir);
	GLP_Set1fv (&wn_wprog, wn_wu_loff, WN_WATER_LIGHTS, loff);
	GLP_Set4fvN (&wn_wprog, wn_wu_dlpos, WN_WATER_MAX_DLIGHTS, dlpos);
	GLP_Set4fvN (&wn_wprog, wn_wu_dlcol, WN_WATER_MAX_DLIGHTS, dlcol);
	FL_ApplyUniforms (&wn_wprog, &wn_wfl, 1);

	GL_MBind (GL_TEXTURE0_SGIS, image->texnum);
	qglSelectTextureSGIS (gl_texture0 + WN_TEX_UNIT_NORMAL);
	qglBindTexture (GL_TEXTURE_2D, w->normal_image->texnum);
	if (ei)
	{
		qglSelectTextureSGIS (gl_texture0 + WN_TEX_UNIT_ENV);
		qglBindTexture (GL_TEXTURE_2D, ei->texnum);
	}
	qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);

	if (is_translucent)
		qglBlendFunc (GL_ONE, GL_ONE_MINUS_SRC_ALPHA);

	if (!R_WaterDrawSurfVBO (surf))
	{
		for (bp = surf->polys; bp; bp = bp->next)
		{
			float *v = bp->verts[0];
			qglBegin (GL_TRIANGLE_FAN);
			for (i = 0; i < bp->numverts; i++, v += VERTEXSIZE)
			{
				qglTexCoord2f (v[3] * (1.0f / 64.0f), v[4] * (1.0f / 64.0f));
				qglVertex3fv (v);
			}
			qglEnd ();
		}
	}

	if (is_translucent)
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	GLP_Use (NULL);
	PROF_COUNT (PROFC_WATER_POLYS, 1);
	return true;
}
