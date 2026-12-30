/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2026 The Community Kingpin contributors

This program is free software; you can redistribute it and/or
modify it under the terms of the GNU General Public License
as published by the Free Software Foundation; either version 2
of the License, or (at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  

See the GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place - Suite 330, Boston, MA  02111-1307, USA.

*/
// models.c -- model loading and caching

#define R_LOG_AREA	LA_MODEL		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_bspx.h"
#include "gl_flashlight.h"
#include "gl_wnorm.h"
#include "gl_prof.h"
#include "gl_rmodel.h"
#include "gl_core.h"
#include "gl_rmgpu.h"
#include "gl_crash.h"
#include "gl_imgdec.h"
#include "../engine/qcommon/kp_entcolor.h"

model_t	*loadmodel;
int		modfilelen;

static void Mod_LoadSpriteModel (model_t *mod, void *buffer);
static void Mod_LoadBrushModel (model_t *mod, void *buffer);
static void Mod_LoadAliasModel (model_t *mod, void *buffer);
static void Mod_LoadAliasModelEx (model_t *mod, void *buffer, byte *gonly, int gonlylen, int gkind);
static void Mod_DiscardRefused (void);

byte	*mod_novis;
int		mod_novis_cap;

// The known models live in blocks that are added as the table grows and are not moved or freed before shutdown, so
// a model_t pointer the client holds stays valid however many models are registered. Slot 0 is the world.
#define	MOD_BLOCK_MODELS	64

static model_t	**mod_blocks;
static int		mod_numknown;		// slots in use (some may be empty)

// the inline * models from the current map are kept seperate
model_t	*mod_inline;
int		mod_maxinline;

// KPX: per-map "_color" lookup table parsed directly from LUMP_ENTITIES
static kp_entcolor_table_t	r_entcolors;

void R_EntColor_Clear (void)
{
	KP_EntColor_Free (&r_entcolors);
}

int R_EntColor_ForBrush (const struct model_s *model, float out_rgb[3])
{
	const model_t *m = (const model_t *)model;
	int sub;

	if (!r_entity_color || !r_entity_color->value || !m || !mod_inline || !out_rgb)
		return 0;
	if (m < mod_inline || m >= mod_inline + mod_maxinline)
		return 0;
	sub = (int)(m - mod_inline);
	return KP_EntColor_MatchSubmodel (&r_entcolors, sub, out_rgb);
}

int R_EntColor_ForEntity (const entity_t *ent, float out_rgb[3])
{
	const model_t *m;

	if (!r_entity_color || !r_entity_color->value || !ent || !out_rgb)
		return 0;
	if (ent->flags & (RF_WEAPONMODEL | RF_VIEWERMODEL | RF_DEPTHHACK | RF_SHELL_MASK))
		return 0;
	m = (const model_t *)ent->model;
	return KP_EntColor_MatchPoint (&r_entcolors, ent->origin, ent->oldorigin,
		m ? m->name : "", (const void *)m, r_framecount, out_rgb);
}

int R_EntColor_ForBeam (const entity_t *ent, float out_rgb[3])
{
	if (!r_entity_color || !r_entity_color->value || !ent || !out_rgb)
		return 0;
	return KP_EntColor_MatchBeam (&r_entcolors, ent->origin, out_rgb);
}

int R_EntColor_ForEmitter (const float origin[3], int is_fire, float out_rgb[3])
{
	if (!r_entity_color || !r_entity_color->value || !origin || !out_rgb)
		return 0;
	return KP_EntColor_MatchEmitter (&r_entcolors, origin, is_fire, out_rgb);
}

int R_EntColor_ForWeather (const float origin[3], float out_rgb[3])
{
	if (!r_entity_color || !r_entity_color->value || !origin || !out_rgb)
		return 0;
	return KP_EntColor_MatchWeather (&r_entcolors, origin, out_rgb);
}

int R_EntColor_HasWeather (void)
{
	return (r_entity_color && r_entity_color->value && r_entcolors.num_weather > 0) ? 1 : 0;
}

/*
===============
Mod_Slot

The model in a slot of the table (slot < mod_numknown)
===============
*/
static model_t *Mod_Slot (int slot)
{
	return &mod_blocks[slot / MOD_BLOCK_MODELS][slot % MOD_BLOCK_MODELS];
}

/*
===============
Mod_KnownModel

The model in a slot of the table, or NULL past the last one: for walking every model
===============
*/
model_t *Mod_KnownModel (int slot)
{
	if (slot < 0 || slot >= mod_numknown)
		return NULL;
	return Mod_Slot (slot);
}

/*
===============
Mod_NewSlot

Takes the next slot of the table, adding a block when the last one is full
===============
*/
static model_t *Mod_NewSlot (void)
{
	if (mod_numknown % MOD_BLOCK_MODELS == 0)
	{
		int		numBlocks = mod_numknown / MOD_BLOCK_MODELS;

		mod_blocks = R_Realloc (mod_blocks, (numBlocks + 1) * sizeof(*mod_blocks), "Mod_NewSlot");
		mod_blocks[numBlocks] = R_Calloc (MOD_BLOCK_MODELS, sizeof(model_t), "Mod_NewSlot");
	}
	return Mod_Slot (mod_numknown++);
}

int		registration_sequence;

static qboolean	mod_is_qbsp;

static void Mod_EnsureVisBuffer (byte **buf, int *cap, int clusters, int leafcount, int fill)
{
	int	n = clusters > leafcount ? clusters : leafcount;
	int	need;

	if (n < 1)
		n = 1;
	need = ((n + 31) >> 5) * 4;
	if (need <= *cap && *buf)
		return;
	free (*buf);
	*buf = (byte *)malloc ((size_t)need);
	if (!*buf)
		ri.Sys_Error (ERR_FATAL, "Mod_EnsureVisBuffer: out of memory");
	memset (*buf, fill, (size_t)need);
	*cap = need;
}

/*
===============
Mod_PointInLeaf
===============
*/
mleaf_t *Mod_PointInLeaf (vec3_t p, model_t *model)
{
	mnode_t		*node;
	float		d;
	cplane_t	*plane;
	
	if (!model || !model->nodes)
		ri.Sys_Error (ERR_DROP, "Mod_PointInLeaf: bad model");

	node = model->nodes;
	while (1)
	{
		if (node->contents != -1)
			return (mleaf_t *)node;
		plane = node->plane;
		d = DotProduct (p,plane->normal) - plane->dist;
		if (d > 0)
			node = node->children[0];
		else
			node = node->children[1];
	}
	
	return NULL;	// never reached
}


/*
===================
Mod_DecompressVis
===================
*/
byte *Mod_DecompressVis (byte *in, model_t *model)
{
	static byte	*decompressed;
	static int	decomp_cap;
	int		c;
	byte	*out, *inend;
	int		row;

	Mod_EnsureVisBuffer (&decompressed, &decomp_cap, model->vis ? model->vis->numclusters : 1, model->numleafs, 0);
	row = (model->vis->numclusters+7)>>3;	
	out = decompressed;
	inend = (byte *)model->vis + model->vissize;

	if (!in)
	{	// no vis info, so make all visible
		while (row)
		{
			*out++ = 0xff;
			row--;
		}
		return decompressed;		
	}

	// the rows are inside the lump and as long as the clusters need; what runs out is left not visible
	do
	{
		if (in >= inend)
			break;
		if (*in)
		{
			*out++ = *in++;
			continue;
		}
		if (inend - in < 2)
			break;

		c = in[1];
		in += 2;
		if (c > row - (out - decompressed))
			c = row - (int)(out - decompressed);
		while (c)
		{
			*out++ = 0;
			c--;
		}
	} while (out - decompressed < row);
	while (out - decompressed < row)
		*out++ = 0;
	
	return decompressed;
}

/*
==============
Mod_ClusterPVS
==============
*/
byte *Mod_ClusterPVS (int cluster, model_t *model)
{
	if (cluster < 0 || !model->vis || cluster >= model->vis->numclusters)
	{
		Mod_EnsureVisBuffer (&mod_novis, &mod_novis_cap, model && model->vis ? model->vis->numclusters : MAX_MAP_LEAFS, model ? model->numleafs : MAX_MAP_LEAFS, 0xff);
		return mod_novis;
	}
	return Mod_DecompressVis ( (byte *)model->vis + model->vis->bitofs[cluster][DVIS_PVS],
		model);
}


//===============================================================================

// the modellist mark of an MD2 / MDX model: H its file has sub-unit positions (HD frames), D r_dewobble smoothed them
static char Mod_ListMark (const model_t *mod)
{
	const rmodel_t	*rm = mod->type == mod_alias ? mod->rm : NULL;

	if (!rm || rm->gltf || !rm->fpos)
		return ' ';
	return rm->dewobbled ? 'D' : 'H';
}

/*
================
Mod_Modellist_f
================
*/
void Mod_Modellist_f (void)
{
	int		i;
	model_t	*mod;
	int		total;

	total = 0;
	Mod_DiscardRefused ();
	R_Printf (PRINT_ALL,"Loaded models:\n");
	for (i = 0; (mod = Mod_KnownModel (i)) != NULL; i++)
	{
		if (!mod->name[0])
			continue;
		R_Printf (PRINT_ALL, "%c %8i : %s\n", Mod_ListMark (mod), mod->extradatasize, mod->name);
		total += mod->extradatasize;
	}
	R_Printf (PRINT_ALL, "Total resident: %i\n", total);
}

/*
===============
Mod_Init
===============
*/
void Mod_Init (void)
{
	Mod_EnsureVisBuffer (&mod_novis, &mod_novis_cap, MAX_MAP_LEAFS, MAX_MAP_LEAFS, 0xff);
}



/* Bounded negative cache for missing non-crash Mod_ForName lookups (e.g. absent
 * players/<model>/w_*.mdx probed on every CL_LoadClientinfo). Cleared on map
 * registration, Mod_FreeAll, and Mod_Shutdown. */
#define MOD_NEGCACHE_SIZE	256

typedef struct
{
	char		name[MAX_QPATH];
	unsigned	hash;
} mod_negcache_entry_t;

static mod_negcache_entry_t	mod_negcache[MOD_NEGCACHE_SIZE];
static int					mod_negcache_count = 0;
static int					mod_negcache_next = 0;

static unsigned Mod_NegCacheHash (const char *name)
{
	unsigned h = 2166136261u;
	while (*name)
	{
		unsigned char c = (unsigned char)*name++;
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		h ^= c;
		h *= 16777619u;
	}
	return h;
}

static qboolean Mod_NegCacheFind (const char *name)
{
	unsigned	h;
	int			i;

	if (!name || !name[0] || mod_negcache_count <= 0)
		return false;
	h = Mod_NegCacheHash (name);
	for (i = 0; i < mod_negcache_count; i++)
	{
		if (mod_negcache[i].hash == h && !Q_stricmp (mod_negcache[i].name, (char *)name))
			return true;
	}
	return false;
}

static void Mod_NegCacheAdd (const char *name)
{
	unsigned	h;
	int			i, slot;
	size_t		len;

	if (!name || !name[0])
		return;
	len = strlen (name);
	if (len >= MAX_QPATH)
		return;
	h = Mod_NegCacheHash (name);
	for (i = 0; i < mod_negcache_count; i++)
	{
		if (mod_negcache[i].hash == h && !Q_stricmp (mod_negcache[i].name, (char *)name))
			return;
	}
	if (mod_negcache_count < MOD_NEGCACHE_SIZE)
	{
		slot = mod_negcache_count++;
	}
	else
	{
		slot = mod_negcache_next;
		mod_negcache_next = (mod_negcache_next + 1) % MOD_NEGCACHE_SIZE;
	}
	memcpy (mod_negcache[slot].name, name, len + 1);
	mod_negcache[slot].hash = h;
}

void Mod_ClearNegCache (void)
{
	mod_negcache_count = 0;
	mod_negcache_next = 0;
}

/*
==================
Mod_ForName

Loads in a model for the given name
==================
*/
static model_t *Mod_ForName_ (char *name, qboolean crash);
model_t *Mod_ForName (char *name, qboolean crash)
{
	model_t	*m, *r;
	int		i, known = 0;
	double	t0;

	if (!Lag_Active () || !name || !name[0] || name[0] == '*')
		return Mod_ForName_ (name, crash);
	for (i = 0; (m = Mod_KnownModel (i)) != NULL; i++)
		if (m->name[0] && !strcmp (m->name, name))
		{
			known = 1;
			break;
		}
	if (known || (!crash && Mod_NegCacheFind (name)))
		return Mod_ForName_ (name, crash);
	t0 = Prof_NowMs ();
	PROF_BEGIN (PROF_MODLOAD);
	r = Mod_ForName_ (name, crash);
	PROF_END (PROF_MODLOAD);
	PROF_COUNT (PROFC_MODEL_LOADS, 1);
	Lag_Event ("model", name, Prof_NowMs () - t0);
	return r;
}

/*
===============
Mod_DiscardRefused

A load that a loader refuses leaves the model's slot (named, no size recorded) and the file's block taken, because the
refusal does not return. Whatever asks for models next gives them back first, so that a refused model is not found as loaded.
A map refused while one of its lumps was copied (Mod_LumpItems) leaves the copy too.
===============
*/
static model_t	*mod_loading;			// the model of a load that has not finished
static void		*mod_loadingfile;		// its file, until a loader takes it over
static void		*mod_lumpcopy;			// the map lump being loaded, copied when it does not start on a 4-byte boundary

static void Mod_FreeLumpCopy (void)
{
	free (mod_lumpcopy);
	mod_lumpcopy = NULL;
}

static void Mod_DiscardRefused (void)
{
	model_t		*model = mod_loading;

	if (!model)
		return;
	mod_loading = NULL;
	if (mod_loadingfile)
		ri.FS_FreeFile (mod_loadingfile);
	mod_loadingfile = NULL;
	Mod_FreeLumpCopy ();
	Mod_Free (model);
}

static model_t *Mod_ForName_ (char *name, qboolean crash)
{
	model_t		*model;
	unsigned	*fileData;
	int			inlineNum, slot, gltfLen, nameLen;

	Mod_DiscardRefused ();
	if (!name || !name[0])
		ri.Sys_Error (ERR_DROP, "Mod_ForName: NULL name");

	// "*N" names a submodel of the current world
	if (name[0] == '*')
	{
		inlineNum = atoi (name+1);
		if (inlineNum < 1 || !r_worldmodel || inlineNum >= r_worldmodel->numsubmodels)
			ri.Sys_Error (ERR_DROP, "bad inline model number");
		return &mod_inline[inlineNum];
	}

	// already loaded
	for (slot = 0; (model = Mod_KnownModel (slot)) != NULL; slot++)
	{
		if (!model->name[0])
			continue;
		if (!strcmp (model->name, name))
			return model;
	}

	if (!crash && Mod_NegCacheFind (name))
		return NULL;

	// take the first empty slot, or grow the table by one
	for (slot = 0; (model = Mod_KnownModel (slot)) != NULL; slot++)
	{
		if (!model->name[0])
			break;
	}
	if (!model)
		model = Mod_NewSlot ();
	strncpy (model->name, name, sizeof(model->name) - 1);
	model->name[sizeof(model->name) - 1] = 0;

	CR_Asset (model->name);
	mod_loading = model;
	mod_loadingfile = NULL;
	modfilelen = ri.FS_LoadFile (model->name, (void **)&fileData);
	if (!fileData)
	{
		// a model that exists only as X.glb, X.gltf or X.md3
		int		repKind = 0;
		byte	*gltfData = RM_FindReplacementOnly (model->name, &gltfLen, &repKind);

		if (gltfData)
		{
			loadmodel = model;
			modfilelen = gltfLen;
			Mod_LoadAliasModelEx (model, NULL, gltfData, gltfLen, repKind);		// frees gltfData
			loadmodel->extradatasize = Hunk_End ();
			mod_loading = NULL;
			return model;
		}
		if (crash)
			ri.Sys_Error (ERR_DROP, "Mod_NumForName: %s not found", model->name);
		Mod_NegCacheAdd (model->name);
		memset (model->name, 0, sizeof(model->name));
		mod_loading = NULL;
		return NULL;
	}

	loadmodel = model;

	// a glTF file named directly
	nameLen = strlen (model->name);
	if ((nameLen > 4 && !Q_stricmp (model->name + nameLen - 4, ".glb"))
		|| (nameLen > 5 && !Q_stricmp (model->name + nameLen - 5, ".gltf")))
	{
		Mod_LoadAliasModelEx (model, NULL, (byte *)fileData, modfilelen,
			!Q_stricmp (model->name + nameLen - 4, ".glb") ? RM_REP_GLB : RM_REP_GLTF);		// frees fileData
		loadmodel->extradatasize = Hunk_End ();
		mod_loading = NULL;
		return model;
	}

	// a Quake III MD3 file named directly (or found by its magic number): an MD3-only model
	if (modfilelen >= 4 && LittleLong (*(unsigned *)fileData) == IDMD3HEADER)
	{
		Mod_LoadAliasModelEx (model, NULL, (byte *)fileData, modfilelen, RM_REP_MD3);		// frees fileData
		loadmodel->extradatasize = Hunk_End ();
		mod_loading = NULL;
		return model;
	}

	// pick the loader from the file's magic number; a file shorter than the number has none
	mod_loadingfile = fileData;
	switch (modfilelen >= 4 ? LittleLong (*(unsigned *)fileData) : 0)
	{
	case IDALIASHEADER:
	case IDMDXHEADER:
		Mod_LoadAliasModel (model, fileData);		// starts its own hunk
		break;

	case IDSPRITEHEADER:
		loadmodel->extradata = Hunk_Begin (0x10000);
		Mod_LoadSpriteModel (model, fileData);
		break;

	case IDBSPHEADER:
	case IDQBSPHEADER:
	{
		int		is_qbsp = (LittleLong(*(unsigned *)fileData) == IDQBSPHEADER);
		size_t	min_hsize = (size_t)0x1800000 * (sizeof (void *) / 4) + (size_t)modfilelen;
		size_t	hsize;

		if (is_qbsp && !(kp_extlimits_world && kp_extlimits_world->value != 0))
		{
			ri.FS_FreeFile (fileData);
			mod_loadingfile = NULL;
			ri.Sys_Error (ERR_DROP, "Mod_NumForName: %s uses QBSP extended format (enable kp_extlimits_world 1)", model->name);
		}
		// 24 MB on 32-bit (48 MB on 64-bit) + modfilelen floor, scaling up to 512 MB for large QBSP maps
		hsize = (size_t)modfilelen * 8 + (32u << 20);
		if (hsize < min_hsize)
			hsize = min_hsize;
		if (hsize > (512u << 20))
			hsize = (512u << 20);
		loadmodel->extradata = Hunk_Begin ((int)hsize);
		Mod_LoadBrushModel (model, fileData);
		break;
	}

	default:
		ri.Sys_Error (ERR_DROP, "Mod_NumForName: unknown fileid for %s", model->name);
		break;
	}

	loadmodel->extradatasize = Hunk_End ();

	ri.FS_FreeFile (fileData);
	mod_loadingfile = NULL;
	mod_loading = NULL;

	return model;
}

/*
===============================================================================

					BRUSHMODEL LOADING

===============================================================================
*/

byte	*mod_base;

/*
=================
Mod_LumpFits

A lump (offset and length in native byte order) of a file filesize bytes long: inside the file and a whole number of
items of size bytes. The overlay checks the lumps it reads with this before the map's own loaders run.
=================
*/
qboolean Mod_LumpFits (int fileofs, int filelen, int size, int filesize)
{
	return fileofs >= 0 && filelen >= 0 && fileofs <= filesize - filelen && !(filelen % size);
}


/*
=================
Mod_LumpItems

The count items of size bytes in a lump of the map being loaded (modfilelen: the file's length). A lump that is not inside
the file, is not a whole number of items, or holds more than max items (what: of these) refuses the map. Records (items of
more than one byte) at an offset that is not a multiple of 4, as some community maps have them, are returned in a copy,
kept until the next call or the end of the load.
=================
*/
static void *Mod_LumpItems (const lump_t *l, int size, int max, const char *what, int *count)
{
	int		limit = max;

	Mod_FreeLumpCopy ();
	if (mod_is_qbsp || (kp_extlimits_world && kp_extlimits_world->value != 0))
	{
		int	ext = (size == 1) ? KPX_MAX_MAP_VISIBILITY : KPX_MAX_MAP_LUMP_ELEMS;
		if (ext > limit)
			limit = ext;
	}
	if (!Mod_LumpFits (l->fileofs, l->filelen, size, modfilelen))
		ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: funny lump size in %s", loadmodel->name);
	*count = l->filelen / size;
	if (*count > limit)
		ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: too many %s in %s: %i", what, loadmodel->name, *count);
	if (size > 1 && *count && (l->fileofs & 3))
	{
		mod_lumpcopy = malloc (l->filelen);
		if (!mod_lumpcopy)
			ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: no memory for the %s of %s", what, loadmodel->name);
		memcpy (mod_lumpcopy, mod_base + l->fileofs, l->filelen);
		return mod_lumpcopy;
	}
	return mod_base + l->fileofs;
}


/*
=================
Mod_LoadLighting
=================
*/
void Mod_LoadLighting (lump_t *l, const dheader_t *header)
{
	int			size;
	const byte	*dlm = NULL;
	int			dlm_len = 0;
	int			max_bytes = 4 * MAX_MAP_LIGHTING;

	// IBSP maps compiled with BSPX DECOUPLED_LM store fine lightmaps inside LUMP_LIGHTING
	// (often 4x-16x larger than vanilla lighting); lift the 8 MB IBSP cap even when kp_extlimits_world is 0.
	if (header && BSPX_FindLump (mod_base, modfilelen, header, DLM_NAME, &dlm, &dlm_len, NULL, 0) > 0)
		max_bytes = 64 << 20;

	// the lump is inside the file, and two copies of it fit the map's hunk
	Mod_LumpItems (l, 1, max_bytes, "lighting bytes", &size);
	if (!l->filelen)
	{
		loadmodel->lightdata = NULL;
		loadmodel->lightsize = 0;
		loadmodel->orig_lightdata = NULL;
		return;
	}
	// the lighting twice: the second copy is the map's light, which light paint leaves alone (R_LightPoint reads it)
	loadmodel->lightdata = Hunk_Alloc (2 * l->filelen);
	loadmodel->lightsize = l->filelen;
	loadmodel->orig_lightdata = loadmodel->lightdata + l->filelen;
	memcpy (loadmodel->lightdata, mod_base + l->fileofs, l->filelen);
	memcpy (loadmodel->orig_lightdata, mod_base + l->fileofs, l->filelen);
}


/*
=================
Mod_LoadVisibility
=================
*/
void Mod_LoadVisibility (lump_t *l)
{
	int		i, size, j;

	Mod_LumpItems (l, 1, MAX_MAP_VISIBILITY, "visibility bytes", &size);
	loadmodel->vissize = size;
	if (!size)
	{
		loadmodel->vis = NULL;
		return;
	}
	if (size < (int)sizeof(int))
		ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: funny visibility lump in %s", loadmodel->name);
	loadmodel->vis = Hunk_Alloc ( l->filelen);	
	memcpy (loadmodel->vis, mod_base + l->fileofs, l->filelen);

	// the table of offsets (one pair per cluster) and the rows it points to are inside the lump
	loadmodel->vis->numclusters = LittleLong (loadmodel->vis->numclusters);
	{
		int	max_clusters = (mod_is_qbsp || (kp_extlimits_world && kp_extlimits_world->value != 0)) ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_LEAFS;
		if (loadmodel->vis->numclusters < 0 || loadmodel->vis->numclusters > max_clusters
			|| loadmodel->vis->numclusters > (size - (int)sizeof(int)) / (int)sizeof(loadmodel->vis->bitofs[0]))
			ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad cluster count %i in %s", loadmodel->vis->numclusters, loadmodel->name);
	}
	for (i=0 ; i<loadmodel->vis->numclusters ; i++)
	{
		for (j=0 ; j<2 ; j++)
		{
			loadmodel->vis->bitofs[i][j] = LittleLong (loadmodel->vis->bitofs[i][j]);
			if (loadmodel->vis->bitofs[i][j] < 0 || loadmodel->vis->bitofs[i][j] >= size)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad visibility offset %i in %s", loadmodel->vis->bitofs[i][j], loadmodel->name);
		}
	}
}


/*
=================
Mod_LoadVertexes
=================
*/
void Mod_LoadVertexes (lump_t *l)
{
	dvertex_t	*in;
	mvertex_t	*out;
	int			i, count;

	in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_VERTS, "vertexes", &count);
	out = Hunk_Alloc ( count*sizeof(*out));	

	loadmodel->vertexes = out;
	loadmodel->numvertexes = count;

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		out->position[0] = LittleFloat (in->point[0]);
		out->position[1] = LittleFloat (in->point[1]);
		out->position[2] = LittleFloat (in->point[2]);
	}
}

/*
=================
RadiusFromBounds
=================
*/
float RadiusFromBounds (vec3_t mins, vec3_t maxs)
{
	int		i;
	vec3_t	corner;

	for (i=0 ; i<3 ; i++)
	{
		corner[i] = fabs(mins[i]) > fabs(maxs[i]) ? fabs(mins[i]) : fabs(maxs[i]);
	}

	return VectorLength (corner);
}


/*
=================
Mod_LoadSubmodels
=================
*/
void Mod_LoadSubmodels (lump_t *l)
{
	dmodel_t	*in;
	mmodel_t	*out;
	int			i, j, count;

	in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_MODELS, "models", &count);
	if (count < 1)
		ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: no models in %s", loadmodel->name);
	out = Hunk_Alloc ( count*sizeof(*out));	

	loadmodel->submodels = out;
	loadmodel->numsubmodels = count;

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		for (j=0 ; j<3 ; j++)
		{	// spread the mins / maxs by a pixel
			out->mins[j] = LittleFloat (in->mins[j]) - 1;
			out->maxs[j] = LittleFloat (in->maxs[j]) + 1;
			out->origin[j] = LittleFloat (in->origin[j]);
		}
		out->radius = RadiusFromBounds (out->mins, out->maxs);
		out->headnode = LittleLong (in->headnode);
		out->firstface = LittleLong (in->firstface);
		out->numfaces = LittleLong (in->numfaces);
	}
}

/*
=================
Mod_LoadEdges
=================
*/
void Mod_LoadEdges (lump_t *l)
{
	medge_t *out;
	int 	i, count;

	if (mod_is_qbsp)
	{
		dedge_q_t *in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_EDGES, "edges", &count);

		out = Hunk_Alloc ( (count + 1) * sizeof(*out));

		loadmodel->edges = out;
		loadmodel->numedges = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			out->v[0] = (unsigned int)LittleLong(in->v[0]);
			out->v[1] = (unsigned int)LittleLong(in->v[1]);
			if (out->v[0] >= (unsigned int)loadmodel->numvertexes || out->v[1] >= (unsigned int)loadmodel->numvertexes)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad vertex number in edge %i of %s", i, loadmodel->name);
		}
	}
	else
	{
		dedge_t *in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_EDGES, "edges", &count);

		out = Hunk_Alloc ( (count + 1) * sizeof(*out));

		loadmodel->edges = out;
		loadmodel->numedges = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			out->v[0] = (unsigned short)LittleShort(in->v[0]);
			out->v[1] = (unsigned short)LittleShort(in->v[1]);
			if (out->v[0] >= (unsigned int)loadmodel->numvertexes || out->v[1] >= (unsigned int)loadmodel->numvertexes)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad vertex number in edge %i of %s", i, loadmodel->name);
		}
	}
}

/*
=================
Mod_LoadTexinfo
=================
*/

// gl_test_specular 1: the textures (matched anywhere in the name) that get the specular flag
static const char	*spec_alpha_names[] =
{
	"bricks/b_sr_v26",
	"bricks/b_sr_v27",
	"bricks/b_sr_v30",
	"bricks/b_sr_v31",
	"floors/dr_sr_v1",
	"props/w_sr_m6d",
	"props/w_sr_m6e",
	"pvglass/pv_g10",
	"wood/wd_st_m3",
};

// the specular flag (0x400) that gl_test_specular adds to a texture
static int Mod_TestSpecular (int surfFlags, const char *textureName)
{
	int		testLevel, nameNum, notChosen;

	testLevel = (int)gl_test_specular->value;
	if (!testLevel)
		return surfFlags;

	if (testLevel == 1)
	{
		for (nameNum = 0; nameNum < sizeof(spec_alpha_names) / sizeof(spec_alpha_names[0]); nameNum++)
		{
			if (strstr (textureName, spec_alpha_names[nameNum]))
			{
				surfFlags |= SURF_SPECULAR;
				break;
			}
		}
		return surfFlags;
	}

	notChosen = 0;
	if (surfFlags & SURF_METAL)
	{
		if (surfFlags & (SURF_SEE_THROUGH | SURF_NOLIGHTMAP))
			notChosen = 1;
		else
			surfFlags |= SURF_SPECULAR;
	}
	else
	{
		if ((surfFlags & (SURF_SEE_THROUGH | SURF_NOLIGHTMAP)) || (gl_test_specular->value != 3.0f && !strstr (textureName, "metals/")))
			notChosen = 1;
		else
			surfFlags |= SURF_SPECULAR;
	}

	// level 4 and up also takes most of the rest
	if (notChosen && testLevel >= 4 && !(surfFlags & (SURF_ALPHA | SURF_NOLIGHTMAP)))
		surfFlags |= SURF_SPECULAR;

	return surfFlags;
}

typedef struct
{
	unsigned long long	*slots;
	int					mask;
} mod_texlog_set_t;

static void Mod_TexLogInit (mod_texlog_set_t *s, int expected)
{
	int	cap = 64;

	if (expected < 16)
		expected = 16;
	while (cap < expected * 4 && cap < (1 << 20))
		cap <<= 1;
	s->slots = (unsigned long long *)calloc ((size_t)cap, sizeof(*s->slots));
	s->mask = s->slots ? (cap - 1) : 0;
}

static unsigned long long Mod_TexLogHash (unsigned kind, const char *name)
{
	unsigned long long	h = 14695981039346656037ull ^ ((unsigned long long)kind * 1099511628211ull);

	while (*name)
	{
		unsigned char c = (unsigned char)*name++;
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c + ('a' - 'A'));
		h = (h ^ (unsigned long long)c) * 1099511628211ull;
	}
	return h ? h : 1ull;
}

static int Mod_TexLogHas (const mod_texlog_set_t *s, unsigned kind, const char *name)
{
	unsigned long long	h;
	int					i, step;

	if (!s->slots)
		return 0;
	h = Mod_TexLogHash (kind, name);
	i = (int)(h & (unsigned long long)s->mask);
	for (step = 0; step <= s->mask; step++)
	{
		if (s->slots[i] == h)
			return 1;
		if (!s->slots[i])
			return 0;
		i = (i + 1) & s->mask;
	}
	return 0;
}

static int Mod_TexLogOnce (mod_texlog_set_t *s, unsigned kind, const char *name)
{
	unsigned long long	h;
	int					i, step;

	if (!s->slots)
		return 1;
	h = Mod_TexLogHash (kind, name);
	i = (int)(h & (unsigned long long)s->mask);
	for (step = 0; step <= s->mask; step++)
	{
		if (s->slots[i] == h)
			return 0;
		if (!s->slots[i])
		{
			s->slots[i] = h;
			return 1;
		}
		i = (i + 1) & s->mask;
	}
	return 1;
}

/* Mark texinfo entries referenced by any rendered face (plus their animation chains).
 * Unreferenced brushside-only texinfos (e.g. ericw-tools common/hint 0x100, common/skip 0x200,
 * clip/origin) never get rendered and must not trigger missing-texture loads or collide with
 * Kingpin's rendered SURF_BURNT (0x100) flag. */
static byte *Mod_MarkUsedTexinfo (const lump_t *faceLump, const texinfo_t *texSrc, int texCount)
{
	byte	*used;
	size_t	recSize = mod_is_qbsp ? sizeof(dface_q_t) : sizeof(dface_t);
	int		faceCount, i;

	if (!faceLump || texCount <= 0 || faceLump->filelen < 0 || (size_t)faceLump->filelen % recSize != 0)
		return NULL;
	used = (byte *)calloc ((size_t)texCount, 1);
	if (!used)
		return NULL;
	faceCount = (int)((size_t)faceLump->filelen / recSize);
	for (i = 0; i < faceCount; i++)
	{
		int	ti;
		if (mod_is_qbsp)
		{
			dface_q_t	f;
			memcpy (&f, mod_base + faceLump->fileofs + (size_t)i * recSize, sizeof(f));
			ti = LittleLong (f.texinfo);
		}
		else
		{
			dface_t		f;
			memcpy (&f, mod_base + faceLump->fileofs + (size_t)i * recSize, sizeof(f));
			ti = LittleShort (f.texinfo);
		}
		if (ti >= 0 && ti < texCount)
			used[ti] = 1;
	}
	for (i = 0; i < texCount; i++)
	{
		int	cur, steps;
		if (!used[i])
			continue;
		cur = LittleLong (texSrc[i].nexttexinfo);
		for (steps = 0; steps < texCount && cur >= 0 && cur < texCount; steps++)
		{
			if (used[cur])
				break;
			used[cur] = 1;
			cur = LittleLong (texSrc[cur].nexttexinfo);
		}
	}
	return used;
}

int Mod_LoadTexinfo (lump_t *lump, const lump_t *faceLump)
{
	texinfo_t			*src;
	mtexinfo_t			*dst, *frame;
	int					texNum, component, count;
	char				imageName[MAX_QPATH];
	char				texName[sizeof(src->texture) + 1];
	char				normKey[MAX_QPATH + 32];
	int					nextIndex;
	rm_wmat_t			*material;
	byte				*texUsed;
	mod_texlog_set_t	logSet;

	src = Mod_LumpItems (lump, sizeof(*src), MAX_MAP_TEXINFO, "texinfo", &count);
	dst = Hunk_Alloc (count*sizeof(*dst));

	loadmodel->texinfo = dst;
	loadmodel->numtexinfo = count;

	for (texNum = 0; texNum < count; texNum++)
	{
		nextIndex = LittleLong (src[texNum].nexttexinfo);
		if (nextIndex >= count)
			ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad texinfo chain number %i in %s", nextIndex, loadmodel->name);
	}

	texUsed = Mod_MarkUsedTexinfo (faceLump, src, count);
	Mod_TexLogInit (&logSet, count);

	for (texNum = 0; texNum < count; texNum++, src++, dst++)
	{
		// both texture axes, each with its offset
		for (component = 0; component < 8; component++)
			(&dst->vecs[0][0])[component] = LittleFloat ((&src->vecs[0][0])[component]);

		dst->flags = LittleLong (src->flags);
		dst->value = LittleLong (src->value);
		nextIndex = LittleLong (src->nexttexinfo);
		if (nextIndex > 0)
			dst->next = loadmodel->texinfo + nextIndex;

		// the name is as long as its field, which need not end in a zero
		memcpy (texName, src->texture, sizeof(src->texture));
		texName[sizeof(src->texture)] = 0;
		Com_sprintf (imageName, sizeof(imageName), "textures/%s.tga", texName);

		dst->flags = Mod_TestSpecular (dst->flags, texName);

		if ((texUsed && !texUsed[texNum]) || (dst->flags & SURF_NODRAW))
		{
			dst->image = r_notexture;
			material = (rm_wmat_t *)Hunk_Alloc (sizeof(*material));
			dst->wmat = material;
			RM_WorldMat (material, dst->flags, NULL);
			continue;
		}

		if (dst->flags & SURF_ALPHA)
			dst->image = GL_FindImage (imageName, IT_ALPHA_WALL);
		else if (dst->flags & SURF_NOLIGHTMAP)
			dst->image = GL_FindImage (imageName, it_wall);
		else
			dst->image = GL_FindWorldImage (imageName);
		if (!dst->image)
		{
			if (Mod_TexLogOnce (&logSet, 1u, imageName))
				R_Printf (PRINT_ALL, "Couldn't load %s\n", imageName);
			dst->image = r_notexture;
		}

		// the material: derived from the flags, then the texture's own .props
		material = (rm_wmat_t *)Hunk_Alloc (sizeof(*material));
		dst->wmat = material;
		if (RM_WorldMat (material, dst->flags, (const rm_propset_t *)dst->image->props) && material->differs)
		{
			if (Mod_TexLogOnce (&logSet, 2u, imageName))
				R_Printf (PRINT_DEVELOPER, "%s: material from its .props\n", imageName);
		}
		// a fence's alpha test: above 0.6, or above 0.03 for a picture with a transparent border (a .props alpha wins)
		if ((dst->flags & SURF_ALPHA) && !RM_ImagePropsAlpha ((const rm_propset_t *)dst->image->props))
			material->alpha_value = dst->image->alpha_border ? 0.03f : 0.6f;
		if (material->env == 2)
		{
			material->env_image = GL_FindImage (material->env_path, it_skin);
			if (!material->env_image || material->env_image == r_notexture)
			{
				if (Mod_TexLogOnce (&logSet, 3u, imageName))
					R_Printf (PRINT_ALL, "%s: env %s: no such image (the engine's reflection map is used)\n", imageName, material->env_path);
				material->env_image = NULL;
				material->env = 1;
			}
		}
		if (material->normal_path[0])
		{
			Com_sprintf (normKey, sizeof(normKey), "%c|%s|%s",
				(dst->flags & SURF_WARP) ? 'w' : 'r', imageName, material->normal_path);
			if (Mod_TexLogHas (&logSet, 4u, normKey))
			{
				material->differs &= ~RMW_D_NORMAL;
			}
			else
			{
				WN_LoadTexinfoNormal (imageName, material, dst->flags);
				if (!material->normal_image)
					Mod_TexLogOnce (&logSet, 4u, normKey);
			}
		}
	}

	free (texUsed);
	free (logSet.slots);

	// the length of each texture animation chain (a chain that does not come back to its start is not one)
	for (texNum = 0; texNum < count; texNum++)
	{
		dst = &loadmodel->texinfo[texNum];
		dst->numframes = 1;
		for (frame = dst->next; frame && frame != dst; frame = frame->next)
			if (++dst->numframes > count)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: texinfo chain %i does not end in %s", texNum, loadmodel->name);
	}

	return 0;
}

/*
================
CalcSurfaceExtents

Fills in s->texturemins[] and s->extents[]
================
*/
// the texture coordinates of a surface's vertices are inside this many texels (so that their grid cells fit an int)
#define	MAX_SURFACE_COORD	100000000.0f

void CalcSurfaceExtents (msurface_t *s)
{
	float	mins[2], maxs[2], val;
	int		i,j, e;
	mvertex_t	*v;
	mtexinfo_t	*tex;
	int		bmins[2], bmaxs[2];

	mins[0] = mins[1] = 1e30f;
	maxs[0] = maxs[1] = -1e30f;

	tex = s->texinfo;
	
	for (i=0 ; i<s->numedges ; i++)
	{
		e = loadmodel->surfedges[s->firstedge+i];
		if (e >= 0)
			v = &loadmodel->vertexes[loadmodel->edges[e].v[0]];
		else
			v = &loadmodel->vertexes[loadmodel->edges[-e].v[1]];
		
		for (j=0 ; j<2 ; j++)
		{
			val = v->position[0] * tex->vecs[j][0] + 
				v->position[1] * tex->vecs[j][1] +
				v->position[2] * tex->vecs[j][2] +
				tex->vecs[j][3];
			if (val < mins[j])
				mins[j] = val;
			if (val > maxs[j])
				maxs[j] = val;
		}
	}

	for (i=0 ; i<2 ; i++)
	{	
		// no edges, or a coordinate that is not a number or out of range: no extents (Mod_LoadFaces refuses a lit surface)
		if (!(mins[i] > -MAX_SURFACE_COORD && maxs[i] < MAX_SURFACE_COORD && mins[i] <= maxs[i]))
		{
			s->texturemins[i] = 0;
			s->extents[i] = -1;
			continue;
		}
		bmins[i] = floor(mins[i]/16);
		bmaxs[i] = ceil(maxs[i]/16);

		s->texturemins[i] = bmins[i] * 16;
		s->extents[i] = (bmaxs[i] - bmins[i]) * 16;
	}
}


/*
=================
Mod_NeutralLightmap

The first style of a translucent surface's lightmap, at the given offset in the lightdata, is set
to the texture's own brightness, the level the original game draws translucent surfaces at;
dynamic lights and light paint add to it. The map's own copy of the lighting gets the same level.
False when the offset is not inside the lightdata.
=================
*/
static qboolean Mod_NeutralLightmap (msurface_t *surf, int lightOffset)
{
	int		size = ((surf->extents[0] >> 4) + 1) * ((surf->extents[1] >> 4) + 1) * 3;
	int		level = (int)(gl_state.inverse_intensity * 255);

	if (lightOffset < 0 || size > loadmodel->lightsize - lightOffset)
		return false;
	memset (surf->samples, level, size);
	memset (surf->samples + loadmodel->lightsize, level, size);
	return true;
}

/*
=================
Mod_TranslucentLightmap

A translucent face (SURF_TRANS33 / SURF_TRANS66, not water) is lit: its lightmap starts at the level it was
drawn at before, and dynamic lights and light paint add to it. A face with the map author's SURF_BAKED_LIGHT, and
a fence (SURF_ALPHA), keep the lightmap the map was compiled with. A face without light data is drawn flat, as
before: SURF_UNLIT, no lightmap.
=================
*/
static void Mod_TranslucentLightmap (msurface_t *surf, int lightOffset)
{
	if (surf->texinfo->flags & (SURF_ALPHA | SURF_BAKED_LIGHT))
		return;
	if (!surf->samples || !Mod_NeutralLightmap (surf, lightOffset))
		surf->flags |= SURF_UNLIT;
}

/*
=================
Mod_FitFenceTile

A fence (SURF_ALPHA with an image that has alpha) whose polygon fits one tile of its texture from top to bottom
(to within half a texel) has its texture coordinates moved into that tile. Unless it stays half a texel clear of
both edges, or the texture's .props already clamps it, it is drawn with the texture's T wrap clamped to the edge
(SURF_CLAMP_T): a fence's edge row would otherwise blend with the opposite edge's.
=================
*/
static void Mod_FitFenceTile (msurface_t *surf)
{
	glpoly_t	*poly = surf->polys;
	image_t		*image = surf->texinfo->image;
	float		half, base, lowest, highest, *vert;
	int			vertNum;

	if (!(surf->texinfo->flags & SURF_ALPHA) || !image->has_alpha || !poly || poly->next || poly->chain)
		return;

	lowest = highest = poly->verts[0][4];
	for (vertNum = 1, vert = poly->verts[1]; vertNum < poly->numverts; vertNum++, vert += VERTEXSIZE)
	{
		if (vert[4] < lowest)
			lowest = vert[4];
		else if (vert[4] > highest)
			highest = vert[4];
	}

	half = 0.5f / image->height;
	base = floor (half + lowest);
	if (half <= highest - base - 1.0f)
		return;

	for (vertNum = 0, vert = poly->verts[0]; vertNum < poly->numverts; vertNum++, vert += VERTEXSIZE)
		vert[4] -= base;
	if ((lowest - base < half || highest - base > 1.0f - half) && !RM_ImagePropsWrap ((const rm_propset_t *)image->props))
		surf->flags |= SURF_CLAMP_T;
}

/*
=================
Mod_FaceSamples

The lighting samples of a face, at lightOffset in the lightdata (-1: none, NULL). A surface with a lightmap is refused when its
extents do not fit the lightmap pages, with or without samples, or its lightmap (one for each of its styles) is not inside the
lighting. A surface without a lightmap has no samples when its offset is outside the lighting. A map without lighting has no
samples on any face.
=================
*/
static byte *Mod_FaceSamples (const msurface_t *surf, int lightOffset, int faceNum)
{
	int		nummaps, luxels;

	if (surf->texinfo->flags & SURF_NOLIGHTMAP)
		return (lightOffset >= 0 && lightOffset <= loadmodel->lightsize) ? loadmodel->lightdata + lightOffset : NULL;

	if (surf->extents[0] < 0 || surf->extents[1] < 0 || !GL_LightmapFits ((surf->extents[0] >> 4) + 1, (surf->extents[1] >> 4) + 1))
		ri.Sys_Error (ERR_DROP, "Bad surface extents of face %i in %s", faceNum, loadmodel->name);
	if (lightOffset == -1 || !loadmodel->lightdata)
		return NULL;
	luxels = ((surf->extents[0] >> 4) + 1) * ((surf->extents[1] >> 4) + 1);
	for (nummaps = 0; nummaps < MAXLIGHTMAPS && surf->styles[nummaps] != 255; nummaps++)
		;
	if (lightOffset < 0 || nummaps * luxels * 3 > loadmodel->lightsize - lightOffset)
		ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad lighting offset %i of face %i in %s", lightOffset, faceNum, loadmodel->name);
	return loadmodel->lightdata + lightOffset;
}

/*
=================
Mod_LoadLightGrid

Reads the BSPX LIGHTGRID_OCTREE lump (gl_bspx.c), if present, and lays it out in the map's hunk.
An unusable or damaged lump is ignored and logged in the developer log and wide map event.
=================
*/
static void Mod_LoadLightGrid (const dheader_t *header)
{
	r_logmap_t		*m = &r_logstats.map;
	const byte		*lump = NULL;
	int				length = 0;
	char			reason[BSPX_REASONLEN];
	lgridfacts_t	facts;
	long long		bytes;
	lightgrid_t		*lightgrid;
	int				found;

	loadmodel->lightgrid = NULL;
	found = BSPX_FindLump (mod_base, modfilelen, header, LGRID_NAME, &lump, &length, reason, (int)sizeof(reason));
	if (!found)
		return;
	if (found > 0 && LGrid_Check (lump, length, &facts, reason, (int)sizeof(reason)))
	{
		bytes = LGrid_Bytes (&facts, length);
		if (bytes <= 0 || bytes > (128LL << 20))
		{
			snprintf (reason, sizeof(reason), "the light grid is too large");
		}
		else if (!LGrid_IsTreeRaw (lump, &facts))
		{
			snprintf (reason, sizeof(reason), "the octree is not a tree");
		}
		else
		{
			lightgrid = (lightgrid_t *)Hunk_Alloc (sizeof(*lightgrid));
			if (LGrid_Build (lump, length, &facts, Hunk_Alloc ((int)bytes), lightgrid))
			{
				loadmodel->lightgrid = lightgrid;
				R_Printf (PRINT_DEVELOPER, "map light grid: %d points\n", facts.numpoints);
				m->lightgrid = 1;
				m->lightgrid_points = facts.numpoints;
				return;
			}
			snprintf (reason, sizeof(reason), "the octree is not a tree");
		}
	}
	R_Printf (PRINT_DEVELOPER, "map light grid: ignored: %s\n", reason);
	m->lightgrid = -1;
	snprintf (m->lightgrid_reason, sizeof(m->lightgrid_reason), "%s", reason);
}

/*
=================
Mod_FineLightmap*

Reads the BSPX DECOUPLED_LM lump (gl_bspx.c), if present and enabled (r_finelightmaps 1 and no map overlay).
Each face whose record fits replaces its 16-unit lightmap frame (texturemins, extents, samples, orig_samples, lmvecs).
=================
*/
static const char *Mod_NoFineLightmaps (void)
{
	if (!r_finelightmaps || !r_finelightmaps->value)
		return "r_finelightmaps is 0";
	if (OVL_Present (loadmodel))
		return "the map has an overlay";
	return NULL;
}

static qboolean Mod_FineLightmapFits (const msurface_t *surf, const dlmface_t *rec, char *reason, int reasonsize)
{
	mvertex_t	*v;
	int			nummaps, i, e;

	for (nummaps = 0; nummaps < MAXLIGHTMAPS && surf->styles[nummaps] != 255; nummaps++)
		;
	if (!DLM_RecordFits (rec, nummaps, loadmodel->lightsize, reason, reasonsize))
		return false;
	if (!GL_LightmapFits (rec->width, rec->height) || !BSPX_CountFits (rec->width, rec->height) || !BSPX_CountFits (rec->width * rec->height, 16))
	{
		snprintf (reason, reasonsize, "%d by %d luxels, more than a lightmap page holds", rec->width, rec->height);
		return false;
	}
	for (i = 0; i < surf->numedges; i++)
	{
		e = loadmodel->surfedges[surf->firstedge + i];
		v = &loadmodel->vertexes[e >= 0 ? loadmodel->edges[e].v[0] : loadmodel->edges[-e].v[1]];
		if (!DLM_PointFits (rec, v->position))
		{
			snprintf (reason, reasonsize, "a vertex off its lightmap");
			return false;
		}
	}
	return true;
}

static qboolean Mod_FineLightmapApply (msurface_t *surf, int faceNum, const byte *lump, float (*axes)[2][4], int *lightOffset)
{
	r_logmap_t	*m = &r_logstats.map;
	dlmface_t	rec;
	char		reason[BSPX_REASONLEN];
	int			j, k;

	if (!lump || !axes || !loadmodel->lightdata || (surf->texinfo->flags & SURF_NOLIGHTMAP))
		return false;
	DLM_Face (lump, faceNum, &rec);
	if (rec.offset == DLM_NONE)
		return false;
	if (Mod_FineLightmapFits (surf, &rec, reason, (int)sizeof(reason)))
	{
		for (j = 0; j < 2; j++)
		{
			for (k = 0; k < 4; k++)
				axes[faceNum][j][k] = 16.0f * rec.rows[j][k];
			surf->texturemins[j] = 0;
		}
		surf->extents[0] = 16 * (rec.width - 1);
		surf->extents[1] = 16 * (rec.height - 1);
		surf->samples = loadmodel->lightdata + rec.offset;
		surf->orig_samples = loadmodel->orig_lightdata ? (loadmodel->orig_lightdata + rec.offset) : NULL;
		surf->lmvecs = axes[faceNum];
		*lightOffset = rec.offset;
		m->finelm_faces++;
		return true;
	}
	else
	{
		if (!m->finelm_kept16)
			snprintf (m->finelm_reason, sizeof(m->finelm_reason), "face %d: %s", faceNum, reason);
		m->finelm_kept16++;
		return false;
	}
}

/*
=================
Mod_LoadFaces
=================
*/
void Mod_LoadFaces (lump_t *lump, const dheader_t *header)
{
	msurface_t	*dst;
	int			count, faceNum;
	int			styleNum, axis, lightOffset;
	int			planeIndex, backSide;
	int			texinfoIndex;
	size_t		rec_size = mod_is_qbsp ? sizeof(dface_q_t) : sizeof(dface_t);
	void		*raw_src;
	const byte	*dlm_lump = NULL;
	float		(*dlm_axes)[2][4] = NULL;

	raw_src = Mod_LumpItems (lump, (int)rec_size, MAX_MAP_FACES, "faces", &count);

	// with a map overlay the array has room for its surfaces after the faces
	dst = OVL_SurfaceArray (loadmodel, count);
	if (!dst)
		dst = Hunk_Alloc (count*sizeof(*dst));

	loadmodel->surfaces = dst;
	loadmodel->numsurfaces = count;

	currentmodel = loadmodel;

	GL_BeginBuildingLightmaps (loadmodel);

	// BSPX DECOUPLED_LM: check once after GL_BeginBuildingLightmaps (so lm_block_w/h are set)
	{
		r_logmap_t	*m = &r_logstats.map;
		const byte	*raw_dlm = NULL;
		int			dlm_len = 0, found;
		char		reason[BSPX_REASONLEN];
		const char	*off = Mod_NoFineLightmaps ();

		found = BSPX_FindLump (mod_base, modfilelen, header, DLM_NAME, &raw_dlm, &dlm_len, reason, (int)sizeof(reason));
		if (found != 0)
		{
			m->finelm = 1;
			if (off)
			{
				R_Printf (PRINT_DEVELOPER, "map fine lightmaps: not used: %s\n", off);
				snprintf (m->finelm_reason, sizeof(m->finelm_reason), "%s", off);
			}
			else if (found < 0 || !DLM_Check (dlm_len, count, reason, (int)sizeof(reason)))
			{
				R_Printf (PRINT_DEVELOPER, "map fine lightmaps: ignored: %s\n", reason);
				snprintf (m->finelm_reason, sizeof(m->finelm_reason), "%s", reason);
			}
			else if (count > 0)
			{
				dlm_lump = raw_dlm;
				dlm_axes = (float (*)[2][4])Hunk_Alloc (count * (int)sizeof(*dlm_axes));
				GL_SetFineLightmapsActive (true);
			}
		}
	}

	if (mod_is_qbsp)
	{
		dface_q_t *src = (dface_q_t *)raw_src;

		for (faceNum = 0; faceNum < count; faceNum++, src++, dst++)
		{
			dst->firstedge = LittleLong(src->firstedge);
			dst->numedges = LittleLong(src->numedges);
			dst->flags = 0;
			if (dst->numedges < 0 || dst->firstedge < 0 || dst->firstedge > loadmodel->numsurfedges - dst->numedges)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad edges of face %i in %s", faceNum, loadmodel->name);

			planeIndex = LittleLong(src->planenum);
			if (planeIndex < 0 || planeIndex >= loadmodel->numplanes)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad plane number %i of face %i in %s", planeIndex, faceNum, loadmodel->name);
			backSide = LittleLong(src->side);
			if (backSide)
				dst->flags |= SURF_PLANEBACK;

			dst->plane = loadmodel->planes + planeIndex;

			texinfoIndex = LittleLong (src->texinfo);
			if (texinfoIndex < 0 || texinfoIndex >= loadmodel->numtexinfo)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad texinfo number");
			dst->texinfo = loadmodel->texinfo + texinfoIndex;

			CalcSurfaceExtents (dst);

			// light styles and the lightmap samples (try BSPX DECOUPLED_LM before 16-unit Mod_FaceSamples so
			// -novanillalm faces and large faces with fitting fine lightmaps succeed cleanly)
			for (styleNum = 0; styleNum < MAXLIGHTMAPS; styleNum++)
				dst->styles[styleNum] = src->styles[styleNum];
			lightOffset = LittleLong(src->lightofs);
			if (!Mod_FineLightmapApply (dst, faceNum, dlm_lump, dlm_axes, &lightOffset))
			{
				dst->samples = Mod_FaceSamples (dst, lightOffset, faceNum);
				dst->orig_samples = (dst->samples && loadmodel->orig_lightdata) ? (dst->samples + loadmodel->lightsize) : NULL;
			}

			// warped surfaces are cut into small polygons and have no lightmap extents
			if (dst->texinfo->flags & SURF_WARP)
			{
				dst->flags |= SURF_DRAWTURB;
				for (axis = 0; axis < 2; axis++)
				{
					dst->extents[axis] = 16384;
					dst->texturemins[axis] = -8192;
				}
				GL_SubdivideSurface (dst);
			}

			// the lightmap and the polygon
			if (!(dst->texinfo->flags & SURF_NOLIGHTMAP))
			{
				if (dst->texinfo->flags & (SURF_TRANS33|SURF_TRANS66))
					Mod_TranslucentLightmap (dst, lightOffset);
				if (!(dst->flags & SURF_UNLIT))
					GL_CreateSurfaceLightmap (dst);
			}

			if (!(dst->texinfo->flags & SURF_WARP))
			{
				GL_BuildPolygonFromSurface (dst);
				Mod_FitFenceTile (dst);
			}
		}
	}
	else
	{
		dface_t *src = (dface_t *)raw_src;

		for (faceNum = 0; faceNum < count; faceNum++, src++, dst++)
		{
			dst->firstedge = LittleLong(src->firstedge);
			dst->numedges = LittleShort(src->numedges);
			dst->flags = 0;
			if (dst->numedges < 0 || dst->firstedge < 0 || dst->firstedge > loadmodel->numsurfedges - dst->numedges)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad edges of face %i in %s", faceNum, loadmodel->name);

			planeIndex = (unsigned short)LittleShort(src->planenum);
			if (planeIndex >= loadmodel->numplanes)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad plane number %i of face %i in %s", planeIndex, faceNum, loadmodel->name);
			backSide = LittleShort(src->side);
			if (backSide)
				dst->flags |= SURF_PLANEBACK;

			dst->plane = loadmodel->planes + planeIndex;

			texinfoIndex = LittleShort (src->texinfo);
			if (texinfoIndex < 0 || texinfoIndex >= loadmodel->numtexinfo)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad texinfo number");
			dst->texinfo = loadmodel->texinfo + texinfoIndex;

			CalcSurfaceExtents (dst);

			// light styles and the lightmap samples (try BSPX DECOUPLED_LM before 16-unit Mod_FaceSamples so
			// -novanillalm faces and large faces with fitting fine lightmaps succeed cleanly)
			for (styleNum = 0; styleNum < MAXLIGHTMAPS; styleNum++)
				dst->styles[styleNum] = src->styles[styleNum];
			lightOffset = LittleLong(src->lightofs);
			if (!Mod_FineLightmapApply (dst, faceNum, dlm_lump, dlm_axes, &lightOffset))
			{
				dst->samples = Mod_FaceSamples (dst, lightOffset, faceNum);
				dst->orig_samples = (dst->samples && loadmodel->orig_lightdata) ? (dst->samples + loadmodel->lightsize) : NULL;
			}

			// warped surfaces are cut into small polygons and have no lightmap extents
			if (dst->texinfo->flags & SURF_WARP)
			{
				dst->flags |= SURF_DRAWTURB;
				for (axis = 0; axis < 2; axis++)
				{
					dst->extents[axis] = 16384;
					dst->texturemins[axis] = -8192;
				}
				GL_SubdivideSurface (dst);
			}

			// the lightmap and the polygon
			if (!(dst->texinfo->flags & SURF_NOLIGHTMAP))
			{
				if (dst->texinfo->flags & (SURF_TRANS33|SURF_TRANS66))
					Mod_TranslucentLightmap (dst, lightOffset);
				if (!(dst->flags & SURF_UNLIT))
					GL_CreateSurfaceLightmap (dst);
			}

			if (!(dst->texinfo->flags & SURF_WARP))
			{
				GL_BuildPolygonFromSurface (dst);
				Mod_FitFenceTile (dst);
			}
		}
	}

	if (dlm_lump)
	{
		r_logmap_t *m = &r_logstats.map;
		R_Printf (PRINT_DEVELOPER, "map fine lightmaps: %d faces, %d kept at 16 units%s%s%s\n",
			m->finelm_faces, m->finelm_kept16,
			m->finelm_kept16 ? " (" : "", m->finelm_reason, m->finelm_kept16 ? ")" : "");
	}

	// the map overlay's triangles become world surfaces too
	OVL_BuildSurfaces (loadmodel, count);

	GL_EndBuildingLightmaps ();
}


/*
=================
Mod_SetParent
=================
*/
void Mod_SetParent (mnode_t *node, mnode_t *parent)
{
	node->parent = parent;
	if (node->contents != -1)
		return;
	Mod_SetParent (node->children[0], node);
	Mod_SetParent (node->children[1], node);
}

/*
=================
Mod_LoadNodes

The nodes' parent pointers hold the nodes' tree until it is checked, and are then set by Mod_SetParent.
=================
*/
// the longest chain of nodes from a node to the top of its tree (the recursive walks of the tree need stack for each)
#define	MAX_NODE_DEPTH	2048

void Mod_LoadNodes (lump_t *l)
{
	int			i, j, count, p;
	mnode_t 	*out;

	if (mod_is_qbsp)
	{
		dnode_q_t *in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_NODES, "nodes", &count);

		if (count < 1)
			ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: no nodes in %s", loadmodel->name);
		out = Hunk_Alloc ( count*sizeof(*out));

		loadmodel->nodes = out;
		loadmodel->numnodes = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			for (j=0 ; j<3 ; j++)
			{
				out->minmaxs[j] = LittleFloat (in->mins[j]);
				out->minmaxs[3+j] = LittleFloat (in->maxs[j]);
			}

			p = LittleLong(in->planenum);
			if (p < 0 || p >= loadmodel->numplanes)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad plane number %i of node %i in %s", p, i, loadmodel->name);
			out->plane = loadmodel->planes + p;

			out->firstsurface = (unsigned int)LittleLong (in->firstface);
			out->numsurfaces = (unsigned int)LittleLong (in->numfaces);
			if (out->firstsurface > (unsigned int)loadmodel->numsurfaces || out->numsurfaces > (unsigned int)loadmodel->numsurfaces - out->firstsurface)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad faces of node %i in %s", i, loadmodel->name);
			out->contents = -1;

			for (j=0 ; j<2 ; j++)
			{
				p = LittleLong (in->children[j]);
				if (p >= 0)
				{
					// a node has one parent (parent: marks the node as taken)
					if (p >= count || loadmodel->nodes[p].parent)
						ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad child %i of node %i in %s", p, i, loadmodel->name);
					out->children[j] = loadmodel->nodes + p;
					out->children[j]->parent = out;
				}
				else
				{
					if (-1 - p >= loadmodel->numleafs)
						ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad leaf %i of node %i in %s", -1 - p, i, loadmodel->name);
					out->children[j] = (mnode_t *)(loadmodel->leafs + (-1 - p));
				}
			}
		}
	}
	else
	{
		dnode_t *in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_NODES, "nodes", &count);

		if (count < 1)
			ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: no nodes in %s", loadmodel->name);
		out = Hunk_Alloc ( count*sizeof(*out));

		loadmodel->nodes = out;
		loadmodel->numnodes = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			for (j=0 ; j<3 ; j++)
			{
				out->minmaxs[j] = LittleShort (in->mins[j]);
				out->minmaxs[3+j] = LittleShort (in->maxs[j]);
			}

			p = LittleLong(in->planenum);
			if (p < 0 || p >= loadmodel->numplanes)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad plane number %i of node %i in %s", p, i, loadmodel->name);
			out->plane = loadmodel->planes + p;

			out->firstsurface = (unsigned short)LittleShort (in->firstface);
			out->numsurfaces = (unsigned short)LittleShort (in->numfaces);
			if (out->firstsurface > (unsigned int)loadmodel->numsurfaces || out->numsurfaces > (unsigned int)loadmodel->numsurfaces - out->firstsurface)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad faces of node %i in %s", i, loadmodel->name);
			out->contents = -1;	// differentiate from leafs

			for (j=0 ; j<2 ; j++)
			{
				p = LittleLong (in->children[j]);
				if (p >= 0)
				{
					// a node has one parent (parent: marks the node as taken)
					if (p >= count || loadmodel->nodes[p].parent)
						ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad child %i of node %i in %s", p, i, loadmodel->name);
					out->children[j] = loadmodel->nodes + p;
					out->children[j]->parent = out;
				}
				else
				{
					if (-1 - p >= loadmodel->numleafs)
						ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad leaf %i of node %i in %s", -1 - p, i, loadmodel->name);
					out->children[j] = (mnode_t *)(loadmodel->leafs + (-1 - p));
				}
			}
		}
	}

	// the first node is the root of the world's tree: no node has it as a child, and no node is its own ancestor
	// (a chain of parents ends within the depth a tree of this size can have)
	for (i=0, out=loadmodel->nodes ; i<count ; i++, out++)
	{
		mnode_t		*up = out;

		for (j=0 ; up->parent ; j++, up = up->parent)
			if (j >= MAX_NODE_DEPTH || up->parent == loadmodel->nodes + i)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: the nodes of %s are not a tree", loadmodel->name);
	}
	if (loadmodel->nodes[0].parent)
		ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: the root node of %s has a parent", loadmodel->name);
	for (i=0, out=loadmodel->nodes ; i<count ; i++, out++)
		out->parent = NULL;

	Mod_SetParent (loadmodel->nodes, NULL);	// sets nodes and leafs
}

/*
=================
Mod_LoadLeafs
=================
*/
void Mod_LoadLeafs (lump_t *lump)
{
	mleaf_t 		*dst;
	int				leafNum, axis, count, p, cluster;
	unsigned int	firstFace, numFaces;

	if (mod_is_qbsp)
	{
		dleaf_q_t *src = Mod_LumpItems (lump, sizeof(*src), MAX_MAP_LEAFS, "leafs", &count);

		if (count < 1)
			ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: no leafs in %s", loadmodel->name);
		dst = Hunk_Alloc (count*sizeof(*dst));

		loadmodel->leafs = dst;
		loadmodel->numleafs = count;

		for (leafNum = 0; leafNum < count; leafNum++, src++, dst++)
		{
			for (axis = 0; axis < 3; axis++)
			{
				dst->minmaxs[axis] = LittleFloat (src->mins[axis]);
				dst->minmaxs[3+axis] = LittleFloat (src->maxs[axis]);
			}

			p = LittleLong(src->contents);
			dst->contents = p;

			cluster = LittleLong(src->cluster);
			if (cluster < -1 || (loadmodel->vis && cluster >= loadmodel->vis->numclusters))
				ri.Sys_Error (ERR_DROP, "Mod_LoadLeafs: bad cluster number %i in %s", cluster, loadmodel->name);
			dst->cluster = cluster;
			dst->area = LittleLong(src->area);
			if (dst->area < 0 || dst->area >= MAX_MAP_AREAS)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad area number %i of leaf %i in %s", dst->area, leafNum, loadmodel->name);

			firstFace = (unsigned int)LittleLong(src->firstleafface);
			numFaces = (unsigned int)LittleLong(src->numleaffaces);
			if (firstFace > (unsigned int)loadmodel->nummarksurfaces || numFaces > (unsigned int)loadmodel->nummarksurfaces - firstFace)
				ri.Sys_Error (ERR_DROP, "Mod_LoadLeafs: bad firstleafface number %u (%u faces) in %s", firstFace, numFaces, loadmodel->name);
			dst->firstmarksurface = loadmodel->marksurfaces + firstFace;
			dst->nummarksurfaces = (int)numFaces;
		}
	}
	else
	{
		dleaf_t *src = Mod_LumpItems (lump, sizeof(*src), MAX_MAP_LEAFS, "leafs", &count);

		if (count < 1)
			ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: no leafs in %s", loadmodel->name);
		dst = Hunk_Alloc (count*sizeof(*dst));

		loadmodel->leafs = dst;
		loadmodel->numleafs = count;

		for (leafNum = 0; leafNum < count; leafNum++, src++, dst++)
		{
			for (axis = 0; axis < 3; axis++)
			{
				dst->minmaxs[axis] = LittleShort (src->mins[axis]);
				dst->minmaxs[3+axis] = LittleShort (src->maxs[axis]);
			}

			dst->contents = LittleLong(src->contents);

			cluster = LittleShort(src->cluster);
			if (cluster < -1 || (loadmodel->vis && cluster >= loadmodel->vis->numclusters))
				ri.Sys_Error (ERR_DROP, "Mod_LoadLeafs: bad cluster number %i in %s", cluster, loadmodel->name);
			dst->cluster = cluster;
			dst->area = LittleShort(src->area);
			if (dst->area < 0 || dst->area >= MAX_MAP_AREAS)
				ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad area number %i of leaf %i in %s", dst->area, leafNum, loadmodel->name);

			firstFace = (unsigned short)LittleShort(src->firstleafface);
			numFaces = (unsigned short)LittleShort(src->numleaffaces);
			if (firstFace > (unsigned int)loadmodel->nummarksurfaces || numFaces > (unsigned int)loadmodel->nummarksurfaces - firstFace)
				ri.Sys_Error (ERR_DROP, "Mod_LoadLeafs: bad firstleafface number %u (%u faces) in %s", firstFace, numFaces, loadmodel->name);
			dst->firstmarksurface = loadmodel->marksurfaces + firstFace;
			dst->nummarksurfaces = (int)numFaces;
		}
	}
}

static void Mod_BuildClusterLeafIndex (model_t *mod)
{
	int		i, c, nclust, total = 0;
	int		*counts, *cursor;

	mod->num_vis_clusters = 0;
	mod->cluster_leaf_offsets = NULL;
	mod->cluster_leafs = NULL;
	if (!mod->vis || mod->vis->numclusters <= 0 || mod->numleafs <= 0)
		return;

	nclust = mod->vis->numclusters;
	counts = (int *)calloc ((size_t)nclust, sizeof(int));
	if (!counts)
		return;

	for (i = 0; i < mod->numleafs; i++)
	{
		c = mod->leafs[i].cluster;
		if (c >= 0 && c < nclust)
		{
			counts[c]++;
			total++;
		}
	}

	mod->cluster_leaf_offsets = (int *)Hunk_Alloc ((size_t)(nclust + 1) * sizeof(int));
	mod->cluster_leafs = (int *)Hunk_Alloc ((size_t)(total > 0 ? total : 1) * sizeof(int));
	cursor = (int *)calloc ((size_t)nclust, sizeof(int));
	if (!cursor)
	{
		free (counts);
		mod->cluster_leaf_offsets = NULL;
		mod->cluster_leafs = NULL;
		return;
	}

	mod->cluster_leaf_offsets[0] = 0;
	for (c = 0; c < nclust; c++)
	{
		mod->cluster_leaf_offsets[c + 1] = mod->cluster_leaf_offsets[c] + counts[c];
		cursor[c] = mod->cluster_leaf_offsets[c];
	}

	for (i = 0; i < mod->numleafs; i++)
	{
		c = mod->leafs[i].cluster;
		if (c >= 0 && c < nclust)
			mod->cluster_leafs[cursor[c]++] = i;
	}

	mod->num_vis_clusters = nclust;
	free (cursor);
	free (counts);
}

/*
=================
Mod_LoadMarksurfaces
=================
*/
void Mod_LoadMarksurfaces (lump_t *l)
{	
	int		i, count;
	unsigned int j;
	msurface_t **out;
	if (mod_is_qbsp)
	{
		unsigned int *in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_LEAFFACES, "leaf faces", &count);

		out = Hunk_Alloc ( count*sizeof(*out));

		loadmodel->marksurfaces = out;
		loadmodel->nummarksurfaces = count;

		for ( i=0 ; i<count ; i++)
		{
			j = (unsigned int)LittleLong(in[i]);
			if (j >= (unsigned int)loadmodel->numsurfaces)
				ri.Sys_Error (ERR_DROP, "Mod_ParseMarksurfaces: bad surface number");
			out[i] = loadmodel->surfaces + j;
		}
	}
	else
	{
		unsigned short *in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_LEAFFACES, "leaf faces", &count);

		out = Hunk_Alloc ( count*sizeof(*out));

		loadmodel->marksurfaces = out;
		loadmodel->nummarksurfaces = count;

		for ( i=0 ; i<count ; i++)
		{
			j = (unsigned short)LittleShort(in[i]);
			if (j >= (unsigned int)loadmodel->numsurfaces)
				ri.Sys_Error (ERR_DROP, "Mod_ParseMarksurfaces: bad surface number");
			out[i] = loadmodel->surfaces + j;
		}
	}
}

/*
=================
Mod_LoadSurfedges
=================
*/
void Mod_LoadSurfedges (lump_t *l)
{	
	int		i, count;
	int		*in, *out;
	int		limit = (kp_extlimits_world && kp_extlimits_world->value != 0) ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_SURFEDGES;
	
	in = Mod_LumpItems (l, sizeof(*in), limit - 1, "surfedges", &count);
	if (count < 1)
		ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad surfedges count in %s: %i",
		loadmodel->name, count);

	out = Hunk_Alloc ( count*sizeof(*out));	

	loadmodel->surfedges = out;
	loadmodel->numsurfedges = count;

	for ( i=0 ; i<count ; i++)
	{
		out[i] = LittleLong (in[i]);
		if (out[i] <= -loadmodel->numedges || out[i] >= loadmodel->numedges)
			ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: bad edge number %i in %s", out[i], loadmodel->name);
	}
}


/*
=================
Mod_LoadPlanes
=================
*/
void Mod_LoadPlanes (lump_t *l)
{
	int			i, j;
	cplane_t	*out;
	dplane_t 	*in;
	int			count;
	int			bits;
	
	in = Mod_LumpItems (l, sizeof(*in), MAX_MAP_PLANES, "planes", &count);
	if (count < 1)
		ri.Sys_Error (ERR_DROP, "MOD_LoadBmodel: no planes in %s", loadmodel->name);
	out = Hunk_Alloc ( count*2*sizeof(*out));	
	
	loadmodel->planes = out;
	loadmodel->numplanes = count;

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		bits = 0;
		for (j=0 ; j<3 ; j++)
		{
			out->normal[j] = LittleFloat (in->normal[j]);
			if (out->normal[j] < 0)
				bits |= 1<<j;
		}

		out->dist = LittleFloat (in->dist);
		out->type = LittleLong (in->type);
		out->signbits = bits;
	}
}


/*
=================
Mod_LoadBrushModel
=================
*/
static void Mod_LoadBrushModel (model_t *mod, void *buffer)
{
	int			version, word, subNum;
	dheader_t	*header;
	mmodel_t	*submodel;

	loadmodel->type = mod_brush;
	if (loadmodel != Mod_Slot (0))
		ri.Sys_Error (ERR_DROP, "Loaded a brush model after the world");

	if (modfilelen < (int)sizeof(dheader_t))
		ri.Sys_Error (ERR_DROP, "Mod_LoadBrushModel: %s is truncated", mod->name);

	header = (dheader_t *)buffer;
	if (modfilelen < (int)sizeof(*header))
		ri.Sys_Error (ERR_DROP, "Mod_LoadBrushModel: %s is shorter than a map's header", mod->name);

	mod_is_qbsp = (LittleLong (header->ident) == IDQBSPHEADER);
	if (mod_is_qbsp && !(kp_extlimits_world && kp_extlimits_world->value != 0))
		ri.Sys_Error (ERR_DROP, "Mod_LoadBrushModel: %s uses QBSP extended format (enable kp_extlimits_world 1)", mod->name);
	if (!mod_is_qbsp && LittleLong (header->ident) != IDBSPHEADER)
		ri.Sys_Error (ERR_DROP, "Mod_LoadBrushModel: %s has unknown ident", mod->name);

	version = LittleLong (header->version);
	if (version != BSPVERSION)
		ri.Sys_Error (ERR_DROP, "Mod_LoadBrushModel: %s has wrong version number (%i should be %i)", mod->name, version, BSPVERSION);

	// the map overlay (maps/NAME.overlay.glb), checked against this file
	OVL_Begin (mod, (const byte *)buffer, modfilelen);

	// the header to native byte order
	mod_base = (byte *)header;

	for (word = 0; word < sizeof(dheader_t)/4; word++)
		((int *)header)[word] = LittleLong (((int *)header)[word]);

	// the lumps, each after the ones it refers to

	for (word = 0; word < HEADER_LUMPS; word++)
	{
		if (word == LUMP_POP)
			continue;
		if (header->lumps[word].fileofs < 0 || header->lumps[word].filelen < 0 ||
			header->lumps[word].fileofs + header->lumps[word].filelen > modfilelen)
			ri.Sys_Error (ERR_DROP, "Mod_LoadBrushModel: %s lump %d is out of bounds", mod->name, word);
	}
	Mod_LoadVertexes (&header->lumps[LUMP_VERTEXES]);
	Mod_LoadEdges (&header->lumps[LUMP_EDGES]);
	Mod_LoadSurfedges (&header->lumps[LUMP_SURFEDGES]);
	Mod_LoadLighting (&header->lumps[LUMP_LIGHTING], header);
	Mod_LoadLightGrid (header);
	Mod_LoadPlanes (&header->lumps[LUMP_PLANES]);
	Mod_LoadTexinfo (&header->lumps[LUMP_TEXINFO], &header->lumps[LUMP_FACES]);
	Mod_LoadFaces (&header->lumps[LUMP_FACES], header);
	Mod_LoadMarksurfaces (&header->lumps[LUMP_LEAFFACES]);
	Mod_LoadVisibility (&header->lumps[LUMP_VISIBILITY]);
	Mod_LoadLeafs (&header->lumps[LUMP_LEAFS]);
	Mod_LoadNodes (&header->lumps[LUMP_NODES]);
	Mod_BuildClusterLeafIndex (loadmodel);
	Mod_LoadSubmodels (&header->lumps[LUMP_MODELS]);
	KP_EntColor_Load (&r_entcolors,
		(const char *)(mod_base + header->lumps[LUMP_ENTITIES].fileofs),
		(size_t)header->lumps[LUMP_ENTITIES].filelen);
	WN_BuildMap (loadmodel,
		(const char *)(mod_base + header->lumps[LUMP_ENTITIES].fileofs),
		(size_t)header->lumps[LUMP_ENTITIES].filelen);
	Mod_FreeLumpCopy ();
	mod->numframes = 2;		// regular and alternate animation

	free (mod_inline);
	mod_maxinline = mod->numsubmodels > 0 ? mod->numsubmodels : 1;
	mod_inline = (model_t *)calloc ((size_t)mod_maxinline, sizeof(*mod_inline));
	if (!mod_inline)
		ri.Sys_Error (ERR_FATAL, "Mod_LoadBrushModel: out of memory");

	// each submodel becomes an inline model sharing the world's data
	for (subNum = 0; subNum < mod->numsubmodels; subNum++)
	{
		model_t	*inlineModel;

		submodel = &mod->submodels[subNum];
		inlineModel = &mod_inline[subNum];

		*inlineModel = *loadmodel;

		inlineModel->firstmodelsurface = submodel->firstface;
		inlineModel->nummodelsurfaces = submodel->numfaces;
		inlineModel->firstnode = submodel->headnode;
		inlineModel->has_anim_tex = false;
		if (inlineModel->firstnode >= loadmodel->numnodes)
			ri.Sys_Error (ERR_DROP, "Inline model %i has bad firstnode", subNum);
		if (submodel->firstface < 0 || submodel->numfaces < 0 || submodel->firstface > loadmodel->numsurfaces - submodel->numfaces)
			ri.Sys_Error (ERR_DROP, "Inline model %i has bad faces", subNum);
		if (subNum > 0)
		{
			int	fi;

			for (fi = 0; fi < inlineModel->nummodelsurfaces; fi++)
			{
				const msurface_t *s = &loadmodel->surfaces[inlineModel->firstmodelsurface + fi];
				if (s->texinfo && s->texinfo->next)
				{
					inlineModel->has_anim_tex = true;
					break;
				}
			}
		}

		VectorCopy (submodel->maxs, inlineModel->maxs);
		VectorCopy (submodel->mins, inlineModel->mins);
		inlineModel->radius = submodel->radius;
		if (subNum > 0)
			KP_EntColor_SetWeatherBounds (&r_entcolors, subNum, submodel->mins, submodel->maxs);

		if (subNum == 0)
			*loadmodel = *inlineModel;

		inlineModel->numleafs = submodel->visleafs;
	}

	OVL_Finish (mod);			// the overlay surfaces' leaves
	LP_LoadMapFile (mod);		// the map's light paint
	RC_Build (mod);				// chunked static world cache (after submodels, cluster index, and light paint)
}

/*
==============================================================================

ALIAS MODELS

==============================================================================
*/

/*
=================
Mod_LoadAliasModel

MD2 (version 8) and Kingpin MDX (version 4, dmdx_t header) files: parsed into the model's rmodel_t (gl_rmload.c) and
the skins registered. The model's hunk holds only the rmodel_t: the file is parsed once into a malloc'd arena to
size it (Hunk_End keeps the whole reservation), then again into the hunk.
=================
*/
/*
=================
Mod_PropsImages

The images a model's resolved properties name, in the order the loader has always registered them:
1. a replacement's embedded base-colour images, for the materials that use them as their skin (skin = embedded / PATH) or
   when the original names no skin at all;
2. the metallicRoughness images of the materials with specular = 1 (data textures, whatever the skin is);
3. the model's own skins (the file's skin names; MD2: it_skin, MDX: it_sprite = the derived `skins` upload rule);
4. skin = PATH: the file, else the embedded image. A material left with no image goes back to skin = engine; when none of the
   materials that asked for an own skin has one, the console says so once.
=================
*/
static void Mod_PropsReport (const char *msg)
{
	R_Printf (PRINT_ALL, "%s\n", msg);
}

/*
=================
Mod_PropsTextures

Layer 4 of the property model: the X.props of the image a material shows (its own image, skin = embedded / PATH,
else the model's first skin) applies its material keys to that material, under whatever the model's own X.props set. Called when
the model's images are known (Mod_PropsImages) and again when R_AddModelSkin gives a player or actor model its first skin.
=================
*/
static void Mod_PropsTextures (model_t *mod)
{
	rmodel_t	*rm = mod->type == mod_alias ? mod->rm : NULL;
	int			m;

	if (!rm)
		return;
	for (m = 0; m < rm->num_mats; m++)
	{
		rm_matprops_t	*mp = &rm->mats[m];
		image_t			*img = (mp->skin != RMP_SKIN_ENGINE && mp->image) ? mp->image : mod->skins[0];

		if (!img || !img->props)
			continue;
		if (img == mod->skins[0] && (mp->skin == RMP_SKIN_ENGINE || !mp->image) && rm->gltf && RM_PropsHasPbr ((const rm_propset_t *)img->props))
		{
			// a pbr material cannot show the 1999 skin, so that skin's .props cannot make it one (one error policy: the file is not applied)
			R_Printf (PRINT_ALL, "%s.props line %i: shading = pbr in the .props of a 1999 skin (skin = engine): write shading = pbr in %s.props with skin = embedded or skin = PATH; the file is not applied to %s\n",
				img->name, RM_PropsHasPbr ((const rm_propset_t *)img->props), mod->name, mod->name);
			continue;
		}
		if (!RM_PropsApplyTexture (rm, m, (const rm_propset_t *)img->props))
			continue;
		R_Printf (PRINT_DEVELOPER, "Mod_ForName: %s: material %s takes the properties of %s\n", mod->name, mp->name, img->name);
		// the images a texture's keys name (environment, metallicRoughness, reflection map)
		if (mp->env == RMP_ENV_PATH && !mp->env_image)
		{
			mp->env_image = GL_FindImage (mp->env_path, it_skin);
			if (!mp->env_image || mp->env_image == r_notexture)
			{
				mp->env_image = NULL;
				mp->env = RMP_ENV_ENGINE;
			}
		}
		if (mp->reflection == RMP_REFL_MAP && mp->refl_path[0] && !mp->refl_image)
		{
			mp->refl_image = GL_FindImage (mp->refl_path, it_skin);
			if (mp->refl_image == r_notexture)
				mp->refl_image = NULL;
		}
		if (mp->mr == RMP_MR_PATH && mp->spec && !mp->mr_image)
		{
			byte	*buf = NULL;
			int		len = ri.FS_LoadFile (mp->mr_path, (void **)&buf);
			char	imgname[MAX_QPATH];
			static int	trcount;

			if (len > 0 && buf)
			{
				Com_sprintf (imgname, sizeof(imgname), "*texmr%d", trcount++);
				mp->mr_image = GL_LoadEmbeddedData (imgname, buf, len);
			}
			if (buf)
				ri.FS_FreeFile (buf);
			if (!mp->mr_image)
				mp->mr = RMP_MR_NONE;
		}
	}
	RM_PropsUpdate (rm);
}

// the glTF colour values are linear, the 1999 engine's colours are display values (sRGB-like): the piecewise sRGB encoding
// (IEC 61966-2-1); values above 1 (emissive strength) continue the same curve
float Mod_LinearToSrgb (float x)
{
	if (x <= 0)
		return 0;
	if (x <= 0.0031308f)
		return 12.92f * x;
	return 1.055f * (float)pow (x, 1.0 / 2.4) - 0.055f;
}

// the bytes of a material slot's image: in the .glb, in the model's arena, or a file beside the model (*tofree: FS_FreeFile it after)
static const byte *Mod_SlotBytes (const rm_material_t *mat, int slot, int ofs, int len, const byte *glb, int *n, void **tofree)
{
	*tofree = NULL;
	*n = len;
	if (ofs >= 0 && glb)
		return glb + ofs;
	if (mat->src_ptr[slot])
		return mat->src_ptr[slot];
	if (mat->src_path[slot][0])
	{
		int		l = ri.FS_LoadFile ((char *)mat->src_path[slot], tofree);

		if (l > 0 && *tofree)
		{
			*n = l;
			return (const byte *)*tofree;
		}
		if (*tofree)
			ri.FS_FreeFile (*tofree);
		*tofree = NULL;
		R_Printf (PRINT_ALL, "Mod_ForName: %s can no longer be read\n", mat->src_path[slot]);
	}
	return NULL;
}

static void Mod_EmbedOptions (gl_embed_t *opt, const rm_material_t *mat, int slot, int scale)
{
	memset (opt, 0, sizeof(*opt));
	opt->scale = scale;
	opt->mul[0] = opt->mul[1] = opt->mul[2] = opt->mul[3] = 1;
	opt->wrap_s = mat->samp[slot][0];
	opt->wrap_t = mat->samp[slot][1];
	opt->min_filter = mat->samp[slot][2];
	opt->mag_filter = mat->samp[slot][3];
}

/*
=================
Mod_PbrImages

The uploads of the materials with shading = pbr (GL_LoadPbr): the base colour (the glTF baseColorTexture, or skin = PATH; the
factor is not baked in: it is a uniform), skin N = PATH, the metallic-roughness texture (or mr texture = PATH), the normal and occlusion
textures (the occlusion texture shares the metallic-roughness upload when it is the same image, sampler, set and transform), the emissive
texture, and the environment image (env = engine: textures/reflmap.tga; PATH). A slot without an image gets the neutral image of its kind
(white, or the flat normal), so the program always samples something. The content of the normal and metallic-roughness images is checked
here, where they are decoded (RM_PbrImageCheck): the errors are counted in mod_pbr_errors. Idempotent per material (pbr_done).
=================
*/
static int	mod_pbr_errors;

static image_t *Mod_PbrNeutral (int kind)
{
	static const char	*names[5] = { "", "*pbr_white", "*pbr_flat", "*pbr_one", "*pbr_grey" };
	image_t				*img = GL_FindPbr (names[kind], kind);
	byte				px[4] = { 255, 255, 255, 255 };

	if (img)
		return img;
	if (kind == PBR_IMG_NORMAL)
		px[0] = px[1] = 128;
	return GL_LoadPbr ((char *)names[kind], px, 1, 1, kind, NULL);
}

// an embedded (or arena, or beside-the-model) image of a material slot
static image_t *Mod_PbrSlot (const char *label, rm_material_t *mat, int slot, int ofs, int len, const byte *glb, int kind)
{
	void		*tofree;
	int			n, w, h;
	const byte	*bytes = Mod_SlotBytes (mat, slot, ofs, len, glb, &n, &tofree);
	const char	*reason = NULL;
	byte		*px;
	char		name[MAX_QPATH];
	gl_embed_t	opt;
	image_t		*img;

	if (!bytes)
		return NULL;

	// an image already uploaded from the same encoded bytes, kind and sampler (the two hands of a view weapon carry the same
	// 4096 x 4096 skin) is shared: no second decode and mip chain. The name is the content: FNV-1a 64 of the bytes and the options.
	Mod_EmbedOptions (&opt, mat, slot, 0);
	{
		unsigned long long	hsh = 14695981039346656037ull;
		int					i;

		for (i = 0; i < n; i++)
			hsh = (hsh ^ bytes[i]) * 1099511628211ull;
		Com_sprintf (name, sizeof(name), "*pbrc_%08x%08x_%d_%d_%d_%d_%d_%d", (unsigned)(hsh >> 32), (unsigned)hsh, n, kind,
			opt.wrap_s, opt.wrap_t, opt.min_filter, opt.mag_filter);
	}
	img = GL_FindPbr (name, kind);
	if (img)
	{
		if (tofree)
			ri.FS_FreeFile (tofree);
		R_Printf (PRINT_DEVELOPER, "GL_LoadPbr: %s: material '%s' shares an upload of the same image (%dx%d)\n", label,
			mat->name[0] ? mat->name : "(unnamed)", img->upload_width, img->upload_height);
		return img;
	}

	px = GL_DecodeImage (bytes, n, &w, &h, &reason);
	if (tofree)
		ri.FS_FreeFile (tofree);
	if (!px)
	{
		RM_Diag (RMD_ERROR, label, 0, "material '%s': an image does not decode: %s", mat->name[0] ? mat->name : "(unnamed)", reason ? reason : "unknown error");
		mod_pbr_errors++;
		return NULL;
	}
	if (RM_PbrImageCheck (label, mat->name[0] ? mat->name : "(unnamed)", slot, px, w, h))
	{
		mod_pbr_errors++;
		free (px);
		return NULL;
	}
	img = GL_LoadPbr (name, px, w, h, kind, &opt);
	free (px);
	return img;
}

// a file named by a .props key (skin = PATH, skin N = PATH, mr texture = PATH, env = PATH / engine)
static image_t *Mod_PbrFile (const char *modname, const char *what, const char *path, int kind)
{
	image_t		*img = GL_FindPbr (path, kind);
	const char	*reason = "";
	int			w, h;
	byte		*px;

	if (img)
		return img;
	px = GL_DecodePath (path, &w, &h, &reason);
	if (!px)
	{
		RM_Diag (RMD_ERROR, modname, 0, "%s %s: %s", what, path, reason);
		mod_pbr_errors++;
		return NULL;
	}
	if (kind == PBR_IMG_DATA && RM_MrSingleChannel (px, w, h))
		RM_Diag (RMD_WARN, modname, 0, "mr texture %s has G = B in every texel: a single-channel map? (roughness is read from G and metallic from B)", path);
	img = GL_LoadPbr ((char *)path, px, w, h, kind, NULL);
	free (px);
	if (img && kind == PBR_IMG_COLOUR)
		img->props = RM_ImagePropsLoad ((char *)path);		// layer 4: the image's own .props (Mod_PropsTextures)
	return img;
}

static void Mod_PbrImages (model_t *mod, rmodel_t *rm, const byte *glb)
{
	char	label[MAX_QPATH + 8];
	int		m, k;

	if (!rm->gltf || !rm->mats)
		return;
	if (!RM_GltfName (mod->name, label, sizeof(label)))
		Com_sprintf (label, sizeof(label), "%s", mod->name);
	for (m = 0; m < rm->num_mats; m++)
	{
		rm_matprops_t	*mp = &rm->mats[m];
		rm_material_t	*mat = (m > 0 && m <= rm->num_materials) ? &rm->materials[m - 1] : NULL;

		if (mp->shading != RMP_SHADING_PBR || mp->pbr_done)
			continue;
		mp->pbr_done = 1;
		// base colour
		mp->pbr_base = NULL;
		if (mp->skin == RMP_SKIN_PATH)
			mp->pbr_base = Mod_PbrFile (mod->name, "skin", mp->skin_path, PBR_IMG_COLOUR);
		else if (mat)
		{
			if (!mat->pbr_base)
				mat->pbr_base = Mod_PbrSlot (label, mat, RM_TEX_BASE, mat->image_ofs, mat->image_len, glb, PBR_IMG_COLOUR);
			mp->pbr_base = mat->pbr_base;
		}
		if (!mp->pbr_base)
			mp->pbr_base = Mod_PbrNeutral (PBR_IMG_COLOUR);
		mp->image = mp->pbr_base;
		for (k = 0; k < mp->num_skinvars; k++)
			mp->skinvars[k].image = Mod_PbrFile (mod->name, "skin N", mp->skinvars[k].path, PBR_IMG_COLOUR);
		// metallic-roughness: mr texture = PATH, the embedded texture (mr = embedded), none
		mp->pbr_mr = NULL;
		if (mp->mr == RMP_MR_PATH)
			mp->pbr_mr = Mod_PbrFile (mod->name, "mr texture", mp->mr_path, PBR_IMG_DATA);
		else if (mp->mr == RMP_MR_EMBEDDED && mat)
		{
			if (!mat->pbr_mr)
				mat->pbr_mr = Mod_PbrSlot (label, mat, RM_TEX_MR, mat->mr_ofs, mat->mr_len, glb, PBR_IMG_DATA);
			mp->pbr_mr = mat->pbr_mr;
		}
		if (!mp->pbr_mr)
			mp->pbr_mr = Mod_PbrNeutral (PBR_IMG_DATA);
		mp->mr_image = mp->pbr_mr;
		if (mat)
		{
			if (mat->has_nrm && !mat->pbr_nrm)
				mat->pbr_nrm = Mod_PbrSlot (label, mat, RM_TEX_NORMAL, mat->nrm_ofs, mat->nrm_len, glb, PBR_IMG_NORMAL);
			if (mat->has_occ && !mat->pbr_occ)
				mat->pbr_occ = mat->occ_same && mat->pbr_mr ? mat->pbr_mr : Mod_PbrSlot (label, mat, RM_TEX_OCCL, mat->occ_ofs, mat->occ_len, glb, PBR_IMG_DATA);
			if (mat->emis_tex && !mat->pbr_emis)
				mat->pbr_emis = Mod_PbrSlot (label, mat, RM_TEX_EMIS, mat->emis_ofs, mat->emis_len, glb, PBR_IMG_COLOUR);
		}
		// the environment of the ambient specular term
		mp->pbr_env = NULL;
		if (mp->env == RMP_ENV_PATH)
			mp->pbr_env = Mod_PbrFile (mod->name, "env", mp->env_path, PBR_IMG_ENV);
		else if (mp->env == RMP_ENV_ENGINE)
			mp->pbr_env = Mod_PbrFile (mod->name, "env = engine:", "textures/reflmap.tga", PBR_IMG_ENV);
		if (mp->pbr_env && mp->pbr_env->lin_mean <= 0)
		{
			RM_Diag (RMD_ERROR, mod->name, 0, "env %s is black (its mean linear luminance is 0): it cannot shape the ambient specular term", mp->pbr_env->name);
			mod_pbr_errors++;
		}
	}
}

/*
=================
Mod_PbrErrors

After Mod_PropsImages, the rules of normal maps and pbr materials of a glTF model (RM_PbrCheck) and the image errors Mod_PbrImages
counted; each problem was printed in one line. Returns the number of errors: the caller rejects the replacement.
=================
*/
cvar_t	*r_pbr;

// pbr materials are drawn as retail ones (as the files without the key) with r_pbr 0 or when the pbr program does not fit the driver
int Mod_PbrDisabled (void)
{
	return !(r_pbr && r_pbr->value) || !glcaps.pbr_ok;
}

int Mod_PbrErrors (rmodel_t *rm, const char *name)
{
	int		bad;

	if (!rm->gltf)
		return 0;
	bad = mod_pbr_errors + RM_PbrCheck (rm, name);
	mod_pbr_errors = 0;
	return bad;
}

// the image an MD3 replacement's shader names, a game file read with the engine's image rules (GL_FindImage: TGA, replacement by
// name, the texture's .props). A TGA the 1999 reader does not take (LoadTGA would drop the client: only true colour, 24 or 32 bit) counts as
// missing. NULL, with one console line, when it is missing.
static image_t *Mod_Md3Image (model_t *mod, const char *path, imagetype_t stype)
{
	int		n = (int)strlen (path);
	image_t	*img;

	if (n > 4 && !Q_stricmp ((char *)path + n - 4, ".tga"))
	{
		byte	*b = NULL;
		int		len = ri.FS_LoadFile ((char *)path, (void **)&b);

		if (len > 0 && b)
		{
			int		ok = len >= 18 && (b[2] == 2 || b[2] == 10) && (b[16] == 24 || b[16] == 32);
			int		topdown = len >= 18 && (b[17] & 0x20);

			ri.FS_FreeFile (b);
			if (ok && topdown)		// (LoadTGA reads every TGA bottom-up, as in 1999; installed community images rely on it, so that is not changed)
				R_Printf (PRINT_ALL, "Mod_ForName: %s: shader image %s is stored top-down (TGA image descriptor bit 5): the engine reads it bottom-up, so it is drawn upside down (save it bottom-up)\n", mod->name, path);
			if (!ok)
			{
				R_Printf (PRINT_ALL, "Mod_ForName: %s: shader image %s is a TGA the engine does not read (true colour, 24 or 32 bit, only): the engine's skin is drawn\n", mod->name, path);
				return NULL;
			}
		}
	}
	img = GL_FindImage ((char *)path, stype);
	if (!img || img == r_notexture)
	{
		R_Printf (PRINT_ALL, "Mod_ForName: %s: shader %s: no such image (the engine's skin is drawn)\n", mod->name, path);
		return NULL;
	}
	return img;
}

void Mod_PropsImages (model_t *mod, rmodel_t *rm, const byte *glb)
{
	imagetype_t	stype = rm->props.skin_scale == RMP_TEXSCALE_INTENSITY ? it_skin : it_sprite;
	gl_embed_t	opt;
	char		imgname[MAX_QPATH], skinname[MAX_SKINNAME + 1];
	static int	imgcount, mrcount;
	int			i, m, asked = 0, found = 0, md3_said = 0;

	mod_pbr_errors = 0;
	if (rm->gltf && rm->num_materials > 0 && glb)
	{
		for (m = 0; m < rm->num_meshes; m++)
		{
			rm_matprops_t	*mp = &rm->mats[rm->meshes[m].mat];
			rm_material_t	*mat;

			if (!rm->meshes[m].material)
				continue;
			if (rm->num_skinnames != 0 && mp->skin == RMP_SKIN_ENGINE)
			{
				// the engine's skin wins; an existing shader image that is not drawn is said once
				const char	*sp = rm->materials[rm->meshes[m].material - 1].src_path[RM_TEX_BASE];

				if (rm->md3 && !md3_said && sp[0] && ri.FS_LoadFile ((char *)sp, NULL) > 0)
				{
					R_Printf (PRINT_ALL, "Mod_ForName: %s: its MD3 shader image %s is not drawn: the original names a skin, which is (write `skin = embedded` in %s.props to draw the MD3's own)\n",
						mod->name, sp, mod->name);
					md3_said = 1;
				}
				continue;
			}
			if (mp->shading == RMP_SHADING_PBR)
				continue;			// handled by Mod_PbrImages
			mat = &rm->materials[rm->meshes[m].material - 1];
			if (mat->image)
				continue;
			if (rm->md3)
			{
				mat->image = Mod_Md3Image (mod, mat->src_path[RM_TEX_BASE], stype);
				continue;
			}
			// the material's own base colour: baseColorTexture x baseColorFactor, or the factor alone (glTF 2.0 3.9.2); the
			// factor is linear and the engine works in display space, so it is encoded with the sRGB transfer function first (alpha stays linear)
			Mod_EmbedOptions (&opt, mat, RM_TEX_BASE, 0);
			for (i = 0; i < 3; i++)
				opt.mul[i] = Mod_LinearToSrgb (mat->base[i]);
			opt.mul[3] = mat->base[3];
			{
				void		*tofree;
				int			bn;
				const byte	*bytes = Mod_SlotBytes (mat, RM_TEX_BASE, mat->image_ofs, mat->image_len, glb, &bn, &tofree);

				if (!bytes && !rm->synth_origin && opt.mul[0] == 1 && opt.mul[1] == 1 && opt.mul[2] == 1 && opt.mul[3] == 1)
					continue;			// no texture, white: nothing of its own (the original's rules stay; a glTF-only model has none: white)
				Com_sprintf (imgname, sizeof(imgname), "*glb%d", imgcount++);
				mat->image = GL_LoadEmbeddedEx (imgname, bytes, bn, &opt);
				if (tofree)
					ri.FS_FreeFile (tofree);
			}
		}
		for (m = 0; m < rm->num_materials; m++)
		{
			rm_material_t	*mat = &rm->materials[m];

			if (!mat->mr_image && (mat->mr_ofs >= 0 || mat->src_ptr[RM_TEX_MR] || mat->src_path[RM_TEX_MR][0]) && rm->mats[m + 1].spec)
			{
				void		*tofree;
				int			bn;
				const byte	*bytes = Mod_SlotBytes (mat, RM_TEX_MR, mat->mr_ofs, mat->mr_len, glb, &bn, &tofree);

				Com_sprintf (imgname, sizeof(imgname), "*glbmr%d", mrcount++);
				Mod_EmbedOptions (&opt, mat, RM_TEX_MR, 3);			// data, not colour: raw
				if (bytes)
					mat->mr_image = GL_LoadEmbeddedEx (imgname, bytes, bn, &opt);
				if (tofree)
					ri.FS_FreeFile (tofree);
			}
			// emission (glTF 2.0 3.9.3, KHR_materials_emissive_strength): emissiveTexture x emissiveFactor x strength, the factor sRGB-encoded and
			// baked into the texels like the base colour factor (each texel clamped at 255: the emission is added to the lit colour, which the frame buffer
			// clamps at 1 anyway), or the factor alone as a solid image; emitted light, so gamma only (the intensity brightening of skins makes
			// up for the dim 1999 lighting)
			if (!mat->emis_image && (mat->emis[0] > 0 || mat->emis[1] > 0 || mat->emis[2] > 0) && rm->mats[m + 1].shading != RMP_SHADING_PBR)
			{
				Com_sprintf (imgname, sizeof(imgname), "*glbem%d", mrcount++);
				Mod_EmbedOptions (&opt, mat, RM_TEX_EMIS, 2);
				for (i = 0; i < 3; i++)
					opt.mul[i] = Mod_LinearToSrgb (mat->emis[i]);		// above 1 with a strength: each texel is clamped at 255
				{
					void		*tofree;
					int			bn;
					const byte	*bytes = Mod_SlotBytes (mat, RM_TEX_EMIS, mat->emis_ofs, mat->emis_len, glb, &bn, &tofree);

					mat->emis_image = GL_LoadEmbeddedEx (imgname, bytes, bn, &opt);		// (no bytes: the factor alone)
					if (tofree)
						ri.FS_FreeFile (tofree);
				}
			}
		}
		for (m = 0; m < rm->num_materials; m++)
		{
			if (rm->mats[m + 1].shading == RMP_SHADING_PBR)
				continue;
			rm->mats[m + 1].image = rm->materials[m].image;
			if (rm->mats[m + 1].mr == RMP_MR_EMBEDDED)
				rm->mats[m + 1].mr_image = rm->materials[m].mr_image;
		}
	}

	// register all skins (MD2: it_skin; MDX: it_sprite, except for the player/actor body parts, which get theirs from
	// R_AddModelSkin: the loader leaves their names out)
	for (i = 0; i < rm->num_skinnames; i++)
	{
		memcpy (skinname, rm->skinnames[i], MAX_SKINNAME);
		skinname[MAX_SKINNAME] = 0;
		mod->skins[i] = GL_FindImage (skinname, stype);
	}

	// the materials with shading = pbr get their own uploads, and none of the retail ones below
	Mod_PbrImages (mod, rm, glb);

	// env = PATH (an environment image instead of the engine's reflection map), mr texture = PATH (a metallicRoughness image: data, PNG / JPEG)
	for (m = 0; m < rm->num_mats; m++)
	{
		rm_matprops_t	*mp = &rm->mats[m];

		if (mp->shading == RMP_SHADING_PBR)
			continue;

		if (mp->env == RMP_ENV_PATH)
		{
			mp->env_image = GL_FindImage (mp->env_path, it_skin);
			if (!mp->env_image || mp->env_image == r_notexture)
			{
				R_Printf (PRINT_ALL, "Mod_ForName: %s: env %s: no such image (the engine's reflection map is used)\n", mod->name, mp->env_path);
				mp->env_image = NULL;
				mp->env = RMP_ENV_ENGINE;
			}
		}
		if (mp->mr == RMP_MR_PATH && mp->spec)
		{
			byte	*buf = NULL;
			int		len = ri.FS_LoadFile (mp->mr_path, (void **)&buf);

			mp->mr_image = NULL;
			if (len > 0 && buf)
			{
				Com_sprintf (imgname, sizeof(imgname), "*glbmr%d", mrcount++);
				mp->mr_image = GL_LoadEmbeddedData (imgname, buf, len);
			}
			if (buf)
				ri.FS_FreeFile (buf);
			if (!mp->mr_image)
			{
				R_Printf (PRINT_ALL, "Mod_ForName: %s: mr texture %s: no such PNG / JPEG image (the factors are used)\n", mod->name, mp->mr_path);
				mp->mr = RMP_MR_NONE;
			}
		}
		else if (mp->mr == RMP_MR_NONE)
			mp->mr_image = NULL;
	}

	// skin = embedded / PATH: the material's own image wins over the original's skin, entity skins and part skins
	for (m = 0; m < rm->num_mats; m++)
	{
		rm_matprops_t	*mp = &rm->mats[m];

		if (mp->skin == RMP_SKIN_ENGINE || mp->shading == RMP_SHADING_PBR)
			continue;
		asked = 1;
		if (mp->skin == RMP_SKIN_PATH)
		{
			image_t	*pathimg = GL_FindImage (mp->skin_path, stype);

			if (!pathimg || pathimg == r_notexture)
				R_Printf (PRINT_ALL, "Mod_ForName: %s: skin %s: no such image (the embedded image is used)\n", mod->name, mp->skin_path);
			else
				mp->image = pathimg;
		}
		if (!mp->image)
			mp->skin = RMP_SKIN_ENGINE;
	}
	if (asked)
	{
		for (m = 0; m < rm->num_meshes; m++)
		{
			rm_matprops_t	*mp = &rm->mats[rm->meshes[m].mat];

			if (mp->skin == RMP_SKIN_ENGINE || !mp->image || mp->shading == RMP_SHADING_PBR)
				continue;
			found++;
			// reflection = auto follows the model's own skin when it has one: a developer note when that changes the decision
			if (m == 0 && mod->skins[0] && !mp->image->pending && !mod->skins[0]->pending && mp->image->has_alpha != mod->skins[0]->has_alpha)
				R_Printf (PRINT_DEVELOPER, "Mod_ForName: %s: the own skin %s alpha, the original's skin %s: the two-pass reflection follows the own skin (reflection = auto)\n",
					mod->name, mp->image->has_alpha ? "has" : "has no", mod->skins[0]->has_alpha ? "has" : "has none");
		}
		if (!found)
			R_Printf (PRINT_ALL, "Mod_ForName: %s: skin = embedded / PATH, but no material has a base-colour image (embedded PNG / JPEG) and no usable PATH: the original's skin is used\n", mod->name);
		else
			R_Printf (PRINT_ALL, "Mod_ForName: %s uses its own skin (%i meshes)\n", mod->name, found);
	}

	// skin N = PATH (the image for skin number N: skinnum, part skins, pain-skin slots) and reflection = PATH (the map of the two-pass reflection)
	for (m = 0; m < rm->num_mats; m++)
	{
		rm_matprops_t	*mp = &rm->mats[m];
		int				k;

		if (mp->shading == RMP_SHADING_PBR)
			continue;
		for (k = 0; k < mp->num_skinvars; k++)
		{
			mp->skinvars[k].image = GL_FindImage (mp->skinvars[k].path, stype);
			if (!mp->skinvars[k].image || mp->skinvars[k].image == r_notexture)
			{
				R_Printf (PRINT_ALL, "Mod_ForName: %s: skin %i %s: no such image (the engine's skin is used)\n", mod->name, mp->skinvars[k].num, mp->skinvars[k].path);
				mp->skinvars[k].image = NULL;
			}
		}
		if (mp->reflection == RMP_REFL_MAP && mp->refl_path[0])
		{
			mp->refl_image = GL_FindImage (mp->refl_path, it_skin);
			if (!mp->refl_image || mp->refl_image == r_notexture)
			{
				R_Printf (PRINT_ALL, "Mod_ForName: %s: reflection %s: no such image (the engine's reflection map is used)\n", mod->name, mp->refl_path);
				mp->refl_image = NULL;
			}
		}
	}
	RM_PropsUpdate (rm);
	Mod_PropsTextures (mod);
	Mod_PbrImages (mod, rm, glb);			// a material an image's own .props made pbr (layer 4)
}

// hires/X.mdx / hires/X.md2 from the community patch's overlay (r_hires), same format as the original; the rank rule of
// the other replacements (a mod's own original beats main/hires). NULL when there is none.
static byte *Mod_FindHires (const char *name, int *len)
{
	char			alt[MAX_QPATH + 8];
	void			*buf = NULL;
	int				orank, rrank, n;

	if (!r_hires || !r_hires->value || strlen (name) + 6 >= sizeof(alt))
		return NULL;
	Com_sprintf (alt, sizeof(alt), "hires/%s", name);
	if (ri.FS_LoadFile (alt, NULL) <= 0)
		return NULL;
	orank = ri.FS_FileGamedir ((char *)name);
	rrank = ri.FS_FileGamedir (alt);
	if (orank >= 0 && rrank < orank)
	{
		R_Printf (PRINT_DEVELOPER, "Mod_ForName: %s ignored, %s comes from a higher-priority game directory\n", alt, name);
		return NULL;
	}
	n = ri.FS_LoadFile (alt, &buf);
	if (n <= 0 || !buf)
		return NULL;
	*len = n;
	return (byte *)buf;
}

static void Mod_LoadAliasModel (model_t *mod, void *buffer)
{
	Mod_LoadAliasModelEx (mod, buffer, NULL, 0, 0);
}

// buffer: the original's file (X.mdx / X.md2), loaded and replaced as before; or NULL with gonly: a glTF-only model or, with
// gkind RM_REP_MD3, an MD3-only model, whose synthetic original (RM_GltfOrigin / RM_Md3Origin) supplies what an original
// would; gonly is freed here (FS_FreeFile)
static void Mod_LoadAliasModelEx (model_t *mod, void *buffer, byte *gonly, int gonlylen, int gkind)
{
	rm_arena_t	arena, orig_arena, garena;
	rm_error_t	err;
	rmodel_t	*rm, *rm0;
	size_t		total;
	int			glblen = 0, use_gltf = 0, kind = RM_REP_GLB;
	byte		*glb;
	int			hireslen = 0, use_hires = 0;
	byte		*hires = NULL;

	RM_ArenaInit (&orig_arena, 0);
	orig_arena.file_only = 1;		// the original as its file has it: r_dewobble runs once, in the real load below
	if (gonly)
		rm0 = gkind == RM_REP_MD3 ? RM_Md3Origin (&orig_arena, mod->name, gonly, gonlylen, &err) : RM_GltfOrigin (&orig_arena, mod->name, gonly, gonlylen, &err);
	else
		rm0 = RM_Load (&orig_arena, mod->name, (const byte *)buffer, modfilelen, 0, &err);
	if (!rm0)
	{
		RM_ArenaFree (&orig_arena);
		if (gonly)
			ri.FS_FreeFile (gonly);
		if (gonly && gkind == RM_REP_MD3)
			ri.Sys_Error (ERR_DROP, "Mod_ForName: MD3-only model %s rejected: %s", mod->name, err.drop_msg);		// (the synthetic original checks the file)
		ri.Sys_Error (ERR_DROP, "%s", err.drop_msg);
	}
	total = orig_arena.total;

	// a replacement X.glb for X.mdx / X.md2: the original above supplies the frame count, the emitters and the
	// sub-object structure; a first load into a malloc'd arena sizes the hunk and shows whether the file is acceptable
	if (gonly)
	{
		glb = gonly;
		glblen = gonlylen;
		kind = gkind == RM_REP_MD3 ? RM_REP_MD3 : RM_REP_GLB;
	}
	else
		glb = RM_FindReplacement (mod->name, &glblen, &kind);		// X.glb, X.gltf or X.md3
	if (glb)
	{
		RM_ArenaInit (&garena, 0);
		garena.sizing = 1;
		rm = kind == RM_REP_MD3 ? RM_LoadMd3 (&garena, mod->name, rm0, glb, glblen, 0, &err) : RM_LoadGltf (&garena, mod->name, rm0, glb, glblen, 0, &err);
		if (rm)
		{
			use_gltf = 1;
			total += garena.total;		// the original's size stays in the reservation: it is the fallback below (Hunk_End counts committed bytes only)
		}
		else if (gonly)
		{
			// a glTF-only or MD3-only model has nothing to fall back to
			RM_ArenaFree (&garena);
			RM_ArenaFree (&orig_arena);
			ri.FS_FreeFile (gonly);
			ri.Sys_Error (ERR_DROP, "Mod_ForName: %s-only model %s rejected: %s", RM_RepFormat (kind), mod->name, err.drop_msg);
		}
		else
			R_Printf (PRINT_ALL, "Mod_ForName: replacement for %s rejected: %s (using the original)\n", mod->name, err.drop_msg);
		RM_ArenaFree (&garena);
	}

	// with no .glb, hires/X.mdx|md2 (the patch's overlay). The original still has to load (above); the hires file must have its frame count
	if (!use_gltf && (hires = Mod_FindHires (mod->name, &hireslen)) != NULL)
	{
		RM_ArenaInit (&garena, 0);
		garena.file_only = 1;
		rm = RM_Load (&garena, mod->name, hires, hireslen, 0, &err);
		if (rm && rm->num_frames == rm0->num_frames)
		{
			use_hires = 1;
			total += garena.total;
		}
		else
			R_Printf (PRINT_ALL, "Mod_ForName: hires/%s rejected: %s (using the original)\n", mod->name,
				rm ? "its frame count differs from the original's" : err.drop_msg);
		RM_ArenaFree (&garena);
	}

#ifdef KP_OPTIONAL_RAGDOLL
	if (!use_gltf && !gonly && buffer && modfilelen > 0 && rm0->source == RM_SRC_MDX &&
		(!strncmp (mod->name, "models/actors/", 14) || !strncmp (mod->name, "players/", 8)))
		total += (size_t)modfilelen + 32;
#endif
	loadmodel->extradata = Hunk_Begin ((int)total + 0x1000);
	RM_ArenaInit (&arena, 1);
	rm = NULL;
	if (use_gltf)
	{
		rm = kind == RM_REP_MD3 ? RM_LoadMd3 (&arena, mod->name, rm0, glb, glblen, 1, &err) : RM_LoadGltf (&arena, mod->name, rm0, glb, glblen, 1, &err);
		if (!rm)
			R_Printf (PRINT_ALL, "Mod_ForName: replacement for %s rejected: %s (using the original)\n", mod->name, err.drop_msg);
		else if (gonly)
			R_Printf (PRINT_DEVELOPER, "Mod_ForName: %s loaded from its %s file (no MD2/MDX file)\n", mod->name, RM_RepFormat (kind));
		else
			R_Printf (PRINT_DEVELOPER, "Mod_ForName: %s replaced by its %s file\n", mod->name, kind == RM_REP_MD3 ? "MD3" : "glTF");
	}
	if (!rm && use_hires)
	{
		rm = RM_Load (&arena, mod->name, hires, hireslen, 1, &err);
		if (rm)
			R_Printf (PRINT_DEVELOPER, "Mod_ForName: %s replaced by hires/%s\n", mod->name, mod->name);
	}
	if (hires)
		ri.FS_FreeFile (hires);
	if (!rm && !gonly)
		rm = RM_Load (&arena, mod->name, (const byte *)buffer, modfilelen, 1, &err);
	if (!rm)
	{
		if (glb)
			ri.FS_FreeFile (glb);
		RM_ArenaFree (&orig_arena);
		ri.Sys_Error (ERR_DROP, "%s", err.drop_msg);
	}
	mod->rm = rm;
	mod->type = mod_alias;
#ifdef KP_OPTIONAL_RAGDOLL
	if (!rm->gltf && !gonly && buffer && modfilelen > 0 && rm->source == RM_SRC_MDX &&
		(!strncmp (mod->name, "models/actors/", 14) || !strncmp (mod->name, "players/", 8)))
	{
		byte *raw_copy = Hunk_Alloc (modfilelen);
		memcpy (raw_copy, buffer, modfilelen);
		rm->raw_mdx = raw_copy;
		rm->raw_mdx_bytes = (unsigned int)modfilelen;
	}
#endif

	// the property model: every value the draw reads, resolved from the layers (gl_rmprops.c); then the images the
	// properties name are registered: the skins, the embedded and PATH skins, the metallicRoughness images
	rmp_report = Mod_PropsReport;
	rm_pbr_disabled = Mod_PbrDisabled ();
	RM_PropsResolve (rm, mod->name, RMP_RESOLVE_IMAGES);
	if (rm->props.pbr_off)
		R_Printf (PRINT_DEVELOPER, "Mod_ForName: %s: its pbr materials are drawn with retail shading (%s)\n", mod->name,
			!glcaps.pbr_ok ? glcaps.pbr_reason : "r_pbr 0");
	RM_GltfColourCheck (rm, mod->name);			// a glTF base colour factor the resolved skin does not show, and how colours are drawn
	Mod_PropsImages (mod, rm, glb);
	if (rm->gltf)
	{
		// the rules of normal maps and pbr materials, after every layer of properties and the images (fail early: one line per
		// problem above, then the replacement is rejected as a whole and the original drawn; a glTF-only model has nothing to fall back to)
		int		bad = Mod_PbrErrors (rm, mod->name);

		if (bad)
		{
			if (gonly)
			{
				RM_ArenaFree (&orig_arena);
				ri.FS_FreeFile (gonly);
				ri.Sys_Error (ERR_DROP, "Mod_ForName: %s-only model %s rejected: %i error(s) of its materials (above)", RM_RepFormat (kind), mod->name, bad);
			}
			R_Printf (PRINT_ALL, "Mod_ForName: replacement for %s rejected: %i error(s) of its materials (above) (using the original)\n", mod->name, bad);
			rm = RM_Load (&arena, mod->name, (const byte *)buffer, modfilelen, 1, &err);
			if (!rm)
			{
				if (glb)
					ri.FS_FreeFile (glb);
				RM_ArenaFree (&orig_arena);
				ri.Sys_Error (ERR_DROP, "%s", err.drop_msg);
			}
			mod->rm = rm;
#ifdef KP_OPTIONAL_RAGDOLL
			if (!rm->gltf && !gonly && buffer && modfilelen > 0 && rm->source == RM_SRC_MDX &&
				(!strncmp (mod->name, "models/actors/", 14) || !strncmp (mod->name, "players/", 8)))
			{
				byte *raw_copy = Hunk_Alloc (modfilelen);
				memcpy (raw_copy, buffer, modfilelen);
				rm->raw_mdx = raw_copy;
				rm->raw_mdx_bytes = (unsigned int)modfilelen;
			}
#endif
			RM_PropsResolve (rm, mod->name, RMP_RESOLVE_IMAGES);
			Mod_PropsImages (mod, rm, NULL);
		}
	}
	if (glb)
		ri.FS_FreeFile (glb);
	RM_ArenaFree (&orig_arena);

	// the sidecar's animation declaration; a bad one is reported and the model loads without it
	{
		char	amsg[160];

		if (RM_AnimAttach (rm, mod->name, amsg, sizeof(amsg)) < 0)
			R_Printf (PRINT_ALL, "Mod_ForName: animation declaration for %s rejected: %s (the model loads without it)\n", mod->name, amsg);
	}

	mod->mins[0] = -32;
	mod->mins[1] = -32;
	mod->mins[2] = -32;
	mod->maxs[0] = 32;
	mod->maxs[1] = 32;
	mod->maxs[2] = 32;

	// the GPU path's vertex buffers (gl_rmgpu.c); Mod_Free releases them
	RMG_Upload (rm);
	RM_WarmModel (mod);			// every program the model's materials can select, built now, not at its first draw
}

/*
==============================================================================

SPRITE MODELS

==============================================================================
*/

/*
=================
Mod_LoadSpriteModel
=================
*/
static void Mod_LoadSpriteModel (model_t *mod, void *buffer)
{
	dsprite_t	*sprin, *sprout;
	int			i, numframes;

	// the header and the frames the header counts are inside the file
	if (modfilelen < (int)offsetof (dsprite_t, frames))
		ri.Sys_Error (ERR_DROP, "%s is shorter than a sprite's header", mod->name);
	sprin = (dsprite_t *)buffer;
	numframes = LittleLong (sprin->numframes);

	if (LittleLong (sprin->version) != SPRITE_VERSION)
		ri.Sys_Error (ERR_DROP, "%s has wrong version number (%i should be %i)",
				 mod->name, LittleLong (sprin->version), SPRITE_VERSION);

	if (numframes > MAX_MD2SKINS)
		ri.Sys_Error (ERR_DROP, "%s has too many frames (%i > %i)",
				 mod->name, numframes, MAX_MD2SKINS);
	if (numframes < 1)
		ri.Sys_Error (ERR_DROP, "%s has no frames", mod->name);
	if (modfilelen < (int)offsetof (dsprite_t, frames) + numframes * (int)sizeof(dsprframe_t))
		ri.Sys_Error (ERR_DROP, "%s is shorter than its %i frames", mod->name, numframes);

	sprout = Hunk_Alloc (offsetof (dsprite_t, frames) + numframes * sizeof(dsprframe_t));
	sprout->ident = LittleLong (sprin->ident);
	sprout->version = LittleLong (sprin->version);
	sprout->numframes = numframes;

	// byte swap everything
	for (i=0 ; i<sprout->numframes ; i++)
	{
		sprout->frames[i].width = LittleLong (sprin->frames[i].width);
		sprout->frames[i].height = LittleLong (sprin->frames[i].height);
		sprout->frames[i].origin_x = LittleLong (sprin->frames[i].origin_x);
		sprout->frames[i].origin_y = LittleLong (sprin->frames[i].origin_y);
		memcpy (sprout->frames[i].name, sprin->frames[i].name, MAX_SKINNAME);
		sprout->frames[i].name[MAX_SKINNAME - 1] = 0;
		mod->skins[i] = GL_FindImage (sprout->frames[i].name,
			it_sprite);
	}

	mod->type = mod_sprite;

	// the sprite model's own .props beside it (effect keys, no blocks)
	mod->fxprops = NULL;
	{
		rm_propset_t	*set = FX_PropsLoad (mod->name, RMP_FILE_SPRITE);

		if (set)
		{
			fx_props_t	*fp = (fx_props_t *)Hunk_Alloc (sizeof (fx_props_t)), d;

			FX_PropsDefaults (fp);
			FX_PropsDerive (fp, -1, sprout->numframes > 0 ? sprout->frames[0].name : NULL, NULL);
			d = *fp;
			FX_PropsApply (fp, -1, set, 5, rmp_report, mod->name);
			FX_PropsDiffers (fp, &d);
			free (set);
			if (fp->differs)
				mod->fxprops = fp;
		}
	}
}

//=============================================================================

/*
@@@@@@@@@@@@@@@@@@@@@
R_BeginRegistration

Specifies the model that will be used as the world
@@@@@@@@@@@@@@@@@@@@@
*/
void R_BeginRegistration (char *mapName)
{
	char	bspPath[MAX_QPATH];

	// every model goes, the old world included, so the world is always the first slot
	Mod_FreeAll ();
	r_worldmodel = NULL;
	GL_ImageAsyncRegistering (true);
	GL_ImageAsyncFlush (true);
	GL_ClearImageNegCache ();

	// "pawn" maps keep the images of the previous sequence
	if (!strstr (mapName, "pawn"))
		registration_sequence++;

	RMG_LateReset ();
	R_LogStatsNewMap ();

	r_oldviewcluster = -1;		// the visible leaves are marked again

	Com_sprintf (bspPath, sizeof(bspPath), "maps/%s.bsp", mapName);

	// flushmap is read by the engine's collision map loader; make the cvar exist
	ri.Cvar_Get ("flushmap", "0", 0);
	r_worldmodel = Mod_ForName(bspPath, true);

	r_viewcluster = -1;
}


/*
@@@@@@@@@@@@@@@@@@@@@
R_RegisterModel

@@@@@@@@@@@@@@@@@@@@@
*/
struct model_s *R_RegisterModel (char *name)
{
	model_t		*model;
	int			index;
	dsprite_t	*spriteHeader;

	model = Mod_ForName (name, false);
	if (!model)
		return NULL;

	model->registration_sequence = registration_sequence;

	// register any images used by the model (alias model skins come through R_AddModelSkin)
	if (model->type == mod_sprite)
	{
		spriteHeader = (dsprite_t *)model->extradata;
		for (index = 0; index < spriteHeader->numframes; index++)
			model->skins[index] = GL_FindImage (spriteHeader->frames[index].name, it_sprite);
	}
	else if (model->type == mod_brush)
	{
		for (index = 0; index < model->numtexinfo; index++)
			model->texinfo[index].image->registration_sequence = registration_sequence;
	}
	return model;
}


/*
@@@@@@@@@@@@@@@@@@@@@
R_AddModelSkin

Adds a skin to a character model. The image lives next to the model, named
<model>_<skin>.tga; some model directories share the skins of another one.
@@@@@@@@@@@@@@@@@@@@@
*/

// a model directory whose skins are found in another directory
typedef struct
{
	char	*dir;		// model directory
	char	*need;		// and this must also be in the path (NULL: no condition)
	char	*skindir;	// directory holding the skins
} skindir_t;

// checked in this order; the first match is used
static const skindir_t	skin_dirs[] =
{
	{"/punk/",		NULL,		"/thug/"},
	{"/thug_sit/",	NULL,		"/thug/"},
	{"/bitch_sit/",	NULL,		"/bitch/"},
	{"/whore/",		NULL,		"/bitch/"},
	{"/shorty/",	"/legs",	"/thug/"},
	{"/shorty/",	NULL,		"/runt/"},
	{"/runt/",		"/legs",	"/thug/"},
	{"/bum_sit/",	NULL,		"/thug/"},
};

// head models whose skins are the plain head skins (first match is used)
static char	*skin_heads[] = {"/bald_", "/ski_", "/weld_", "/pony_"};

// bounded string copy, always terminated
// GCC sees no terminator once the copy is inlined into a caller whose source is size - 1 characters long
#if defined __GNUC__ && !defined __clang__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wstringop-truncation"
#endif
static void Mod_CopyName (char *dest, const char *source, int destSize)
{
	strncpy (dest, source, destSize - 1);
	dest[destSize - 1] = 0;
}
#if defined __GNUC__ && !defined __clang__
#pragma GCC diagnostic pop
#endif

image_t *Mod_FindActorSkin (struct model_s *model, const char *name)
{
	char	skinPath[MAX_QPATH], modelBase[MAX_QPATH], scratch[MAX_QPATH], baseScratch[MAX_QPATH];
	char	skinCode[32];
	char	*found;
	int		index, nameLen, origLen, isPain = 0;
	float	painVal;
	image_t	*img;

	if (!model || !name || !name[0])
		return NULL;

	// model name without its extension
	Mod_CopyName (skinPath, model->name, sizeof(skinPath));
	nameLen = (int)strlen (skinPath);
	if (nameLen >= 4)
		skinPath[nameLen - 4] = 0;

	Mod_CopyName (skinCode, name, sizeof(skinCode));
	origLen = (int)strlen (skinCode);

	// pain skins: 0 never, 1 only the heavier one, 2 both
	painVal = r_painskins ? r_painskins->value : 1.0f;
	if (origLen >= 2 && skinCode[origLen - 2] == 'p' &&
		(skinCode[origLen - 1] == '1' || skinCode[origLen - 1] == '2'))
	{
		isPain = 1;
		if (!(painVal > 0.0f))
		{
			skinCode[origLen - 2] = 0;
			isPain = 0;
		}
		else if (painVal < 2.0f)
		{
			if (skinCode[origLen - 1] == '1')
				skinCode[origLen - 1] = '2';
		}
	}

	found = strrchr (skinPath, '/');
	Mod_CopyName (modelBase, found ? found + 1 : skinPath, sizeof(modelBase));

	for (index = 0; index < (int)(sizeof(skin_dirs) / sizeof(skin_dirs[0])); index++)
	{
		found = strstr (skinPath, skin_dirs[index].dir);
		if (!found || (skin_dirs[index].need && !strstr (skinPath, skin_dirs[index].need)))
			continue;
		*found = 0;
		Com_sprintf (scratch, sizeof(scratch), "%s%s%s", skinPath, skin_dirs[index].skindir, modelBase);
		Mod_CopyName (skinPath, scratch, sizeof(skinPath));
		break;
	}

	for (index = 0; index < (int)(sizeof(skin_heads) / sizeof(skin_heads[0])); index++)
	{
		found = strstr (skinPath, skin_heads[index]);
		if (!found)
			continue;
		*found = 0;
		Mod_CopyName (scratch, skinPath, sizeof(scratch));
		Com_sprintf (skinPath, sizeof(skinPath), "%s/head", scratch);
		break;
	}

	Com_sprintf (scratch, sizeof(scratch), "%s_%s.tga", skinPath, skinCode);
	img = NULL;
	if (isPain && origLen > 2 && ri.FS_FileGamedir
		&& r_painskins_fallback && r_painskins_fallback->value > 0.0f)
	{
		int base_rank, pain_rank;
		Com_sprintf (baseScratch, sizeof(baseScratch), "%s_%.*s.tga", skinPath, origLen - 2, name);
		base_rank = ri.FS_FileGamedir (baseScratch);
		pain_rank = ri.FS_FileGamedir (scratch);
		if (base_rank >= 0 && pain_rank >= 0 && pain_rank < base_rank)
			img = NULL; /* Mod overrode base skin without shipping pain skin -> fall through to overlay */
		else
			img = GL_FindImage (scratch, it_sprite);
	}
	else
	{
		img = GL_FindImage (scratch, it_sprite);
	}
	if (!img && isPain && origLen > 2)
	{
		// Missing p1/p2 on a custom skin: fall back to the undamaged base skin rather than
		// returning NULL and shifting subsequent (base, p1, p2) slots, then synthesize a
		// cached pain overlay when r_painskins_fallback is active.
		Com_sprintf (baseScratch, sizeof(baseScratch), "%s_%.*s.tga", skinPath, origLen - 2, name);
		img = GL_FindImage (baseScratch, it_sprite);
		if (img && img->pending)
			GL_ImageAsyncFlush (true);
		if (img && img != r_notexture && !img->pending && (!r_notexture || img->texnum != r_notexture->texnum))
		{
			int pain_lvl = (skinCode[origLen - 1] == '1') ? 1 : 2;
			image_t *ovr = R_BuildPainSkinOverlay (img, pain_lvl);
			if (ovr)
				img = ovr;
		}
	}
	return img;
}

void R_AddModelSkin (struct model_s *model, char *name)
{
	int		index;
	image_t	*img;

	if (!model || !name || !name[0])
		return;

	img = Mod_FindActorSkin (model, name);
	if (!img)
		img = r_notexture;

	// the first free skin slot (always occupy the slot so a missing custom texture cannot
	// shift subsequent 3-slot (base, p1, p2) groups into hurt skins)
	for (index = 0; index < MAX_MD2SKINS; index++)
	{
		if (model->skins[index])
			continue;
		model->skins[index] = img;
		if (index == 0)
			Mod_PropsTextures (model);
		break;
	}
}


/*
@@@@@@@@@@@@@@@@@@@@@
R_EndRegistration

@@@@@@@@@@@@@@@@@@@@@
*/
void R_EndRegistration (void)
{
	int		slot;
	model_t	*model;

	Mod_DiscardRefused ();
	for (slot = 0; (model = Mod_KnownModel (slot)) != NULL; slot++)
	{
		if (!model->name[0])
			continue;
		if (model->registration_sequence != registration_sequence)
			Mod_Free (model);		// not needed by this map
	}

	GL_FreeUnusedImages ();
	GL_ImageAsyncRegistering (false);
	FL_WarmShaders ();
	WN_WarmShaders ();
	RMG_PrintTotals ();
}


//=============================================================================

/*
================
Mod_Free
================
*/
void Mod_Free (model_t *model)
{
	if (model->type == mod_alias && model->rm)
	{
		RM_AnimFree (model->rm);
		RM_PropsFree (model->rm);
		RMG_Free (model->rm);
	}
	else if (model->type == mod_brush)
	{
		if (model == r_worldmodel)
			R_EntColor_Clear ();
		RC_FreeModel (model);
		RW_FreeModel (model);
		WN_FreeModel (model);
		OVL_FreeModel (model);
	}
	Hunk_Free (model->extradata);
	memset (model, 0, sizeof(*model));
}

/*
================
Mod_FreeAll
================
*/
void Mod_FreeAll (void)
{
	int		i;
	model_t	*mod;

	Mod_ClearNegCache ();
	Mod_DiscardRefused ();
	for (i = 0; (mod = Mod_KnownModel (i)) != NULL; i++)
	{
		if (mod->extradatasize)
			Mod_Free (mod);
	}
}

/*
================
Mod_Shutdown

Frees every model and the table's blocks
================
*/
void Mod_Shutdown (void)
{
	int		i;

	Mod_FreeAll ();
	R_EntColor_Clear ();
	free (mod_inline);
	mod_inline = NULL;
	mod_maxinline = 0;
	for (i = 0; i * MOD_BLOCK_MODELS < mod_numknown; i++)
		free (mod_blocks[i]);
	free (mod_blocks);
	mod_blocks = NULL;
	mod_numknown = 0;
}
