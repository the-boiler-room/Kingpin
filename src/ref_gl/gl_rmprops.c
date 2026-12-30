/*
Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.

See the GNU General Public License for more details.
*/

/*
 * gl_rmprops.c: the unified property model of the model renderer.
 *
 * Every model is resolved once, at load, into rm_props_t (per model) and rm_matprops_t (per material), and the draw code reads only
 * those. The original game's look is not a mode: it is the set of values this resolver derives from the legacy data when nothing else
 * says otherwise. Layers, lowest first:
 *   1 engine defaults       the literals of the 1999 code (RM_PropsDefaults / RM_MatPropsDefaults)
 *   2 derived               from the data: MD2 or MDX, sub-objects, glTF replacement or not, real normals, the glTF material
 *   3 glTF                  the replacement's materials (pbrMetallicRoughness, alphaMode, the embedded images)
 * Materials: an original MD2 / MDX gets one synthetic material per sub-object its triangles use (an MD2 has one, object 0); a glTF
 * replacement gets one per material of the file plus record 0 for the primitives without one. rm_mesh_t.mat indexes rmodel_t.mats.
 */
#define R_LOG_AREA	LA_MODEL		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_rmodel.h"

//=============================================================================
// layer 1: engine defaults

void RM_PropsDefaults (rm_props_t *p)
{
	memset (p, 0, sizeof(*p));
	p->lighting = RMP_LIGHT_TABLE;
	p->directional = RMP_DIR_LIGHTS;
	p->rgb[0] = p->rgb[1] = p->rgb[2] = 1.0f;
	p->ambient = 0.05f;
	p->minlight = 0.1f;
	p->point_scale = 0.4f;
	p->lights = 12;
	p->static_lights = 3;
	p->fullbright = 1.0f;
	p->dim = 0.8f;
	p->glow[0] = 0.02f;
	p->glow[1] = 7.0f;
	p->glow[2] = 0.2f;
	p->dlight = RMP_DLIGHT_ORIGIN;
	p->dlight_scale = 256.0f;
	p->normals = RMP_NORMALS_TABLE;
	p->shadow = RMP_SHADOW_MDX;
	p->shell_normals = RMP_SHELL_OWN;
	p->shell_offset = 4.0f;
	p->refl_los = 196.0f;
	p->skin_scale = RMP_TEXSCALE_GAMMA;
	p->from = 1 << 1;
}

void RM_MatPropsDefaults (rm_matprops_t *m)
{
	memset (m, 0, sizeof(*m));
	m->number = -1;
	m->skin = RMP_SKIN_ENGINE;
	m->alpha = RMP_ALPHA_AUTO;
	m->alpha_value = 1.0f;
	m->reflection = RMP_REFL_AUTO;
	m->refl_strength = 1.0f;
	m->spec = 0;
	m->metallic = 0;
	m->roughness = 1.0f;
	m->spec_floor = 0.35f;
	m->env = RMP_ENV_ENGINE;
	m->env_strength = 0.4f;
	m->env_gain = 1.4f;
	m->mr = RMP_MR_NONE;
	m->texscale = RMP_TEXSCALE_AUTO;
	m->texmax = 0;
	m->from = 1 << 1;
}

//=============================================================================
// the materials of a model, and layers 2 and 3

static void Props_Derive (rmodel_t *rm)
{
	rm_props_t	*p = &rm->props;

	// the 1999 format rules, as values
	p->directional = rm->source == RM_SRC_MD2 ? RMP_DIR_VERTEX3 : RMP_DIR_LIGHTS;		// U3: an MD2 under directional lighting takes vertex 3's colour
	p->shadow = rm->source == RM_SRC_MD2 ? RMP_SHADOW_MD2 : RMP_SHADOW_MDX;
	p->skin_scale = rm->source == RM_SRC_MD2 ? RMP_TEXSCALE_INTENSITY : RMP_TEXSCALE_GAMMA;		// MD2 skins load as it_skin, MDX skins as it_sprite
	p->shell_normals = rm->gltf ? RMP_SHELL_OWN : RMP_SHELL_RETAIL;					// U6 for the original art; a replacement's vertices are numbered differently
	if (rm->skel || (rm->gltf && rm->smooth))
		p->normals = RMP_NORMALS_FILE;													// a replacement whose normals are not all table normals
	else
		p->normals = RMP_NORMALS_TABLE;
	p->from |= 1 << 2;
}

// one material per distinct sub-object of an original, one per glTF material (+ record 0) of a replacement
static int Props_Materials (rmodel_t *rm)
{
	int		i, j, n = 0;

	if (rm->gltf)
	{
		n = rm->num_materials + 1;
		rm->mats = (rm_matprops_t *)calloc (n, sizeof(rm_matprops_t));
		if (!rm->mats)
			return 0;
		for (i = 0; i < n; i++)
		{
			rm_matprops_t	*m = &rm->mats[i];

			RM_MatPropsDefaults (m);
			if (i == 0)
				continue;
			{
				const rm_material_t	*src = &rm->materials[i - 1];

				m->number = i - 1;
				strcpy (m->name, src->name);
				// layer 3: the file's material
				m->spec = src->spec;
				m->metallic = src->metallic;
				m->roughness = src->roughness;
				if (src->mr_ofs >= 0)
					m->mr = RMP_MR_EMBEDDED;
				m->mr_image = src->mr_image;
				m->image = src->image;
				if (src->shading >= 0)
					m->shading = src->shading;		// extras.kingpin.shading
				if (src->alpha_mode == 1)
				{
					m->alpha = RMP_ALPHA_MASK;
					m->alpha_value = src->alpha_cutoff;
				}
				else if (src->alpha_mode == 2)
					m->alpha = RMP_ALPHA_BLEND;
				m->from |= 1 << 3;
			}
		}
		rm->num_mats = n;
		for (j = 0; j < rm->num_meshes; j++)
			rm->meshes[j].mat = (rm->meshes[j].material > 0 && rm->meshes[j].material <= rm->num_materials) ? rm->meshes[j].material : 0;
		return 1;
	}

	// an original: the sub-objects its triangles use, in order of first use
	rm->mats = (rm_matprops_t *)calloc (rm->num_meshes > 0 ? rm->num_meshes : 1, sizeof(rm_matprops_t));
	if (!rm->mats)
		return 0;
	for (j = 0; j < rm->num_meshes; j++)
	{
		int		obj = rm->meshes[j].object;

		for (i = 0; i < n; i++)
			if (rm->mats[i].number == obj)
				break;
		if (i == n)
		{
			RM_MatPropsDefaults (&rm->mats[n]);
			rm->mats[n].number = obj;
			sprintf (rm->mats[n].name, "%i", obj);
			n++;
		}
		rm->meshes[j].mat = i;
	}
	if (n == 0)
	{
		RM_MatPropsDefaults (&rm->mats[0]);
		rm->mats[0].number = 0;
		strcpy (rm->mats[0].name, "0");
		n = 1;
	}
	rm->num_mats = n;
	return 1;
}

//=============================================================================
// which resolved values differ from the engine defaults (the draw keeps the literal code for the others)

static void Props_Differs (rmodel_t *rm)
{
	rm_props_t		d, *p = &rm->props;
	rm_matprops_t	dm;
	int				i;

	RM_PropsDefaults (&d);
	p->differs = 0;
	if (p->rgb[0] != d.rgb[0] || p->rgb[1] != d.rgb[1] || p->rgb[2] != d.rgb[2])
		p->differs |= RMP_D_RGB;
	if (p->ambient != d.ambient)
		p->differs |= RMP_D_AMBIENT;
	if (p->minlight != d.minlight)
		p->differs |= RMP_D_MINLIGHT;
	if (p->point_scale != d.point_scale)
		p->differs |= RMP_D_POINTSCALE;
	if (p->lights != d.lights || p->static_lights != d.static_lights)
		p->differs |= RMP_D_LIGHTS;
	if (p->shell_offset != d.shell_offset)
		p->differs |= RMP_D_SHELLOFS;
	if (p->refl_los != d.refl_los)
		p->differs |= RMP_D_REFLLOS;
	if (p->fullbright != d.fullbright)
		p->differs |= RMP_D_FULLBRIGHT;
	if (p->dim != d.dim)
		p->differs |= RMP_D_DIM;
	if (p->glow[0] != d.glow[0] || p->glow[1] != d.glow[1] || p->glow[2] != d.glow[2])
		p->differs |= RMP_D_GLOW;
	if (p->dlight != d.dlight || p->dlight_scale != d.dlight_scale)
		p->differs |= RMP_D_DLIGHT;
	if (p->lighting != d.lighting || p->lighting_set)
		p->differs |= RMP_D_LIGHTING;

	RM_MatPropsDefaults (&dm);
	p->spec_any = 0;
	for (i = 0; i < rm->num_mats; i++)
	{
		rm_matprops_t	*m = &rm->mats[i];

		if (m->spec)
			p->spec_any = 1;
		m->differs = 0;
		if (m->env_gain != dm.env_gain)
			m->differs |= RMP_MD_ENVGAIN;
		if (m->env_strength != dm.env_strength)
			m->differs |= RMP_MD_ENVSTR;
		if (m->spec_floor != dm.spec_floor)
			m->differs |= RMP_MD_SPECFLOOR;
		if (m->refl_strength != dm.refl_strength)
			m->differs |= RMP_MD_REFLSTR;
		if (m->alpha != dm.alpha)
			m->differs |= RMP_MD_ALPHA;
		if (m->reflection != dm.reflection)
			m->differs |= RMP_MD_REFL;
		if (m->skin != dm.skin || m->num_skinvars)
			m->differs |= RMP_MD_SKIN;
	}
}

//=============================================================================

void RM_PropsFree (rmodel_t *rm)
{
	free (rm->mats);
	rm->mats = NULL;
	rm->num_mats = 0;
	if (rm->own_fnorm)
	{
		rm->fnorm = rm->file_fnorm;
		free (rm->own_fnorm);
		rm->own_fnorm = NULL;
		rm->file_fnorm = NULL;
	}
}

// which file a name maps to (Props_LoadText): a model or sprite model (X.mdx.props), an image (X.tga.props), a literal name (sprites/effects.props)
enum { PK_LITERAL, PK_MODEL, PK_IMAGE };
static int Props_LoadText (const char *name, int kind, const char *model, char **text, char *label, int labelsize);
static void Props_SmoothNormals (rmodel_t *rm);
static void Props_Report (rmp_report_t report, const char *fmt, ...) KP_PRINTF (2, 3);

int RM_PropsResolve (rmodel_t *rm, const char *name, int flags)
{
	int		rejected = 0;

	RM_PropsFree (rm);
	RM_PropsDefaults (&rm->props);
	Props_Derive (rm);
	if (!Props_Materials (rm))
	{
		ri.Sys_Error (ERR_FATAL, "RM_PropsResolve: out of memory");
		return 0;
	}
	// layer 5: the model's X.props
	if (!(flags & RMP_RESOLVE_NOFILES))
	{
		char	*text, label[MAX_QPATH + 16];

		if (Props_LoadText (name, PK_MODEL, name, &text, label, sizeof(label)))
		{
			static rm_propset_t	set;		// 30 KB: not on the stack
			int					bad;

			// one error policy: a file with any bad line or any block that names no material of this model is rejected whole
			bad = RM_PropsParse (text, label, 0, &set, rmp_report);
			if (!bad)
				bad = RM_PropsCheckBlocks (rm, &set, rmp_report, label);
			if (bad)
			{
				Props_Report (rmp_report, "%s rejected: %i error(s), none of the file is applied", label, bad);
				rejected += bad;
			}
			else
				rejected += RM_PropsApply (rm, &set, 5, -1, rmp_report, label);
			free (text);
		}
	}
	RM_PropsFinish (rm);
	return rejected;
}

static void Props_Pbr (rmodel_t *rm);
static void Props_OwnSkin (rmodel_t *rm);

// after the layers: what the values need at load (smooth normals), the checks a value needs, the summaries
void RM_PropsFinish (rmodel_t *rm)
{
	rm_props_t	*p = &rm->props;

	if (rm->skel && p->normals != RMP_NORMALS_FILE)
	{
		Props_Report (rmp_report, "normals = %s: a skeletal model is lit with its own skinned normals (ignored)", p->normals == RMP_NORMALS_TABLE ? "table" : "smooth");
		p->normals = RMP_NORMALS_FILE;
	}
	if (p->normals == RMP_NORMALS_SMOOTH)
		Props_SmoothNormals (rm);
	Props_OwnSkin (rm);
	Props_Pbr (rm);
	Props_Differs (rm);
}

// after the loader changed resolved values (an own skin that found no image goes back to engine): the summaries again
void RM_PropsUpdate (rmodel_t *rm)
{
	Props_Pbr (rm);
	Props_Differs (rm);
}

//=============================================================================
// the .props parser: `key = value[, value...]` lines, `material NAME:` / `material N:` blocks, `#` comments

enum
{
	RMK_NONE,
	// model keys
	RMK_LIGHTING, RMK_LIGHTING_DIR, RMK_LIGHTING_RGB, RMK_LIGHTING_AMBIENT, RMK_LIGHTING_MIN, RMK_LIGHTING_POINT, RMK_LIGHTING_LIGHTS,
	RMK_LIGHTING_FULLBRIGHT, RMK_LIGHTING_DIM, RMK_GLOW, RMK_DLIGHT, RMK_NORMALS, RMK_SHADOW, RMK_SHELL_NORMALS, RMK_SHELL_OFFSET, RMK_REFL_LOS,
	RMK_MODEL_LAST,
	// material keys
	RMK_SKIN, RMK_SKIN_N, RMK_ALPHA, RMK_REFLECTION, RMK_REFL_STRENGTH, RMK_SPECULAR, RMK_METALLIC, RMK_ROUGHNESS, RMK_SPEC_FLOOR,
	RMK_ENV, RMK_ENV_STRENGTH, RMK_ENV_GAIN, RMK_MR, RMK_SHADING, RMK_TEXSCALE, RMK_TEXMAX,
	// texture-only keys for world surfaces
	RMK_FLOW, RMK_DLIGHT_SW,
	// effect keys: sprites/effects.props, an image's own .props, a sprite model's .props
	RMK_FX_BLEND, RMK_FX_COLOR, RMK_FX_INTENSITY, RMK_FX_SIZE, RMK_FX_LIFETIME, RMK_FX_FADENEAR, RMK_FX_FADEFAR, RMK_FX_FOG, RMK_FX_SOFT,
	RMK_FX_TEXTURE, RMK_FX_FRAMES, RMK_FX_FLIP, RMK_FX_RAMP, RMK_FX_WIDTH,
	RMK_TEXWRAP,					// texture level (an image's own .props)
	RMK_TEX_CLARITY, RMK_TEX_CLARITY_RADIUS, RMK_TEX_SHARPEN,	// texture level: the clarity filter at upload
	RMK_WORLD_NORMAL, RMK_WORLD_NORMAL_SCALE, RMK_WORLD_RELIEF_DIRECT, RMK_WORLD_RELIEF_SPEC,	// texture level: BSP normal-map relief
	RMK_WORLD_RIPPLE_TILING, RMK_WORLD_RIPPLE_SCROLL,											// texture level: BSP water ripple normals
	RMK_LAST
};

typedef struct
{
	const char	*name;
	int			key;
	int			min_n, max_n;			// numbers (for number keys)
	float		lo, hi;					// range of every number
} rmp_keydef_t;

static const rmp_keydef_t rmp_keys[] =
{
	{ "lighting",				RMK_LIGHTING },
	{ "lighting directional",	RMK_LIGHTING_DIR },
	{ "lighting rgb",			RMK_LIGHTING_RGB,		3, 3, 0, 1024 },
	{ "lighting ambient",		RMK_LIGHTING_AMBIENT,	1, 1, 0, 1 },
	{ "lighting min",			RMK_LIGHTING_MIN,		1, 1, 0, 1 },
	{ "lighting point scale",	RMK_LIGHTING_POINT,		1, 1, 0, 4 },
	{ "lighting lights",		RMK_LIGHTING_LIGHTS,	1, 2, 0, 12 },
	{ "lighting fullbright",	RMK_LIGHTING_FULLBRIGHT, 1, 1, 0, 4 },
	{ "lighting dim",			RMK_LIGHTING_DIM,		1, 1, 0, 4 },
	{ "glow",					RMK_GLOW,				3, 3, 0, 100 },
	{ "dlight response",		RMK_DLIGHT },
	{ "normals",				RMK_NORMALS },
	{ "shadow",					RMK_SHADOW },
	{ "shell normals",			RMK_SHELL_NORMALS },
	{ "shell offset",			RMK_SHELL_OFFSET,		1, 1, 0, 64 },
	{ "reflection los",			RMK_REFL_LOS,			1, 1, 0, 100000 },
	{ "skin",					RMK_SKIN },
	{ "alpha",					RMK_ALPHA },
	{ "reflection",				RMK_REFLECTION },
	{ "reflection strength",	RMK_REFL_STRENGTH,		1, 1, 0, 4 },
	{ "specular",				RMK_SPECULAR,			1, 1, 0, 1 },
	{ "metallic",				RMK_METALLIC,			1, 1, 0, 1 },
	{ "roughness",				RMK_ROUGHNESS,			1, 1, 0, 1 },
	{ "specular floor",			RMK_SPEC_FLOOR,			1, 1, 0, 1 },
	{ "env",					RMK_ENV },
	{ "env strength",			RMK_ENV_STRENGTH,		1, 1, 0, 1 },
	{ "env gain",				RMK_ENV_GAIN,			1, 1, 0, 8 },
	{ "mr texture",				RMK_MR },
	{ "shading",				RMK_SHADING },
	{ "texture scale",			RMK_TEXSCALE },
	{ "texture max size",		RMK_TEXMAX,				1, 1, 16, 16384 },
	{ "flow speed",				RMK_FLOW,				1, 1, 0, 4096 },
	{ "dlight",					RMK_DLIGHT_SW },
	{ "blend",					RMK_FX_BLEND },
	{ "color",					RMK_FX_COLOR,			3, 3, 0, 1024 },
	{ "intensity",				RMK_FX_INTENSITY,		1, 1, 0, 8 },
	{ "size",					RMK_FX_SIZE,			1, 2, 0, 8 },
	{ "lifetime",				RMK_FX_LIFETIME,		1, 1, 0, 4 },
	{ "fade near",				RMK_FX_FADENEAR },
	{ "fade far",				RMK_FX_FADEFAR },
	{ "fog",					RMK_FX_FOG },
	{ "soft",					RMK_FX_SOFT,			1, 1, 0, 4096 },
	{ "texture",				RMK_FX_TEXTURE },
	{ "frames",					RMK_FX_FRAMES,			2, 2, 1, 16 },
	{ "flip",					RMK_FX_FLIP },
	{ "ramp",					RMK_FX_RAMP,			10, 10, 0, 1024 },
	{ "width",					RMK_FX_WIDTH,			1, 1, 0, 8 },
	{ "texture wrap",			RMK_TEXWRAP },
	{ "texture clarity",		RMK_TEX_CLARITY,		1, 1, 0, 4 },
	{ "texture clarity radius",	RMK_TEX_CLARITY_RADIUS,	1, 1, 0.5f, 8 },
	{ "texture sharpen",		RMK_TEX_SHARPEN,		1, 1, 0, 4 },
	{ "normal texture",			RMK_WORLD_NORMAL },
	{ "normal scale",			RMK_WORLD_NORMAL_SCALE,	1, 1, 0, 10 },
	{ "relief direct",			RMK_WORLD_RELIEF_DIRECT, 1, 1, 0, 4 },
	{ "relief specular",		RMK_WORLD_RELIEF_SPEC,	1, 3, 0, 100 },
	{ "ripple tiling",			RMK_WORLD_RIPPLE_TILING, 1, 2, 0.01f, 64 },
	{ "ripple scroll",			RMK_WORLD_RIPPLE_SCROLL, 2, 4, -64, 64 },
};

#define IS_CLARITY_KEY(k)	((k) == RMK_TEX_CLARITY || (k) == RMK_TEX_CLARITY_RADIUS || (k) == RMK_TEX_SHARPEN)
#define IS_WNORM_KEY(k)		((k) >= RMK_WORLD_NORMAL && (k) <= RMK_WORLD_RIPPLE_SCROLL)

#define SETANY(m, k)	(((m)->setany[(k) >> 5] >> ((k) & 31)) & 1)

// a glTF-only or MD3-only model has no skin but its own: skin = embedded wherever no .props wrote the key (the materials' own
// images, whatever skin the entity or its parts name). Once, after the layers: a material the loader finds no image for goes
// back to skin = engine and stays there.
static void Props_OwnSkin (rmodel_t *rm)
{
	int		i;

	if (!rm->synth_origin)
		return;
	for (i = 0; i < rm->num_mats; i++)
		if (!SETANY (&rm->mats[i], RMK_SKIN) && rm->mats[i].skin == RMP_SKIN_ENGINE)
			rm->mats[i].skin = RMP_SKIN_EMBEDDED;
}

// the defaults that change under shading = pbr (only where no .props wrote the key): skin = embedded (the material's glTF base
// colour), reflection = none, env strength = 1; the retail specular term is off (the pbr program has its own); a replaced MD2's derived
// `lighting directional = vertex3` becomes lights (one colour for the whole model is not a light set). Idempotent: run after every layer.
static void Props_Pbr (rmodel_t *rm)
{
	int		i;

	rm->props.pbr_any = 0;
	for (i = 0; i < rm->num_mats; i++)
	{
		rm_matprops_t	*m = &rm->mats[i];

		if (m->shading == RMP_SHADING_PBR && rm->gltf && rm_pbr_disabled)
		{
			// r_pbr 0 or no capability: the material is what the file is without the key
			m->shading = RMP_SHADING_RETAIL;
			m->pbr_off = 1;
			rm->props.pbr_off = 1;
		}
		if (m->shading != RMP_SHADING_PBR || !rm->gltf)
			continue;
		rm->props.pbr_any = 1;
		if (!SETANY (m, RMK_SKIN) && m->skin == RMP_SKIN_ENGINE)
			m->skin = RMP_SKIN_EMBEDDED;
		if (!SETANY (m, RMK_REFLECTION))
			m->reflection = RMP_REFL_NONE;
		if (!SETANY (m, RMK_ENV_STRENGTH))
			m->env_strength = 1.0f;
		m->spec = 0;
	}
	if (rm->props.pbr_any && !rm->props.dir_set && rm->props.directional == RMP_DIR_VERTEX3)
		rm->props.directional = RMP_DIR_LIGHTS;
}

rmp_report_t	rmp_report;
rm_diag_t		rm_diag;
int				rm_pbr_disabled;		// the engine sets it per model load; the tools leave it 0

void RM_Diag (int severity, const char *file, int line, const char *fmt, ...)
{
	char		msg[400];
	va_list		ap;

	va_start (ap, fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, ap);
	va_end (ap);
	msg[sizeof(msg) - 1] = 0;
	if (rm_diag)
	{
		rm_diag (severity, file ? file : "", line, msg);
		return;
	}
	{
		char	where[160];

		if (file && file[0])
			_snprintf (where, sizeof(where) - 1, line > 0 ? "%s line %i: " : "%s: ", file, line);
		else
			where[0] = 0;
		where[sizeof(where) - 1] = 0;
		R_Printf (severity == RMD_NOTE ? PRINT_DEVELOPER : PRINT_ALL, "%s%s%s\n", where, severity == RMD_DEPRECATED ? "deprecated: " : severity == RMD_IGNORED ? "ignored: " : severity == RMD_WARN ? "warning: " : severity == RMD_NOTE ? "note: " : "", msg);
	}
}

static void Props_Report (rmp_report_t report, const char *fmt, ...)
{
	char	msg[320];
	va_list	ap;

	if (!report)
		return;
	va_start (ap, fmt);
	_vsnprintf (msg, sizeof(msg) - 1, fmt, ap);
	va_end (ap);
	msg[sizeof(msg) - 1] = 0;
	report (msg);
}

int RM_PropsCheckPath (const char *s)
{
	const char	*p;

	if (!s[0] || strlen (s) >= RMP_MAX_PATH || strstr (s, "..") || s[0] == '/' || s[0] == '\\' || strchr (s, ':'))
		return 0;
	for (p = s; *p; p++)
		if ((unsigned char)*p < 32 || (unsigned char)*p > 126 || *p == '"' || *p == '*' || *p == '?' || *p == '<' || *p == '>' || *p == '|')
			return 0;
	return 1;
}

// one value word against a list of names; returns the index or -1
static int Props_Word (const char *v, const char *const *names, int n)
{
	int		i;

	for (i = 0; i < n; i++)
		if (names[i] && !_stricmp (v, names[i]))
			return i;
	return -1;
}

// "a, b, c" or "a b c" -> numbers; returns the count, -1 on a word that is not a number
static int Props_Numbers (const char *v, float *out, int max)
{
	int		n = 0;

	while (*v)
	{
		char	*end;
		double	d;

		while (*v == ' ' || *v == '\t' || *v == ',')
			v++;
		if (!*v)
			break;
		d = strtod (v, &end);
		if (end == v || !(d == d) || d > 1e9 || d < -1e9)
			return -1;
		if (n >= max)
			return max + 1;
		out[n++] = (float)d;
		v = end;
		if (*v && *v != ' ' && *v != '\t' && *v != ',')
			return -1;
	}
	return n;
}

static const char *const v_lighting[] = { "table", "directional", "flat" };
static const char *const v_dir[] = { "lights", "vertex3", "retail" };
static const char *const v_normals[] = { "table", "file", "smooth" };
static const char *const v_shadow[] = { "none", "md2", "mdx", "retail" };
static const char *const v_shell[] = { "retail", "own" };
static const char *const v_skin[] = { "engine", "embedded" };
static const char *const v_alpha[] = { "auto", "opaque", "mask", "blend" };
static const char *const v_refl[] = { "auto", "none" };
static const char *const v_env[] = { "none", "engine" };
static const char *const v_mr[] = { "none", "embedded" };
static const char *const v_shading[] = { "retail", "pbr" };
static const char *const v_texscale[] = { "auto", "intensity", "gamma", "raw" };
static const char *const v_dlightsw[] = { "auto", "on", "off" };
static const char *const v_fxblend[] = { "auto", "alpha", "add", "modulate" };
static const char *const v_fxfog[] = { "auto", "off", "fade" };
static const char *const v_flip[] = { "auto", "off" };
static const char *const v_wrap[] = { "repeat", "clamp" };
static const char *const v_none[] = { "none" };

#define NV(a)	a, (int)(sizeof(a) / sizeof(a[0]))

// the value of one line into pl; returns NULL or the reason it is rejected
static const char *Props_Value (rm_propline_t *pl, const rmp_keydef_t *kd, char *v)
{
	int		w, n;
	char	*comma;

	if (kd->max_n)
	{
		n = Props_Numbers (v, pl->f, kd->max_n > 4 ? kd->max_n : 4);
		if (n < 0)
			return "expected numbers";
		if (n < kd->min_n || n > kd->max_n)
			return kd->min_n == kd->max_n ? (kd->min_n == 1 ? "expected one number" : "expected three numbers") : "wrong count of numbers";
		for (w = 0; w < n; w++)
			if (pl->f[w] < kd->lo || pl->f[w] > kd->hi)
				return "number out of range";
		pl->n = n;
		if (kd->key == RMK_SPECULAR && pl->f[0] != 0 && pl->f[0] != 1)
			return "expected 0 or 1";
		if (kd->key == RMK_LIGHTING_LIGHTS && ((float)(int)pl->f[0] != pl->f[0] || (n > 1 && ((float)(int)pl->f[1] != pl->f[1] || pl->f[1] > 3 || pl->f[1] > pl->f[0]))))
			return "expected 'lights[, static]': whole numbers, at most 12 lights and 3 static ones";
		if (kd->key == RMK_TEXMAX && (float)(int)pl->f[0] != pl->f[0])
			return "expected a whole number";
		if (kd->key == RMK_FX_FRAMES && ((float)(int)pl->f[0] != pl->f[0] || (n > 1 && (float)(int)pl->f[1] != pl->f[1])))
			return "expected whole numbers";
		if (kd->key == RMK_FX_RAMP && (pl->f[9] <= 0 || pl->f[9] >= 1))
			return "expected 9 colour values 0..1024 and a threshold between 0 and 1 (exclusive)";
		if (kd->key == RMK_WORLD_RELIEF_SPEC && n == 2)
			return "expected one number or three numbers (r, g, b) in 0..100";
		if (kd->key == RMK_WORLD_RIPPLE_SCROLL && n == 3)
			return "expected two numbers (u, v) or four numbers (u1, v1, u2, v2) in -64..64";
		return NULL;
	}
	switch (kd->key)
	{
	case RMK_LIGHTING:			pl->ival = Props_Word (v, NV (v_lighting)); break;
	case RMK_LIGHTING_DIR:		pl->ival = Props_Word (v, NV (v_dir)); break;
	case RMK_NORMALS:			pl->ival = Props_Word (v, NV (v_normals)); break;
	case RMK_SHADOW:			pl->ival = Props_Word (v, NV (v_shadow)); break;
	case RMK_SHELL_NORMALS:		pl->ival = Props_Word (v, NV (v_shell)); break;
	case RMK_TEXSCALE:			pl->ival = Props_Word (v, NV (v_texscale)); break;
	case RMK_SHADING:			pl->ival = Props_Word (v, NV (v_shading)); if (pl->ival < 0) return "expected 'retail' or 'pbr'"; break;
	case RMK_DLIGHT_SW:			pl->ival = Props_Word (v, NV (v_dlightsw)); break;
	case RMK_FX_BLEND:			pl->ival = Props_Word (v, NV (v_fxblend)); break;
	case RMK_FX_FOG:			pl->ival = Props_Word (v, NV (v_fxfog)); break;
	case RMK_FX_FLIP:			pl->ival = Props_Word (v, NV (v_flip)); break;
	case RMK_TEXWRAP:			pl->ival = Props_Word (v, NV (v_wrap)); break;
	case RMK_WORLD_NORMAL:
		w = Props_Word (v, NV (v_none));
		if (w == 0)
		{
			pl->ival = 0;
			pl->path[0] = 0;
		}
		else if (RM_PropsCheckPath (v))
		{
			pl->ival = 1;
			strcpy (pl->path, v);
		}
		else
			return "expected 'none' or a game-relative file name (no '..', no drive, no leading slash, under 64 characters)";
		return NULL;
	case RMK_FX_TEXTURE:
		if (!RM_PropsCheckPath (v))
			return "expected a game-relative file name (no '..', no drive, no leading slash, under 64 characters)";
		strcpy (pl->path, v);
		return NULL;
	case RMK_FX_FADENEAR:
	case RMK_FX_FADEFAR:
		// auto | off | D0, D1 (units, D0 < D1); fade far has no auto (it is off by default)
		w = Props_Word (v, NV (v_fxfog));
		if (w == 0 || w == 1)
		{
			if (w == 0 && kd->key == RMK_FX_FADEFAR)
				return "expected 'off' or two distances 'D0, D1'";
			pl->ival = w;			// FXN_AUTO / FXN_OFF
			return NULL;
		}
		n = Props_Numbers (v, pl->f, 2);
		if (n != 2 || pl->f[0] < 0 || pl->f[1] > 65536 || pl->f[0] >= pl->f[1])
			return kd->key == RMK_FX_FADEFAR ? "expected 'off' or two distances 'D0, D1' (0 <= D0 < D1 <= 65536)" : "expected 'auto', 'off' or two distances 'D0, D1' (0 <= D0 < D1 <= 65536)";
		pl->n = 2;
		pl->ival = 2;				// FXN_RANGE
		return NULL;
	case RMK_DLIGHT:
		// origin [linear] [N] | vertex | world
		{
			char	*tok[4], *q = v;
			int		nt = 0;

			while (*q && nt < 4)
			{
				while (*q == ' ' || *q == '\t' || *q == ',')
					*q++ = 0;
				if (!*q)
					break;
				tok[nt++] = q;
				while (*q && *q != ' ' && *q != '\t' && *q != ',')
					q++;
			}
			if (*q || nt == 0)
				return "expected 'origin [linear] [N]', 'vertex' or 'world'";
			pl->f[0] = 256;
			if (!_stricmp (tok[0], "vertex") && nt == 1)
				pl->ival = RMP_DLIGHT_VERTEX;
			else if (!_stricmp (tok[0], "world") && nt == 1)
				pl->ival = RMP_DLIGHT_WORLD;
			else if (!_stricmp (tok[0], "origin"))
			{
				pl->ival = RMP_DLIGHT_ORIGIN;
				for (w = 1; w < nt; w++)
				{
					if (!_stricmp (tok[w], "linear"))
						continue;
					if (Props_Numbers (tok[w], pl->f, 1) != 1 || pl->f[0] < 1 || pl->f[0] > 65536)
						return "the dlight divisor must be a number from 1 to 65536";
				}
			}
			else
				return "expected 'origin [linear] [N]', 'vertex' or 'world'";
			return NULL;
		}
	case RMK_SKIN:
		w = Props_Word (v, NV (v_skin));
		if (w >= 0)
			pl->ival = w == 0 ? RMP_SKIN_ENGINE : RMP_SKIN_EMBEDDED;
		else if (RM_PropsCheckPath (v))
		{
			pl->ival = RMP_SKIN_PATH;
			strcpy (pl->path, v);
		}
		else
			return "expected 'engine', 'embedded' or a game-relative file name (no '..', no drive, no leading slash, under 64 characters)";
		return NULL;
	case RMK_SKIN_N:
		if (!RM_PropsCheckPath (v))
			return "expected a game-relative file name (no '..', no drive, no leading slash, under 64 characters)";
		strcpy (pl->path, v);
		return NULL;
	case RMK_ALPHA:
		{
			char	*sp = v;

			while (*sp && *sp != ' ' && *sp != '\t')
				sp++;
			if (*sp)
				*sp++ = 0;
			w = Props_Word (v, NV (v_alpha));
			if (w < 0)
				return "expected 'auto', 'opaque', 'mask CUTOFF' or 'blend [FACTOR]'";
			pl->ival = w;
			pl->f[0] = w == RMP_ALPHA_MASK ? RMP_MASK_CUTOFF : 1.0f;
			n = Props_Numbers (sp, pl->f, 1);
			if (n < 0 || n > 1 || (n == 1 && w != RMP_ALPHA_MASK && w != RMP_ALPHA_BLEND) || pl->f[0] < 0 || pl->f[0] > 1)
				return "expected 'auto', 'opaque', 'mask CUTOFF' or 'blend [FACTOR]' (numbers 0..1)";
			pl->n = n;
			return NULL;
		}
	case RMK_REFLECTION:
	case RMK_ENV:
	case RMK_MR:
		comma = strchr (v, ',');
		if (comma)
		{
			// "PATH, alpha": the skin's alpha mixes the reflection in (the only mix there is; accepted as an alternative spelling)
			char	*a = comma + 1;

			while (*a == ' ' || *a == '\t')
				a++;
			if (kd->key != RMK_REFLECTION || _stricmp (a, "alpha"))
				return "unexpected ',' in the value";
			*comma = 0;
			while (comma > v && (comma[-1] == ' ' || comma[-1] == '\t'))
				*--comma = 0;
		}
		w = kd->key == RMK_REFLECTION ? Props_Word (v, NV (v_refl)) : kd->key == RMK_ENV ? Props_Word (v, NV (v_env)) : Props_Word (v, NV (v_mr));
		if (w >= 0)
			pl->ival = w;
		else if (RM_PropsCheckPath (v))
		{
			pl->ival = 2;			// RMP_REFL_MAP / RMP_ENV_PATH / RMP_MR_PATH
			strcpy (pl->path, v);
		}
		else
			return "expected a keyword or a game-relative file name (no '..', no drive, no leading slash, under 64 characters)";
		return NULL;
	default:
		return "unknown key";
	}
	if (pl->ival < 0)
		return "unknown value";
	return NULL;
}

// one error of a file: reported once (console or the test's hook) and kept in the set for the validator
static void Props_Error (rm_propset_t *set, rmp_report_t report, const char *label, int lineno, const char *why)
{
	if (set->nerr < RMP_MAX_ERRS)
	{
		set->err[set->nerr].line = lineno;
		_snprintf (set->err[set->nerr].msg, sizeof(set->err[0].msg) - 1, "%s", why);
		set->err[set->nerr].msg[sizeof(set->err[0].msg) - 1] = 0;
		set->nerr++;
	}
	set->errors++;
	Props_Report (report, "%s line %i: %s", label, lineno, why);
}

int RM_PropsParse (const char *text, const char *label, int texture, rm_propset_t *set, rmp_report_t report)
{
	const char	*p = text;
	int			lineno = 0, block = 0, mat_num = -1;
	char		mat_name[32];

	if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF)
		p += 3;		// a UTF-8 byte order mark (an editor's) is not part of the first line
	memset (set, 0, sizeof(*set));
	set->texture = texture;
	mat_name[0] = 0;
	while (*p)
	{
		char			line[512], *q, *eq, *key, *val, *e;
		int				n = 0, k, ok = 0;
		rm_propline_t	pl;
		const char		*why = NULL;

		while (*p && *p != '\n')
		{
			if (n < (int)sizeof(line) - 1)
				line[n++] = *p;
			p++;
		}
		if (*p)
			p++;
		line[n] = 0;
		lineno++;
		q = strchr (line, '#');
		if (q)
			*q = 0;
		for (q = line; *q; q++)
			if (*q == '\t' || *q == '\r')
				*q = ' ';
		key = line;
		while (*key == ' ')
			key++;
		e = key + strlen (key);
		while (e > key && e[-1] == ' ')
			*--e = 0;
		if (!*key)
			continue;
		memset (&pl, 0, sizeof(pl));
		pl.line = lineno;
		eq = strchr (key, '=');
		if (!eq)
		{
			// material NAME: / material N:
			if (!_strnicmp (key, "material", 8) && (key[8] == ' ') && e > key && e[-1] == ':' && !texture)
			{
				char	*nm = key + 9;

				e[-1] = 0;
				while (*nm == ' ')
					nm++;
				e = nm + strlen (nm);
				while (e > nm && e[-1] == ' ')
					*--e = 0;
				if (!*nm || strlen (nm) >= sizeof(mat_name))
					why = "expected 'material NAME:' or 'material N:'";
				else
				{
					char	*end;
					long	num = strtol (nm, &end, 10);

					block = 1;
					if (!*end && end != nm && num >= 0 && num < 1000)
					{
						mat_num = (int)num;
						mat_name[0] = 0;
					}
					else
					{
						mat_num = -1;
						strcpy (mat_name, nm);
					}
					continue;
				}
			}
			else if (!_strnicmp (key, "material", 8) && texture)
				why = "only a model's .props has material blocks";
			else if (!_strnicmp (key, "effect", 6) && key[6] == ' ' && e > key && e[-1] == ':' && texture == RMP_FILE_EFFECTS)
			{
				// effect N: / effect particle: / effect particle N: / effect weather: / effect beam: / effect *:
				char	*nm = key + 7, *end;
				long	num;
				int		sel = -100;

				e[-1] = 0;
				while (*nm == ' ')
					nm++;
				e = nm + strlen (nm);
				while (e > nm && e[-1] == ' ')
					*--e = 0;
				num = strtol (nm, &end, 10);
				if (!*end && end != nm && num >= 0 && num < 256)
					sel = (int)num;
				else if (!strcmp (nm, "*"))
					sel = -3;
				else if (!_stricmp (nm, "particle"))
					sel = -2;
				else if (!_strnicmp (nm, "particle ", 9))
				{
					num = strtol (nm + 9, &end, 10);
					if (!*end && end != nm + 9)
						sel = num == 0 ? FXE_PARTICLE : num == 50 ? FXE_PARTICLE50 : num == 51 ? FXE_PARTICLE51 : num == 52 ? FXE_PARTICLE52 : -100;
				}
				else if (!_stricmp (nm, "weather"))
					sel = FXE_WEATHER;
				else if (!_stricmp (nm, "beam"))
					sel = FXE_BEAM;
				if (sel == -100 || strlen (nm) >= sizeof(mat_name))
					why = "expected 'effect N:' (0..255), 'effect particle:', 'effect particle N:' (0, 50, 51, 52), 'effect weather:', 'effect beam:' or 'effect *:'";
				else
				{
					block = 1;
					mat_num = sel;
					strcpy (mat_name, nm);
					continue;
				}
			}
			else if (!_strnicmp (key, "effect", 6))
				why = texture == RMP_FILE_SPRITE ? "a sprite model's .props has no effect blocks" : "effect blocks belong in sprites/effects.props";
			else
				why = "expected 'key = value'";
			Props_Error (set, report, label, lineno, why);
			continue;
		}
		*eq = 0;
		val = eq + 1;
		e = eq;
		while (e > key && e[-1] == ' ')
			*--e = 0;
		while (*val == ' ')
			val++;
		// the key: words separated by single spaces, lower case
		{
			char	norm[64];
			int		j = 0;

			for (q = key; *q && j < (int)sizeof(norm) - 1; q++)
			{
				if (*q == ' ' && (j == 0 || norm[j - 1] == ' '))
					continue;
				norm[j++] = (char)tolower ((unsigned char)*q);
			}
			norm[j] = 0;
			for (k = 0; k < (int)(sizeof(rmp_keys) / sizeof(rmp_keys[0])); k++)
				if (!strcmp (norm, rmp_keys[k].name))
					break;
			if (k == (int)(sizeof(rmp_keys) / sizeof(rmp_keys[0])))
			{
				// skin N = PATH
				char	*end;
				long	num;

				if (!strncmp (norm, "skin ", 5) && (num = strtol (norm + 5, &end, 10), !*end && end != norm + 5) && num >= 0 && num < MAX_MD2SKINS)
				{
					static const rmp_keydef_t	skin_n = { "skin N", RMK_SKIN_N };

					pl.key = RMK_SKIN_N;
					pl.ival = (int)num;
					why = Props_Value (&pl, &skin_n, val);
					ok = !why;
				}
				else
					why = "unknown key";
			}
			else
			{
				pl.key = rmp_keys[k].key;
				if (!*val)
					why = "no value";
				else
					why = Props_Value (&pl, &rmp_keys[k], val);
				ok = !why;
			}
		}
		if (ok && pl.key < RMK_MODEL_LAST && (block || texture) && !(texture == RMP_FILE_TEXTURE && pl.key == RMK_LIGHTING_RGB))
		{
			why = texture >= RMP_FILE_EFFECTS ? "not an effect key" : texture ? "a model key in a texture's .props" : "a model key inside a material block";
			ok = 0;
		}
		if (ok && texture >= RMP_FILE_EFFECTS && pl.key > RMK_MODEL_LAST && pl.key < RMK_FX_BLEND && pl.key != RMK_ALPHA
			&& pl.key != RMK_TEXSCALE && pl.key != RMK_TEXMAX && pl.key != RMK_FLOW && pl.key != RMK_DLIGHT_SW)
		{
			why = "not an effect key";
			ok = 0;
		}
		if (ok && texture >= RMP_FILE_EFFECTS && pl.key == RMK_ALPHA && pl.ival == RMP_ALPHA_OPAQUE)
		{
			why = "an effect's alpha is 'auto', 'blend [FACTOR]' or 'mask CUTOFF'";
			ok = 0;
		}
		if (ok && !texture && pl.key >= RMK_FX_BLEND && pl.key != RMK_TEXWRAP && !IS_CLARITY_KEY (pl.key) && !IS_WNORM_KEY (pl.key))
		{
			why = "an effect key: it belongs in sprites/effects.props, beside the effect's image or beside a sprite model";
			ok = 0;
		}
		if (ok && texture && (pl.key == RMK_SKIN || pl.key == RMK_SKIN_N))
		{
			why = "a texture's .props cannot name a skin";
			ok = 0;
		}
		if (ok && texture != RMP_FILE_TEXTURE && (pl.key == RMK_TEXSCALE || pl.key == RMK_TEXMAX || pl.key == RMK_FLOW || pl.key == RMK_DLIGHT_SW || pl.key == RMK_TEXWRAP || IS_CLARITY_KEY (pl.key) || IS_WNORM_KEY (pl.key)))
		{
			why = "texture scale / texture max size / texture wrap / texture clarity / normal texture / flow speed / dlight belong in the image's own .props";
			ok = 0;
		}
		if (!ok)
		{
			Props_Error (set, report, label, lineno, why ? why : "rejected");
			continue;
		}
		if (set->num >= RMP_MAX_LINES)
		{
			char	msg[64];

			_snprintf (msg, sizeof(msg), "more than %i lines", RMP_MAX_LINES);
			Props_Error (set, report, label, lineno, msg);
			break;
		}
		pl.block = block;
		pl.mat_num = mat_num;
		strcpy (pl.mat_name, mat_name);
		set->lines[set->num++] = pl;
	}
	return set->errors;
}

// does block line pl select material m?
static int Props_Selects (const rm_propline_t *pl, const rm_matprops_t *m)
{
	if (!pl->block || !strcmp (pl->mat_name, "*"))
		return 1;
	if (pl->mat_num >= 0)
		return m->number == pl->mat_num;
	return m->name[0] && !_stricmp (m->name, pl->mat_name);
}

static void Props_ApplyMat (rm_matprops_t *m, const rm_propline_t *pl, int layer)
{
	int		k;

	if (layer == 5)
		m->set5[pl->key >> 5] |= 1u << (pl->key & 31);
	else if (layer == 4 && (m->set5[pl->key >> 5] & (1u << (pl->key & 31))))
		return;				// the model's X.props (layer 5) wins over the texture's (layer 4), whichever is applied first
	m->setany[pl->key >> 5] |= 1u << (pl->key & 31);		// "written explicitly"

	switch (pl->key)
	{
	case RMK_SKIN:
		m->skin = pl->ival;
		strcpy (m->skin_path, pl->path);
		break;
	case RMK_SKIN_N:
		for (k = 0; k < m->num_skinvars; k++)
			if (m->skinvars[k].num == pl->ival)
				break;
		if (k == m->num_skinvars)
		{
			if (m->num_skinvars >= RMP_MAX_SKINVARS)
				return;
			m->num_skinvars++;
		}
		m->skinvars[k].num = pl->ival;
		strcpy (m->skinvars[k].path, pl->path);
		m->skinvars[k].image = NULL;
		break;
	case RMK_ALPHA:
		m->alpha = pl->ival;
		m->alpha_value = pl->f[0];
		break;
	case RMK_REFLECTION:
		m->reflection = pl->ival == 0 ? RMP_REFL_AUTO : pl->ival == 1 ? RMP_REFL_NONE : RMP_REFL_MAP;
		strcpy (m->refl_path, pl->path);
		break;
	case RMK_REFL_STRENGTH:	m->refl_strength = pl->f[0]; break;
	case RMK_SPECULAR:		m->spec = pl->f[0] != 0; break;
	case RMK_METALLIC:		m->metallic = pl->f[0]; break;
	case RMK_ROUGHNESS:		m->roughness = pl->f[0]; break;
	case RMK_SPEC_FLOOR:	m->spec_floor = pl->f[0]; break;
	case RMK_ENV:
		m->env = pl->ival == 0 ? RMP_ENV_NONE : pl->ival == 1 ? RMP_ENV_ENGINE : RMP_ENV_PATH;
		strcpy (m->env_path, pl->path);
		break;
	case RMK_ENV_STRENGTH:	m->env_strength = pl->f[0]; break;
	case RMK_ENV_GAIN:		m->env_gain = pl->f[0]; break;
	case RMK_MR:
		m->mr = pl->ival == 0 ? RMP_MR_NONE : pl->ival == 1 ? RMP_MR_EMBEDDED : RMP_MR_PATH;
		strcpy (m->mr_path, pl->path);
		break;
	case RMK_TEXSCALE:		m->texscale = pl->ival; break;
	case RMK_TEXMAX:		m->texmax = (int)pl->f[0]; break;
	case RMK_SHADING:		m->shading = pl->ival; break;
	}
	m->from |= 1 << layer;
}

static void Props_ApplyModel (rmodel_t *rm, const rm_propline_t *pl, int layer)
{
	rm_props_t	*p = &rm->props;
	int			k;

	switch (pl->key)
	{
	case RMK_LIGHTING:
		p->lighting = pl->ival;
		p->lighting_set = 1;
		break;
	case RMK_LIGHTING_DIR:
		p->dir_set = pl->ival == 1;		// `vertex3` written explicitly (retail is the derived value)
		if (pl->ival == 2)
			p->directional = rm->source == RM_SRC_MD2 ? RMP_DIR_VERTEX3 : RMP_DIR_LIGHTS;		// retail: what 1999 did for this format
		else
			p->directional = pl->ival == 0 ? RMP_DIR_LIGHTS : RMP_DIR_VERTEX3;
		break;
	case RMK_LIGHTING_RGB:
		for (k = 0; k < 3; k++)
			p->rgb[k] = pl->f[k] / 255.0f;
		break;
	case RMK_LIGHTING_AMBIENT:	p->ambient = pl->f[0]; break;
	case RMK_LIGHTING_MIN:		p->minlight = pl->f[0]; break;
	case RMK_LIGHTING_POINT:	p->point_scale = pl->f[0]; break;
	case RMK_LIGHTING_LIGHTS:
		p->lights = (int)pl->f[0];
		if (pl->n > 1)
			p->static_lights = (int)pl->f[1];
		if (p->static_lights > p->lights)
			p->static_lights = p->lights;
		break;
	case RMK_LIGHTING_FULLBRIGHT:	p->fullbright = pl->f[0]; break;
	case RMK_LIGHTING_DIM:		p->dim = pl->f[0]; break;
	case RMK_GLOW:
		for (k = 0; k < 3; k++)
			p->glow[k] = pl->f[k];
		break;
	case RMK_DLIGHT:
		p->dlight = pl->ival;
		p->dlight_scale = pl->f[0];
		break;
	case RMK_NORMALS:			p->normals = pl->ival; break;
	case RMK_SHADOW:
		if (pl->ival == 3)
			p->shadow = rm->source == RM_SRC_MD2 ? RMP_SHADOW_MD2 : RMP_SHADOW_MDX;
		else
			p->shadow = pl->ival;
		break;
	case RMK_SHELL_NORMALS:		p->shell_normals = pl->ival; break;
	case RMK_SHELL_OFFSET:		p->shell_offset = pl->f[0]; break;
	case RMK_REFL_LOS:			p->refl_los = pl->f[0]; break;
	}
	p->from |= 1 << layer;
}

// the blocks of a model's file against its materials: a `material NAME:` / `material N:` block that selects nothing is an error. Returns how many lines.
int RM_PropsCheckBlocks (const rmodel_t *rm, const rm_propset_t *set, rmp_report_t report, const char *label)
{
	int		i, m, bad = 0;

	for (i = 0; i < set->num; i++)
	{
		const rm_propline_t	*pl = &set->lines[i];

		if (pl->key < RMK_MODEL_LAST)
			continue;
		if (pl->key == RMK_SHADING && pl->ival == RMP_SHADING_PBR && (!rm->gltf || rm->md3))
		{
			Props_Report (report, rm->md3 ? "%s line %i: shading = pbr needs a glTF model (X.glb / X.gltf); this model is an MD3 replacement (no pbr for MD3 yet)"
				: "%s line %i: shading = pbr needs a glTF model (X.glb / X.gltf); this model is the original MD2 / MDX art", label, pl->line);
			bad++;
			continue;
		}
		for (m = 0; m < rm->num_mats; m++)
			if (Props_Selects (pl, &rm->mats[m]))
				break;
		if (m == rm->num_mats)
		{
			char	num[16];

			_snprintf (num, sizeof(num), "%i", pl->mat_num);
			num[sizeof(num) - 1] = 0;
			Props_Report (report, "%s line %i: no material '%s' in this model", label, pl->line, pl->mat_num >= 0 ? num : pl->mat_name);
			bad++;
		}
	}
	return bad;
}

int RM_PropsApply (rmodel_t *rm, const rm_propset_t *set, int layer, int only_mat, rmp_report_t report, const char *label)
{
	int		i, m, unmatched = 0;

	for (i = 0; i < set->num; i++)
	{
		const rm_propline_t	*pl = &set->lines[i];
		int					hit = 0;

		if (pl->key < RMK_MODEL_LAST)
		{
			if (only_mat < 0)
				Props_ApplyModel (rm, pl, layer);
			continue;
		}
		for (m = 0; m < rm->num_mats; m++)
		{
			if (only_mat >= 0 && m != only_mat)
				continue;
			if (!Props_Selects (pl, &rm->mats[m]))
				continue;
			Props_ApplyMat (&rm->mats[m], pl, layer);
			hit = 1;
		}
		if (!hit && only_mat < 0)
		{
			char	num[16];

			_snprintf (num, sizeof(num), "%i", pl->mat_num);
			num[sizeof(num) - 1] = 0;
			Props_Report (report, "%s line %i: no material '%s' in this model (line ignored)", label, pl->line, pl->mat_num >= 0 ? num : pl->mat_name);
			unmatched++;
		}
	}
	return unmatched;
}

//=============================================================================
// normals = smooth: real normals computed at load from the triangles of every frame (area-weighted face normals, oriented like the file's)

static void Props_SmoothNormals (rmodel_t *rm)
{
	int		np = rm->num_poseverts, nf = rm->num_frames, f, t, v, k;
	float	*out, *pos;
	double	agree = 0;

	if (np <= 0 || nf <= 0 || rm->skel)
		return;
	out = (float *)calloc ((size_t)nf * np * 3, sizeof(float));
	pos = (float *)malloc ((size_t)np * 3 * sizeof(float));
	if (!out || !pos)
	{
		free (out);
		free (pos);
		return;
	}
	for (f = 0; f < nf; f++)
	{
		float	*o = out + (size_t)f * np * 3;

		for (v = 0; v < np; v++)
		{
			if (rm->fpos)
				for (k = 0; k < 3; k++)
					pos[v * 3 + k] = rm->fpos[((size_t)f * np + v) * 3 + k] * rm->frames[f].scale[k] + rm->frames[f].translate[k];
			else
				for (k = 0; k < 3; k++)
					pos[v * 3 + k] = rm->vframes[(size_t)f * np + v].v[k] * rm->frames[f].scale[k] + rm->frames[f].translate[k];
		}
		for (t = 0; t + 2 < rm->num_indexes; t += 3)
		{
			int		a = rm->verts[rm->indexes[t]].posevert, b = rm->verts[rm->indexes[t + 1]].posevert, c = rm->verts[rm->indexes[t + 2]].posevert;
			float	e1[3], e2[3], n[3];

			if (a >= np || b >= np || c >= np)
				continue;
			for (k = 0; k < 3; k++)
			{
				e1[k] = pos[b * 3 + k] - pos[a * 3 + k];
				e2[k] = pos[c * 3 + k] - pos[a * 3 + k];
			}
			n[0] = e1[1] * e2[2] - e1[2] * e2[1];
			n[1] = e1[2] * e2[0] - e1[0] * e2[2];
			n[2] = e1[0] * e2[1] - e1[1] * e2[0];
			for (k = 0; k < 3; k++)
			{
				o[a * 3 + k] += n[k];
				o[b * 3 + k] += n[k];
				o[c * 3 + k] += n[k];
			}
		}
		for (v = 0; v < np; v++)
		{
			float	*nv = o + v * 3, l = (float)sqrt ((double)nv[0] * nv[0] + (double)nv[1] * nv[1] + (double)nv[2] * nv[2]);
			int		idx = rm->vframes[(size_t)f * np + v].lightnormalindex;

			if (l > 1e-12f)
			{
				nv[0] /= l; nv[1] /= l; nv[2] /= l;
				if (f == 0 && idx < 162)
					agree += DotProduct (nv, r_avertexnormals[idx]);
			}
			else if (idx < 162)
				VectorCopy (r_avertexnormals[idx], nv);
		}
	}
	// the triangles' winding is the file's business: orient the result like the file's own normals
	if (agree < 0)
		for (v = 0; v < nf * np * 3; v++)
			out[v] = -out[v];
	free (pos);
	if (!rm->own_fnorm)
		rm->file_fnorm = rm->fnorm;
	free (rm->own_fnorm);
	rm->own_fnorm = out;
	rm->fnorm = out;
}

//=============================================================================
// the model's X.props (layer 5) and the texture .props (layer 4)

static int Props_Exists (const char *path)
{
	return ri.FS_LoadFile ((char *)path, NULL) > 0;
}

/*
Which file describes `name`. The file is named after the FULL name of what it describes, extension included, so a model
and an image of the same base name can never collide:
  a model or sprite model models/x/y.mdx      -> models/x/y.mdx.props
  an image textures/a/b.tga                   -> textures/a/b.tga.props (also b.png.props / b.jpg.props, the names of its replacements)
  sprites/effects.props                       -> itself
The bare X.props of the earlier format is still read when it is unambiguous (no image of that base name for a model, no model for an image),
with a deprecation line. If a model and an image could both claim it, it is NOT read and the message tells the author to rename it. Two
candidates for one image (X.tga.props and X.png.props) are an error too.
Returns 1 with the file name in side, 0 for none (an error was already reported).
*/
static int Props_Locate (const char *name, int kind, char *side, int sidesize)
{
	static const char *const img_ext[4] = { ".tga", ".png", ".jpg", ".pcx" };
	static const char *const mdl_ext[3] = { ".mdx", ".md2", ".sp2" };
	char	cand[3][MAX_QPATH + 16], bare[MAX_QPATH + 16], base[MAX_QPATH + 16];
	int		nl = (int)strlen (name), ncand = 0, nfound = 0, found = -1, i;
	char	*dot;

	if (nl < 4 || nl + 16 >= (int)sizeof(cand[0]) || nl + 16 >= sidesize)
		return 0;
	if (kind == PK_LITERAL)
	{
		strcpy (side, name);
		return Props_Exists (side);
	}
	strcpy (base, name);
	dot = strrchr (base, '.');
	if (!dot || strchr (dot, '/'))
		dot = base + nl;
	*dot = 0;
	sprintf (cand[ncand++], "%s.props", name);
	if (kind == PK_IMAGE && (!_stricmp (name + nl - 4, ".tga") || !_stricmp (name + nl - 4, ".pcx")))
	{
		sprintf (cand[ncand++], "%s.png.props", base);
		sprintf (cand[ncand++], "%s.jpg.props", base);
	}
	for (i = 0; i < ncand; i++)
		if (Props_Exists (cand[i]))
		{
			nfound++;
			if (found < 0)
				found = i;
		}
	if (nfound > 1)
	{
		RM_Diag (RMD_ERROR, cand[found], 0, "more than one properties file describes %s (%s%s%s): keep one, none is read", name,
			cand[0], ncand > 1 ? ", " : "", ncand > 1 ? cand[1] : "");
		return 0;
	}
	if (nfound == 1)
	{
		strcpy (side, cand[found]);
		sprintf (bare, "%s.props", base);
		if (Props_Exists (bare))
			RM_Diag (RMD_WARN, bare, 0, "not read: %s exists and is used instead (delete the bare file)", cand[found]);
		return 1;
	}
	sprintf (bare, "%s.props", base);
	if (!Props_Exists (bare))
		return 0;
	// the bare name: whose is it?
	for (i = 0; i < (kind == PK_MODEL ? 4 : 3); i++)
	{
		char	other[MAX_QPATH + 16];

		sprintf (other, "%s%s", base, kind == PK_MODEL ? img_ext[i] : mdl_ext[i]);
		if (Props_Exists (other))
		{
			RM_Diag (RMD_ERROR, bare, 0, "ambiguous: the %s %s and the %s %s could both use it. Rename it %s.props for the model or %s.props for the image; it is not read",
				kind == PK_MODEL ? "model" : "image", name, kind == PK_MODEL ? "image" : "model", other,
				kind == PK_MODEL ? name : other, kind == PK_MODEL ? other : name);
			return 0;
		}
	}
	RM_Diag (RMD_DEPRECATED, bare, 0, "the bare name is deprecated (removed in the next format version): rename it %s", cand[0]);
	strcpy (side, bare);
	return 1;
}

static int Props_LoadText (const char *name, int kind, const char *model, char **text, char *label, int labelsize)
{
	char	side[MAX_QPATH + 16];
	void	*buf = NULL;
	int		n;

	*text = NULL;
	if (!ri.FS_LoadFile || !Props_Locate (name, kind, side, sizeof(side)))
		return 0;
	n = ri.FS_LoadFile (side, &buf);
	if (n <= 0 || !buf)
	{
		if (buf)
			ri.FS_FreeFile (buf);
		return 0;
	}
	// game-directory rule: a sidecar is honoured only from the same or a higher-priority directory than the file it describes
	if (model && ri.FS_FileGamedir)
	{
		int		orank = ri.FS_FileGamedir ((char *)model), srank = ri.FS_FileGamedir (side);

		if (orank >= 0 && srank < orank)
		{
			ri.FS_FreeFile (buf);
			if (rmp_report)
				Props_Report (rmp_report, "%s ignored: %s comes from a higher-priority game directory", side, model);
			return 0;
		}
	}
	if (n > 65536)
	{
		ri.FS_FreeFile (buf);
		Props_Report (rmp_report, "%s is larger than 64 KB (ignored)", side);
		return 0;
	}
	*text = (char *)malloc ((size_t)n + 1);
	if (*text)
	{
		memcpy (*text, buf, n);
		(*text)[n] = 0;
	}
	ri.FS_FreeFile (buf);
	_snprintf (label, labelsize, "%s", side);
	label[labelsize - 1] = 0;
	return *text != NULL;
}

//=============================================================================
// the digest line

static const char *Props_Name (int v, const char *const *names, int n)
{
	return (v >= 0 && v < n) ? names[v] : "?";
}

#define NAMES(a)	a, (int)(sizeof(a) / sizeof(a[0]))

static const char *const n_lighting[] = { "table", "directional", "flat" };
static const char *const n_dir[] = { "lights", "vertex3" };
static const char *const n_normals[] = { "table", "file", "smooth" };
static const char *const n_shadow[] = { "none", "md2", "mdx" };
static const char *const n_shell[] = { "retail", "own" };
static const char *const n_dlight[] = { "origin", "vertex", "world" };
static const char *const n_skin[] = { "engine", "embedded", "path" };
static const char *const n_alpha[] = { "auto", "opaque", "mask", "blend" };
static const char *const n_refl[] = { "auto", "none", "map" };
static const char *const n_env[] = { "none", "engine", "path" };
static const char *const n_mr[] = { "none", "embedded", "path" };
static const char *const n_texscale[] = { "auto", "intensity", "gamma", "raw" };

static void Props_Cat (char *out, int size, const char *fmt, ...)
{
	int		l = (int)strlen (out);
	va_list	ap;

	if (l >= size - 1)
		return;
	va_start (ap, fmt);
	_vsnprintf (out + l, size - l - 1, fmt, ap);
	va_end (ap);
	out[size - 1] = 0;
}

int RM_PropsFormat (const rmodel_t *rm, char *out, int size)
{
	const rm_props_t	*p = &rm->props;
	int					i, k;

	out[0] = 0;
	Props_Cat (out, size, "lighting=%s directional=%s rgb=%g,%g,%g ambient=%g min=%g point=%g lights=%i,%i fullbright=%g dim=%g glow=%g,%g,%g dlight=%s,%g normals=%s shadow=%s shell=%s,%g los=%g skins=%s differs=%x",
		Props_Name (p->lighting, NAMES (n_lighting)), Props_Name (p->directional, NAMES (n_dir)), p->rgb[0] * 255.0f, p->rgb[1] * 255.0f, p->rgb[2] * 255.0f,
		p->ambient, p->minlight, p->point_scale, p->lights, p->static_lights, p->fullbright, p->dim, p->glow[0], p->glow[1], p->glow[2],
		Props_Name (p->dlight, NAMES (n_dlight)), p->dlight_scale, Props_Name (p->normals, NAMES (n_normals)), Props_Name (p->shadow, NAMES (n_shadow)),
		Props_Name (p->shell_normals, NAMES (n_shell)), p->shell_offset, p->refl_los, Props_Name (p->skin_scale, NAMES (n_texscale)), p->differs);
	for (i = 0; i < rm->num_mats; i++)
	{
		const rm_matprops_t	*m = &rm->mats[i];

		Props_Cat (out, size, " | mat %i \"%s\": skin=%s%s%s", m->number, m->name, Props_Name (m->skin, NAMES (n_skin)), m->skin_path[0] ? ":" : "", m->skin_path);
		for (k = 0; k < m->num_skinvars; k++)
			Props_Cat (out, size, " skin%i=%s", m->skinvars[k].num, m->skinvars[k].path);
		Props_Cat (out, size, " alpha=%s,%g reflection=%s%s%s,%g spec=%i metallic=%g roughness=%g floor=%g env=%s%s%s,%g,%g mr=%s%s%s scale=%s max=%i differs=%x",
			Props_Name (m->alpha, NAMES (n_alpha)), m->alpha_value, Props_Name (m->reflection, NAMES (n_refl)), m->refl_path[0] ? ":" : "", m->refl_path, m->refl_strength,
			m->spec, m->metallic, m->roughness, m->spec_floor, Props_Name (m->env, NAMES (n_env)), m->env_path[0] ? ":" : "", m->env_path, m->env_strength, m->env_gain,
			Props_Name (m->mr, NAMES (n_mr)), m->mr_path[0] ? ":" : "", m->mr_path, Props_Name (m->texscale, NAMES (n_texscale)), m->texmax, m->differs);
		if (m->shading == RMP_SHADING_PBR)
			Props_Cat (out, size, " shading=pbr");			// retail, every stock model: nothing printed, the line stays as it was
	}
	return (int)strlen (out);
}

//=============================================================================
// layer 4: an image's own X.props. gl_image.c loads it when the image is loaded and keeps it on the image (image_t.props), so a
// texture's description travels with the image to every model that shows it (and, later, to the world). Texture-level files
// hold material keys and the two upload keys (texture scale, texture max size); no model keys, no skin, no blocks.

rm_propset_t *RM_ImagePropsLoad (const char *imagename)
{
	char			*text, label[MAX_QPATH + 16];
	rm_propset_t	*set;

	if (!Props_LoadText (imagename, PK_IMAGE, imagename, &text, label, sizeof(label)))
		return NULL;
	set = (rm_propset_t *)malloc (sizeof(*set));
	if (set)
	{
		if (RM_PropsParse (text, label, 1, set, rmp_report))
		{
			Props_Report (rmp_report, "%s rejected: %i error(s), none of the file is applied", label, set->errors);
			set->num = 0;
		}
		if (!set->num)
		{
			free (set);
			set = NULL;
		}
	}
	free (text);
	return set;
}

void RM_ImagePropsUpload (const rm_propset_t *set, int *scale, int *maxsize)
{
	int		i;

	*scale = 0;
	*maxsize = 0;
	for (i = 0; i < set->num; i++)
	{
		if (set->lines[i].key == RMK_TEXSCALE)
			*scale = set->lines[i].ival;		// RMP_TEXSCALE_* = 0 auto, 1 intensity, 2 gamma, 3 raw
		else if (set->lines[i].key == RMK_TEXMAX)
			*maxsize = (int)set->lines[i].f[0];
	}
}

// the clarity keys of an image's file. Returns a mask of the keys written (1 texture clarity, 2 texture clarity radius, 4 texture sharpen);
// each written value goes into its argument (the last line wins), the others stay as the caller set them
int RM_ImagePropsClarity (const rm_propset_t *set, float *clarity, float *radius, float *sharpen)
{
	int		i, got = 0;

	for (i = 0; i < set->num; i++)
		switch (set->lines[i].key)
		{
		case RMK_TEX_CLARITY:			*clarity = set->lines[i].f[0]; got |= 1; break;
		case RMK_TEX_CLARITY_RADIUS:	*radius = set->lines[i].f[0]; got |= 2; break;
		case RMK_TEX_SHARPEN:			*sharpen = set->lines[i].f[0]; got |= 4; break;
		}
	return got;
}

// the image's material keys onto material mat (the keys the model's X.props set stay: Props_ApplyMat); returns 1 when something applied
int RM_PropsApplyTexture (rmodel_t *rm, int mat, const rm_propset_t *set)
{
	int		i, n = 0;

	if (mat < 0 || mat >= rm->num_mats)
		return 0;
	if (!rm->gltf || rm->md3)
		for (i = 0; i < set->num; i++)
			if (set->lines[i].key == RMK_SHADING && set->lines[i].ival == RMP_SHADING_PBR)
			{
				// an original has no pbr, nor has an MD3 replacement: the image's file is not applied to it (one line; the
				// image's other users are unaffected)
				if (rm->md3)
					Props_Report (rmp_report, "the .props of this model's image line %i: shading = pbr needs a glTF model (X.glb / X.gltf); this model is an MD3 replacement (no pbr for MD3 yet); the file is not applied", set->lines[i].line);
				else
					Props_Report (rmp_report, "the .props of this model's image line %i: shading = pbr needs a glTF model; the file is not applied to the original MD2 / MDX art", set->lines[i].line);
				return 0;
			}
	for (i = 0; i < set->num; i++)
		if (set->lines[i].key > RMK_MODEL_LAST && set->lines[i].key != RMK_TEXSCALE && set->lines[i].key != RMK_TEXMAX
			&& set->lines[i].key != RMK_FLOW && set->lines[i].key != RMK_DLIGHT_SW && set->lines[i].key < RMK_FX_BLEND)
		{
			Props_ApplyMat (&rm->mats[mat], &set->lines[i], 4);
			n++;
		}
	if (n)
		Props_Differs (rm);
	return n > 0;
}

//=============================================================================
// world surfaces: the material of one texinfo. Layer 2: the values the BSP surface flags and the 1999 rules give; layer 4: the
// texture's own .props (the world has no model file: there is no layer 5). The draw keeps the 1999 code for every value that is the
// derived one (differs: which a .props changed).

void RM_WorldMatDerive (rm_wmat_t *w, int flags)
{
	memset (w, 0, sizeof(*w));
	w->spec = (flags & SURF_SPECULAR) != 0;
	w->roughness = 1.0f;
	w->env = 1;
	w->env_strength = 0.4f;
	if (flags & SURF_REFLECT_WEAK)
		w->refl_strength = 0.1f;
	else if (flags & SURF_REFLECT_STRONG)
		w->refl_strength = 0.3f;
	w->refl_fake = (flags & SURF_REFLECT_FAKE) != 0;
	if (flags & SURF_ALPHA)
	{
		w->alpha = RMW_ALPHA_MASK;
		w->alpha_value = 0.60f;		// community-patch alpha test threshold (matches GL_SetDefaultState GL_GREATER 0.60); Mod_LoadTexinfo sets a fence's own
	}
	else if (flags & SURF_TRANS33)
	{
		w->alpha = RMW_ALPHA_BLEND;
		w->alpha_value = 0.33f;
	}
	else if (flags & SURF_TRANS66)
	{
		w->alpha = RMW_ALPHA_BLEND;
		w->alpha_value = 0.66f;
	}
	else
	{
		w->alpha = RMW_ALPHA_OPAQUE;
		w->alpha_value = 1.0f;
	}
	w->flow = (flags & SURF_FLOWING) ? 32.0f : 0;
	w->dlight = RMW_DLIGHT_AUTO;
	w->rgb[0] = w->rgb[1] = w->rgb[2] = 1.0f;
	w->normal_scale = 1.0f;
	w->normal_mean[0] = 0.0f;
	w->normal_mean[1] = 0.0f;
	w->normal_mean[2] = 1.0f;
	w->relief_direct = 0.6f;
	w->ripple_tiling[0] = 1.0f;
	w->ripple_tiling[1] = 1.7f;
}

int RM_WorldMat (rm_wmat_t *w, int flags, const rm_propset_t *set)
{
	rm_wmat_t	d;
	int			i, k, n = 0;

	RM_WorldMatDerive (w, flags);
	if (!set)
		return 0;
	d = *w;
	for (i = 0; i < set->num; i++)
	{
		const rm_propline_t	*pl = &set->lines[i];

		n++;
		switch (pl->key)
		{
		case RMK_SPECULAR:		w->spec = pl->f[0] != 0; break;
		case RMK_ROUGHNESS:		w->roughness = pl->f[0]; w->roughness_set = 1; break;
		case RMK_ENV:
			w->env = pl->ival;			// 0 none, 1 engine, 2 PATH
			strcpy (w->env_path, pl->path);
			break;
		case RMK_ENV_STRENGTH:	w->env_strength = pl->f[0]; break;
		case RMK_REFL_STRENGTH:	w->refl_strength = pl->f[0]; break;
		case RMK_ALPHA:
			if (pl->ival == RMP_ALPHA_OPAQUE)
			{
				w->alpha = RMW_ALPHA_OPAQUE;
				w->alpha_value = 1.0f;
			}
			else if (pl->ival == RMP_ALPHA_MASK)
			{
				w->alpha = RMW_ALPHA_MASK;
				w->alpha_value = pl->f[0];
			}
			else if (pl->ival == RMP_ALPHA_BLEND)
			{
				w->alpha = RMW_ALPHA_BLEND;
				w->alpha_value = pl->f[0];
			}
			break;
		case RMK_FLOW:			w->flow = pl->f[0]; break;
		case RMK_DLIGHT_SW:		w->dlight = pl->ival; break;
		case RMK_LIGHTING_RGB:
			for (k = 0; k < 3; k++)
				w->rgb[k] = pl->f[k] / 255.0f;
			break;
		case RMK_WORLD_NORMAL:
			if (pl->ival == 0)
				w->normal_path[0] = 0;
			else
				strcpy (w->normal_path, pl->path);
			break;
		case RMK_WORLD_NORMAL_SCALE:
			w->normal_scale = pl->f[0];
			break;
		case RMK_WORLD_RELIEF_DIRECT:
			w->relief_direct = pl->f[0];
			break;
		case RMK_WORLD_RELIEF_SPEC:
			w->relief_spec_set = 1;
			if (pl->n == 1)
				w->relief_spec[0] = w->relief_spec[1] = w->relief_spec[2] = pl->f[0];
			else
			{
				w->relief_spec[0] = pl->f[0];
				w->relief_spec[1] = pl->f[1];
				w->relief_spec[2] = pl->f[2];
			}
			break;
		case RMK_WORLD_RIPPLE_TILING:
			w->ripple_tiling[0] = pl->f[0];
			w->ripple_tiling[1] = (pl->n > 1) ? pl->f[1] : pl->f[0];
			break;
		case RMK_WORLD_RIPPLE_SCROLL:
			w->ripple_scroll_set = 1;
			w->ripple_scroll[0][0] = pl->f[0];
			w->ripple_scroll[0][1] = pl->f[1];
			if (pl->n >= 4)
			{
				w->ripple_scroll[1][0] = pl->f[2];
				w->ripple_scroll[1][1] = pl->f[3];
			}
			else
			{
				w->ripple_scroll[1][0] = 0.55f * pl->f[0];
				w->ripple_scroll[1][1] = 0.55f * pl->f[1] + 0.12f * pl->f[0];
			}
			break;
		default:
			n--;			// a model-only material key (metallic, skin ...): nothing on a world surface
			break;
		}
	}
	/* When normal texture is set and relief specular wasn't explicitly written,
	 * derive a clean default (1.0) on specular walls or warped water so authors don't need boilerplate. */
	if (w->normal_path[0] && !w->relief_spec_set)
	{
		if ((flags & SURF_WARP) || w->spec)
			w->relief_spec[0] = w->relief_spec[1] = w->relief_spec[2] = 1.0f;
	}
	w->differs = 0;
	if (w->spec != d.spec || w->roughness != d.roughness)
		w->differs |= RMW_D_SPEC;
	if (w->env != d.env || w->env_path[0] || w->env_strength != d.env_strength)
		w->differs |= RMW_D_ENV;
	if (w->rgb[0] != 1.0f || w->rgb[1] != 1.0f || w->rgb[2] != 1.0f)
		w->differs |= RMW_D_RGB;
	if (w->alpha != d.alpha || w->alpha_value != d.alpha_value)
		w->differs |= RMW_D_ALPHA;
	if (w->refl_strength != d.refl_strength)
		w->differs |= RMW_D_REFL;
	if (w->flow != d.flow)
		w->differs |= RMW_D_FLOW;
	if (w->dlight != d.dlight)
		w->differs |= RMW_D_DLIGHT;
	if (w->normal_path[0])
		w->differs |= RMW_D_NORMAL;
	return n;
}

//=============================================================================
// effects: SFX sprite types, particles, weather, beams, sprite models. Layer 1 the engine's literals, layer 2 what the
// 1999 code derives from the type (its image, its blend rule, its sheet layout, the particle ramps), layer 4 the image's own .props,
// layer 5 sprites/effects.props (`effect N:` blocks). The draw reads a key only where its bit in `differs` is set; otherwise it runs the
// 1999 line.

void FX_PropsDefaults (fx_props_t *p)
{
	memset (p, 0, sizeof (*p));
	p->blend = FXB_AUTO;
	p->blend_auto = FXB_AUTO;
	p->color[0] = p->color[1] = p->color[2] = 255;
	p->intensity = 1;
	p->alpha = FXA_AUTO;
	p->alpha_value = 1;
	p->size[0] = p->size[1] = 1;
	p->lifetime = 1;
	p->fade_near = FXN_AUTO;
	p->fade_far = FXN_AUTO;
	p->fog = FXG_AUTO;
	p->frames[0] = p->frames[1] = 1;
	p->width = 1;
}

void FX_PropsDerive (fx_props_t *p, int id, const char *image, const float *ramp)
{
	if (id >= 0 && id < 256)
	{
		// SPR_DrawAll / SPR_SetBlend: additive for these types, the sprite's flags decide the rest
		if (id == 9 || id == 0x10 || id == 0x80 || id == 0x6e || id == 0x6f)
			p->blend_auto = FXB_ADD;
		else
			p->blend_auto = FXB_ALPHA;
		if (id == 0x6e || id == 0x6f || id == 0x74)
			p->frames[0] = p->frames[1] = 4;
	}
	if (image && image[0] && strlen (image) < RMP_MAX_PATH)
		strcpy (p->texture, image);
	if (ramp && id >= FXE_PARTICLE50 && id <= FXE_PARTICLE52)
		memcpy (p->ramp, ramp, sizeof (p->ramp));
}

void FX_PropsDiffers (fx_props_t *p, const fx_props_t *d)
{
	int		x = 0;

	if (p->blend != FXB_AUTO)																	x |= FXD_BLEND;
	if (p->color[0] != 255 || p->color[1] != 255 || p->color[2] != 255)						x |= FXD_COLOR;
	if (p->color[0] > 255 || p->color[1] > 255 || p->color[2] > 255)							x |= FXD_COLOR_HI;
	if (p->intensity != 1)																		x |= FXD_INTENSITY;
	if (p->alpha != FXA_AUTO && !(p->alpha == FXA_BLEND && p->alpha_value == 1))					x |= FXD_ALPHA;
	if (p->size[0] != 1 || p->size[1] != 1)														x |= FXD_SIZE;
	if (p->lifetime != 1)																		x |= FXD_LIFETIME;
	if (p->fade_near != FXN_AUTO)																x |= FXD_FADENEAR;
	if (p->fade_far != FXN_AUTO)																x |= FXD_FADEFAR;
	if (p->fog != FXG_AUTO)																		x |= FXD_FOG;
	if (p->soft != 0)																			x |= FXD_SOFT;
	if (_stricmp (p->texture, d->texture))														x |= FXD_TEXTURE;
	if (p->frames[0] != d->frames[0] || p->frames[1] != d->frames[1])							x |= FXD_FRAMES;
	if (p->flip)																				x |= FXD_FLIP;
	if (memcmp (p->ramp, d->ramp, sizeof (p->ramp)))											x |= FXD_RAMP;
	if (p->width != 1)																			x |= FXD_WIDTH;
	p->differs = x;
}

const char *FX_EffectName (int id, char *buf, int size)
{
	if (id >= 0 && id < 256)
		_snprintf (buf, size, "%i", id);
	else if (id == FXE_PARTICLE)
		_snprintf (buf, size, "particle 0");
	else if (id >= FXE_PARTICLE50 && id <= FXE_PARTICLE52)
		_snprintf (buf, size, "particle %i", 50 + id - FXE_PARTICLE50);
	else if (id == FXE_WEATHER)
		_snprintf (buf, size, "weather");
	else if (id == FXE_BEAM)
		_snprintf (buf, size, "beam");
	else
		_snprintf (buf, size, "?");
	buf[size - 1] = 0;
	return buf;
}

static const char *const n_fxblend[] = { "auto", "alpha", "add", "modulate" };
static const char *const n_fxalpha[] = { "auto", "blend", "mask" };
static const char *const n_fxfade[] = { "auto", "off", "range" };
static const char *const n_fxfog[] = { "auto", "off", "fade" };

int FX_PropsFormat (const fx_props_t *p, int id, char *out, int size)
{
	char	nm[32];

	out[0] = 0;
	Props_Cat (out, size, "effect %s: blend=%s(%s) color=%g,%g,%g intensity=%g alpha=%s,%g size=%g,%g lifetime=%g near=%s,%g,%g far=%s,%g,%g fog=%s soft=%g texture=%s frames=%i,%i flip=%s width=%g",
		FX_EffectName (id, nm, sizeof (nm)), Props_Name (p->blend, NAMES (n_fxblend)), p->blend_auto == FXB_AUTO ? "inherit" : Props_Name (p->blend_auto, NAMES (n_fxblend)),
		p->color[0], p->color[1], p->color[2], p->intensity, Props_Name (p->alpha, NAMES (n_fxalpha)), p->alpha_value, p->size[0], p->size[1], p->lifetime,
		Props_Name (p->fade_near, NAMES (n_fxfade)), p->near_d[0], p->near_d[1], Props_Name (p->fade_far, NAMES (n_fxfade)), p->far_d[0], p->far_d[1],
		Props_Name (p->fog, NAMES (n_fxfog)), p->soft, p->texture[0] ? p->texture : "-", p->frames[0], p->frames[1], p->flip ? "off" : "auto", p->width);
	if (id >= FXE_PARTICLE50 && id <= FXE_PARTICLE52)
		Props_Cat (out, size, " ramp=%g,%g,%g,%g,%g,%g,%g,%g,%g,%g", p->ramp[0], p->ramp[1], p->ramp[2], p->ramp[3], p->ramp[4], p->ramp[5], p->ramp[6], p->ramp[7], p->ramp[8], p->ramp[9]);
	Props_Cat (out, size, " lines=%i differs=%x", p->lines, p->differs);
	return (int)strlen (out);
}

// does the line address effect id? (outside a block: every effect the file describes)
static int FX_Selects (const rm_propline_t *pl, int id)
{
	if (!pl->block || pl->mat_num == -3)
		return 1;
	if (pl->mat_num == -2)
		return id >= FXE_PARTICLE && id <= FXE_PARTICLE52;
	return pl->mat_num == id;
}

// layers 4 (the image's .props) and 5 (sprites/effects.props; a sprite model's .props). Returns the lines that applied.
int FX_PropsApply (fx_props_t *p, int id, const rm_propset_t *set, int layer, rmp_report_t report, const char *label)
{
	int		i, n = 0;

	for (i = 0; i < set->num; i++)
	{
		const rm_propline_t	*pl = &set->lines[i];

		if (pl->key < RMK_FX_BLEND && pl->key != RMK_ALPHA)
			continue;			// material, upload and world keys of an image's file
		if (!FX_Selects (pl, id))
			continue;
		switch (pl->key)
		{
		case RMK_ALPHA:
			if (pl->ival == RMP_ALPHA_AUTO)
				p->alpha = FXA_AUTO;
			else if (pl->ival == RMP_ALPHA_MASK)
				p->alpha = FXA_MASK;
			else if (pl->ival == RMP_ALPHA_BLEND)
				p->alpha = FXA_BLEND;
			else
				continue;		// opaque: a material value (an image's file may hold it for the models that show the image)
			p->alpha_value = pl->f[0];
			break;
		case RMK_FX_BLEND:		p->blend = pl->ival; break;
		case RMK_FX_COLOR:		p->color[0] = pl->f[0]; p->color[1] = pl->f[1]; p->color[2] = pl->f[2]; break;
		case RMK_FX_INTENSITY:	p->intensity = pl->f[0]; break;
		case RMK_FX_SIZE:		p->size[0] = pl->f[0]; p->size[1] = pl->n > 1 ? pl->f[1] : pl->f[0]; break;
		case RMK_FX_LIFETIME:
			if (id >= 256)
			{
				if (report && layer == 5 && pl->block && pl->mat_num == id)
					Props_Report (report, "%s line %i: lifetime applies to SFX sprite types only (line ignored here)", label, pl->line);
				continue;
			}
			p->lifetime = pl->f[0];
			break;
		case RMK_FX_FADENEAR:	p->fade_near = pl->ival; p->near_d[0] = pl->f[0]; p->near_d[1] = pl->f[1]; break;
		case RMK_FX_FADEFAR:	p->fade_far = pl->ival == FXN_OFF ? FXN_AUTO : pl->ival; p->far_d[0] = pl->f[0]; p->far_d[1] = pl->f[1]; break;
		case RMK_FX_FOG:		p->fog = pl->ival; break;
		case RMK_FX_SOFT:		p->soft = pl->f[0]; break;
		case RMK_FX_TEXTURE:	strcpy (p->texture, pl->path); break;
		case RMK_FX_FRAMES:		p->frames[0] = (int)pl->f[0]; p->frames[1] = (int)pl->f[1]; break;
		case RMK_FX_FLIP:		p->flip = pl->ival; break;
		case RMK_FX_RAMP:
			if (id < FXE_PARTICLE50 || id > FXE_PARTICLE52)
			{
				if (report && layer == 5 && pl->block && pl->mat_num == id)
					Props_Report (report, "%s line %i: ramp applies to particle 50, 51 and 52 only (line ignored here)", label, pl->line);
				continue;
			}
			memcpy (p->ramp, pl->f, sizeof (p->ramp));
			break;
		case RMK_FX_WIDTH:		p->width = pl->f[0]; break;
		default:
			continue;			// texture wrap: applied with the image's upload
		}
		n++;
	}
	p->lines += n;
	return n;
}

// sprites/effects.props (RMP_FILE_EFFECTS) or a sprite model's X.props (RMP_FILE_SPRITE): text by name, parsed
rm_propset_t *FX_PropsLoad (const char *name, int kind)
{
	char			*text, label[MAX_QPATH + 16];
	rm_propset_t	*set;

	// effects.props describes no single file: no game-directory comparison (a sprite model's .props is compared with the model)
	if (!Props_LoadText (name, kind == RMP_FILE_SPRITE ? PK_MODEL : PK_LITERAL, kind == RMP_FILE_SPRITE ? name : NULL, &text, label, sizeof(label)))
		return NULL;
	set = (rm_propset_t *)malloc (sizeof(*set));
	if (set)
	{
		if (RM_PropsParse (text, label, kind, set, rmp_report))
		{
			Props_Report (rmp_report, "%s rejected: %i error(s), none of the file is applied", label, set->errors);
			set->num = 0;
		}
		if (!set->num)
		{
			free (set);
			set = NULL;
		}
	}
	free (text);
	return set;
}

int RM_ImagePropsWrap (const rm_propset_t *set)
{
	int		i, w = 0;

	for (i = 0; set && i < set->num; i++)
		if (set->lines[i].key == RMK_TEXWRAP)
			w = set->lines[i].ival;
	return w;
}

qboolean RM_ImagePropsAlpha (const rm_propset_t *set)
{
	int		i;

	for (i = 0; set && i < set->num; i++)
		if (set->lines[i].key == RMK_ALPHA)
			return true;
	return false;
}

int RM_ImagePropsNormal (const rm_propset_t *set, char *path, int pathsize, int *out_line, int *out_has_ripple)
{
	int		i, line = 0, has_ripple = 0;

	if (path && pathsize > 0)
		path[0] = 0;
	for (i = 0; set && i < set->num; i++)
	{
		const rm_propline_t *pl = &set->lines[i];
		if (pl->key == RMK_WORLD_NORMAL)
		{
			if (pl->ival == 0)
			{
				if (path && pathsize > 0)
					path[0] = 0;
				line = 0;
			}
			else
			{
				if (path && pathsize > 0)
				{
					_snprintf (path, pathsize, "%s", pl->path);
					path[pathsize - 1] = 0;
				}
				line = pl->line;
			}
		}
		else if (pl->key == RMK_WORLD_RIPPLE_TILING || pl->key == RMK_WORLD_RIPPLE_SCROLL)
			has_ripple = 1;
	}
	if (out_line)
		*out_line = line;
	if (out_has_ripple)
		*out_has_ripple = has_ripple;
	return (path && path[0]) ? 1 : 0;
}

//=============================================================================
// normal maps and the metallic-roughness BRDF (shading = pbr): the rules of a resolved model, and the image checks

float RM_SrgbToLinear (float c)
{
	if (c <= 0.04045f)
		return c / 12.92f;
	return (float)pow ((c + 0.055) / 1.055, 2.4);
}

float RM_LinearToSrgb (float x)
{
	if (x <= 0)
		return 0;
	if (x <= 0.0031308f)
		return 12.92f * x;
	return 1.055f * (float)pow (x, 1.0 / 2.4) - 0.055f;
}

int RM_NormalMapCheck (const byte *rgba, int w, int h, char *msg, int size)
{
	int		i, n = w * h, grey = 0, lowb = 0, nfar = 0;

	msg[0] = 0;
	if (n <= 0)
		return 0;
	for (i = 0; i < n; i++)
	{
		const byte	*p = rgba + i * 4;
		float		x = p[0] / 255.0f * 2 - 1, y = p[1] / 255.0f * 2 - 1, z = p[2] / 255.0f * 2 - 1;
		float		l = (float)sqrt (x * x + y * y + z * z);

		if (p[0] == p[1] && p[1] == p[2])
			grey++;
		if (p[2] < 128)
			lowb++;
		if (l < 0.75f || l > 1.25f)
			nfar++;
	}
	if (grey == n)
		_snprintf (msg, size, "every texel is grey (R = G = B): a height map, not a tangent-space normal map (bake a normal map, OpenGL / +Y)");
	else if (lowb * 100.0 > n)
		_snprintf (msg, size, "%.1f %% of the texels have blue below 128 (the limit is 1 %%): not a tangent-space normal map", lowb * 100.0 / n);
	else if (nfar * 10.0 > n)
		_snprintf (msg, size, "%.1f %% of the texels are vectors whose length is outside 1 +- 0.25 (the limit is 10 %%): an sRGB-converted or two-channel map? (save the normal map as linear data, RGB)", nfar * 100.0 / n);
	else
		return 0;
	msg[size - 1] = 0;
	return 1;
}

/*
DirectX green (-Y up) on a tangent-space normal map. RM_NormalMapCheck cannot see it (the texels are valid vectors either way). The
slopes p = x / z, q = y / z of a map made from a height field (+Y up the image) are a gradient field: dp/dy - dq/dx = 0 (no curl). With the green
flipped, q changes sign and dp/dy + dq/dx is the one near zero. Both energies are summed over the image (central differences, wrapping: tiles;
the rows run down the image, so d/dy = -d/drow). 1 = refuse (msg): the curl is more than 2 x the other and the map has relief enough to judge.
The factor 2 is an estimate; a painted or photographed map that is not integrable gives two similar energies and passes.
*/
int RM_NormalMapGreen (const byte *rgba, int w, int h, char *msg, int size)
{
	double	ec = 0, ea = 0;
	int		x, y, n = 0, step = 1;

	msg[0] = 0;
	if (w < 8 || h < 8)
		return 0;
	while ((double)(w / step) * (h / step) > 4.0e6)
		step++;					// a large map is judged on every step-th row and column (the differences stay one texel wide)
	for (y = 0; y < h; y += step)
		for (x = 0; x < w; x += step)
		{
			const byte	*u = rgba + ((size_t)((y + h - 1) % h) * w + x) * 4, *d = rgba + ((size_t)((y + 1) % h) * w + x) * 4;
			const byte	*l = rgba + ((size_t)y * w + (x + w - 1) % w) * 4, *r = rgba + ((size_t)y * w + (x + 1) % w) * 4;
			float		zu = u[2] / 255.0f * 2 - 1, zd = d[2] / 255.0f * 2 - 1, zl = l[2] / 255.0f * 2 - 1, zr = r[2] / 255.0f * 2 - 1;
			float		dpdy, dqdx;

			zu = zu < 0.1f ? 0.1f : zu;
			zd = zd < 0.1f ? 0.1f : zd;
			zl = zl < 0.1f ? 0.1f : zl;
			zr = zr < 0.1f ? 0.1f : zr;
			dpdy = -0.5f * ((d[0] / 255.0f * 2 - 1) / zd - (u[0] / 255.0f * 2 - 1) / zu);
			dqdx = 0.5f * ((r[1] / 255.0f * 2 - 1) / zr - (l[1] / 255.0f * 2 - 1) / zl);

			ec += (double)(dpdy - dqdx) * (dpdy - dqdx);
			ea += (double)(dpdy + dqdx) * (dpdy + dqdx);
			n++;
		}
	if (!n || (ec + ea) / n < 1e-5)
		return 0;
	if (ec > 2 * ea)
	{
		_snprintf (msg, size, "the map's slopes are not a height field read with +Y up but are one read with -Y up (curl %.2g against %.2g): "
			"DirectX convention (green down)? Flip the green channel (OpenGL / +Y up, as glTF specifies)", ec / n, ea / n);
		msg[size - 1] = 0;
		return 1;
	}
	return 0;
}

int RM_MrSingleChannel (const byte *rgba, int w, int h)
{
	int		i;

	for (i = 0; i < w * h; i++)
		if (rgba[i * 4 + 1] != rgba[i * 4 + 2])
			return 0;
	return w * h > 0;
}

float RM_MeanLinearLuminance (const byte *rgba, int w, int h)
{
	static float	lin[256];
	static int		done;
	double			sum = 0;
	int				i;

	if (!done)
	{
		for (i = 0; i < 256; i++)
			lin[i] = RM_SrgbToLinear (i / 255.0f);
		done = 1;
	}
	for (i = 0; i < w * h; i++)
		sum += 0.2126 * lin[rgba[i * 4]] + 0.7152 * lin[rgba[i * 4 + 1]] + 0.0722 * lin[rgba[i * 4 + 2]];
	return w * h > 0 ? (float)(sum / ((double)w * h)) : 0;
}

static int Props_ImageHasTexScale (const char *path)
{
	rm_propset_t	*set = RM_ImagePropsLoad (path);
	int				i, has = 0;

	if (!set)
		return 0;
	for (i = 0; i < set->num; i++)
		if (set->lines[i].key == RMK_TEXSCALE)
			has = 1;
	free (set);
	return has;
}

int RM_PbrCheck (const rmodel_t *rm, const char *name)
{
	char	label[MAX_QPATH + 8], props[MAX_QPATH + 8];
	int		errs = 0, m, k, i;

	if (!rm->mats)
		return 0;
	if (!RM_GltfName (name, label, sizeof(label)))
		_snprintf (label, sizeof(label), "%s", name);
	label[sizeof(label) - 1] = 0;
	_snprintf (props, sizeof(props), "%s.props", name);
	props[sizeof(props) - 1] = 0;
	for (m = 0; m < rm->num_mats; m++)
	{
		const rm_matprops_t	*mp = &rm->mats[m];
		const rm_material_t	*mat = (rm->gltf && m > 0 && m <= rm->num_materials) ? &rm->materials[m - 1] : NULL;
		const char			*mn = mp->name[0] ? mp->name : "(unnamed)";
		int					used = 0, errs_before = errs;

		for (k = 0; k < rm->num_meshes; k++)
			if (rm->meshes[k].mat == m)
				used = 1;
		if (!used)
			continue;
		if (mp->shading != RMP_SHADING_PBR || !rm->gltf)
		{
			if (mat && (mat->has_nrm || mat->has_occ) && !mp->pbr_off)
			{
				RM_Diag (RMD_ERROR, label, 0, "material '%s': its %s shading = pbr: set extras.kingpin.shading to \"pbr\" on the material (or `shading = pbr` in %s), or remove the map",
					mn, mat->has_nrm && mat->has_occ ? "normalTexture and occlusionTexture need" : mat->has_nrm ? "normalTexture needs" : "occlusionTexture needs", props);
				errs++;
			}
			continue;
		}
		if (SETANY (mp, RMK_SKIN) && mp->skin == RMP_SKIN_ENGINE)
		{
			RM_Diag (RMD_ERROR, label, 0, "material '%s': skin = engine cannot be drawn with shading = pbr (the original's skins are 1999 display art with the intensity doubling in them): write skin = embedded or skin = PATH in %s, or remove the line", mn, props);
			errs++;
		}
		if (SETANY (mp, RMK_REFLECTION) && mp->reflection != RMP_REFL_NONE)
		{
			RM_Diag (RMD_ERROR, label, 0, "material '%s': reflection is not drawn with shading = pbr (the base colour's alpha is glTF alpha): remove the line from the .props (or write reflection = none)", mn);
			errs++;
		}
		for (i = 0; i < 3; i++)
		{
			static const int	keys[3] = { RMK_SPECULAR, RMK_SPEC_FLOOR, RMK_ENV_GAIN };
			static const char	*names[3] = { "specular", "specular floor", "env gain" };

			if (SETANY (mp, keys[i]))
			{
				RM_Diag (RMD_ERROR, label, 0, "material '%s': `%s` belongs to the retail highlight; with shading = pbr the highlight comes from metallic and roughness: remove the line from the .props", mn, names[i]);
				errs++;
			}
		}
		if (mp->skin == RMP_SKIN_PATH && Props_ImageHasTexScale (mp->skin_path))
		{
			RM_Diag (RMD_ERROR, label, 0, "material '%s': the .props of %s sets texture scale, but that image is the base colour of a pbr material (uploaded as sRGB with vid_gamma only): remove texture scale", mn, mp->skin_path);
			errs++;
		}
		for (k = 0; k < mp->num_skinvars; k++)
			if (Props_ImageHasTexScale (mp->skinvars[k].path))
			{
				RM_Diag (RMD_ERROR, label, 0, "material '%s': the .props of %s sets texture scale, but that image is the base colour of a pbr material (uploaded as sRGB with vid_gamma only): remove texture scale", mn, mp->skinvars[k].path);
				errs++;
			}
		// the notes (never an error; only for a material without errors): what the base colour is and how it is uploaded; the normal map's convention
		if (errs != errs_before)
			continue;
		RM_Diag (RMD_NOTE, label, 0, "material '%s' (shading = pbr): base colour %s; sRGB, vid_gamma applies, intensity does not", mn,
			mp->skin == RMP_SKIN_PATH ? mp->skin_path : (mat && (mat->image_ofs >= 0 || mat->src_ptr[RM_TEX_BASE] || mat->src_path[RM_TEX_BASE][0])) ? "= the glTF baseColorTexture" : "= the baseColorFactor alone");
		if (mat && mat->has_nrm)
			RM_Diag (RMD_NOTE, label, 0, "material '%s': the normal map is read as OpenGL / +Y up, as glTF specifies (a DirectX map shows its dents inverted)", mn);
	}
	if (rm->gltf && rm->props.pbr_any)
	{
		if (rm->props.dir_set && rm->props.directional == RMP_DIR_VERTEX3)
		{
			RM_Diag (RMD_ERROR, label, 0, "`lighting directional = vertex3` with a pbr material (one colour for the whole model is not a light set): remove the line from %s or write lights", props);
			errs++;
		}
		if (rm->bad_normals)
		{
			RM_Diag (RMD_ERROR, label, 0, "%i NORMAL value(s) are zero, not finite or not of unit length (1 +- 0.01), first: %s; a model with a pbr material is lit by its normals as they are: export normalised normals", rm->bad_normals, rm->bad_normal_msg);
			errs++;
		}
		if (rm->zero_uv_tris)
			RM_Diag (RMD_WARN, label, 0, "%i triangle(s) under a normal map have zero texture coordinate area: their tangent space is undefined (they are lit as if flat)", rm->zero_uv_tris);
		// the tangents of a model with a pbr normal map
		if (RM_PbrNeedsTangents (rm))
		{
			if (rm->tan_nodelta)
				RM_Diag (RMD_WARN, label, 0, "morph targets move the normals but carry no TANGENT deltas: the tangents of the base pose are kept (glTF 2.0 3.7.2.2), so parts that rotate will be lit wrongly; use a skeleton, or export tangent deltas");
			if (rm->tan_generated)
			{
				char	sp[80] = "";

				if (rm->tan_split)
					_snprintf (sp, sizeof(sp) - 1, ", %i vertices split where the tangents of one vertex differ", rm->tan_split);
				RM_Diag (RMD_NOTE, label, 0, "tangents generated with MikkTSpace%s (export TANGENT for exact agreement with the bake)", sp);
			}
		}
	}
	return errs;
}

int RM_PbrNeedsTangents (const rmodel_t *rm)
{
	int		m, k;

	if (!rm->gltf || !rm->mats || !rm->props.pbr_any)
		return 0;
	for (m = 1; m < rm->num_mats && m <= rm->num_materials; m++)
		if (rm->mats[m].shading == RMP_SHADING_PBR && rm->materials[m - 1].has_nrm)
			for (k = 0; k < rm->num_meshes; k++)
				if (rm->meshes[k].mat == m)
					return 1;
	return 0;
}

int RM_PbrImageCheck (const char *label, const char *matname, int slot, const byte *rgba, int w, int h)
{
	char	msg[240];

	if (slot == RM_TEX_NORMAL && RM_NormalMapCheck (rgba, w, h, msg, sizeof(msg)))
	{
		RM_Diag (RMD_ERROR, label, 0, "material '%s': normalTexture: %s", matname, msg);
		return 1;
	}
	if (slot == RM_TEX_MR && RM_MrSingleChannel (rgba, w, h))
		RM_Diag (RMD_WARN, label, 0, "material '%s': the metallicRoughnessTexture has G = B in every texel: a single-channel map? (glTF reads roughness from G and metallic from B)", matname);
	return 0;
}

int RM_PropsHasPbr (const rm_propset_t *set)
{
	int		i;

	for (i = 0; i < set->num; i++)
		if (set->lines[i].key == RMK_SHADING && set->lines[i].ival == RMP_SHADING_PBR)
			return set->lines[i].line;
	return 0;
}
