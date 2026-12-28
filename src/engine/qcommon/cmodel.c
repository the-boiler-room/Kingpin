/*
Copyright (C) 1997-2001 Id Software, Inc.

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
// cmodel.c -- model loading

#define KPLOG_AREA	LA_MAP		// this file's prints are in this log area (qcommon.h, kplog.h)
#include "qcommon.h"

typedef struct
{
	cplane_t	*plane;
	int			children[2];		// negative numbers are leafs
} cnode_t;

typedef struct
{
	cplane_t	*plane;
	mapsurface_t	*surface;
} cbrushside_t;

typedef struct
{
	int			contents;
	int			cluster;
	int			area;
	unsigned int	firstleafbrush;
	unsigned int	numleafbrushes;
} cleaf_t;

typedef struct
{
	int			contents;
	int			numsides;
	int			firstbrushside;
	int			checkcount;		// to avoid repeated testings
} cbrush_t;

typedef struct
{
	int		numareaportals;
	int		firstareaportal;
	int		floodnum;			// if two areas have equal floodnums, they are connected
	int		floodvalid;
} carea_t;

int			checkcount;

char		map_name[MAX_QPATH];

int			numbrushsides;
cbrushside_t *map_brushsides;
static int	cap_brushsides;

int			numtexinfo;
mapsurface_t	*map_surfaces;
static int	cap_surfaces;

int			numplanes;
cplane_t	*map_planes;		// extra +12 for box hull (CM_InitBoxHull needs 12 planes)
static int	cap_planes;

int			numnodes;
cnode_t		*map_nodes;			// extra +12 for box hull
static int	cap_nodes;

int			numleafs = 1;	// allow leaf funcs to be called without a map
cleaf_t		*map_leafs;
static int	cap_leafs;
int			emptyleaf, solidleaf;

int			numleafbrushes;
unsigned int *map_leafbrushes;
static int	cap_leafbrushes;

int			numcmodels;
cmodel_t	*map_cmodels;
static int	cap_cmodels;
static qboolean	cm_sources_changed;	// the files a map is read from changed: the next load reads the file again

int			numbrushes;
cbrush_t	*map_brushes;
static int	cap_brushes;

int			numvisibility;
byte		*map_visibility;
static int	cap_visibility;
dvis_t		*map_vis;

int			numentitychars;
char		*map_entitystring;
static int	cap_entitystring;
static char	cm_empty_entstring[1] = {0};

int			numareas = 1;
carea_t		*map_areas;
static int	cap_areas;

int			numareaportals;
dareaportal_t *map_areaportals;
static int	cap_areaportals;

int			numclusters = 1;

mapsurface_t	nullsurface;

int			floodvalid;

qboolean	*portalopen;
static int	cap_portalopen;

static byte	*pvsrow;
static byte	*phsrow;
static int	visrow_cap;

static qboolean	cmod_is_qbsp;
static int		*cm_node_parents;


cvar_t		*map_noareas;

void	CM_InitBoxHull (void);
void	FloodAreaConnections (void);

// the box hull: CM_InitBoxHull builds it after the planes, nodes and brushes of the map; box_planes is NULL until then
cplane_t	*box_planes;
int			box_headnode;
cbrush_t	*box_brush;
cleaf_t		*box_leaf;

static qboolean CM_ExtEnabled (void)
{
	return kp_extlimits_world && kp_extlimits_world->value != 0;
}

static void *CM_Calloc (int count, size_t elemsize, const char *label)
{
	void	*p;
	size_t	bytes = (size_t)(count > 0 ? count : 1) * elemsize;

	p = calloc (1, bytes);
	if (!p)
		Com_Error (ERR_FATAL, "cmodel: out of memory allocating %s (%u bytes)", label, (unsigned)bytes);
	return p;
}

static void CM_EnsureVisRows (int clusters)
{
	int	need;

	if (clusters < 1)
		clusters = 1;
	need = ((clusters + 31) >> 5) * 4;
	if (need <= visrow_cap && pvsrow && phsrow)
		return;
	free (pvsrow);
	free (phsrow);
	pvsrow = (byte *)CM_Calloc (need, 1, "pvsrow");
	phsrow = (byte *)CM_Calloc (need, 1, "phsrow");
	visrow_cap = need;
}

static unsigned cm_map_generation = 0;

unsigned CM_MapGeneration (void)
{
	return cm_map_generation;
}

static void CM_FreeMapData (void)
{
	cm_map_generation++;
	free (map_brushsides);	map_brushsides = NULL;	cap_brushsides = 0;
	free (map_surfaces);	map_surfaces = NULL;	cap_surfaces = 0;
	free (map_planes);		map_planes = NULL;		cap_planes = 0;
	free (map_nodes);		map_nodes = NULL;		cap_nodes = 0;
	free (map_leafs);		map_leafs = NULL;		cap_leafs = 0;
	free (map_leafbrushes);	map_leafbrushes = NULL;	cap_leafbrushes = 0;
	free (map_cmodels);		map_cmodels = NULL;		cap_cmodels = 0;
	free (map_brushes);		map_brushes = NULL;		cap_brushes = 0;
	free (map_visibility);	map_visibility = NULL;	cap_visibility = 0;
	map_vis = NULL;
	free (map_entitystring); map_entitystring = NULL; cap_entitystring = 0;
	free (map_areas);		map_areas = NULL;		cap_areas = 0;
	free (map_areaportals);	map_areaportals = NULL;	cap_areaportals = 0;
	free (portalopen);		portalopen = NULL;		cap_portalopen = 0;
	free (cm_node_parents);	cm_node_parents = NULL;
}

static void CM_EnsureNullMap (void)
{
	if (!map_cmodels)
	{
		cap_cmodels = 1;
		map_cmodels = (cmodel_t *)CM_Calloc (cap_cmodels, sizeof(*map_cmodels), "map_cmodels");
	}
	if (!map_leafs)
	{
		cap_leafs = 1;
		map_leafs = (cleaf_t *)CM_Calloc (cap_leafs, sizeof(*map_leafs), "map_leafs");
	}
	if (!map_areas)
	{
		cap_areas = 1;
		map_areas = (carea_t *)CM_Calloc (cap_areas, sizeof(*map_areas), "map_areas");
	}
	if (!portalopen)
	{
		cap_portalopen = MAX_MAP_AREAPORTALS;
		portalopen = (qboolean *)CM_Calloc (cap_portalopen, sizeof(*portalopen), "portalopen");
	}
	CM_EnsureVisRows (numclusters);
}


int		c_pointcontents;
int		c_traces, c_brush_traces;


/*
===============================================================================

					MAP LOADING

===============================================================================
*/

byte	*cmod_base;
int		cmod_length;			// the bytes of the map file at cmod_base
static void	*cmod_file;			// the map file, while a load of it has not finished (a refused load does not return)
static void	*cmod_copy;			// the lump being loaded, copied when it does not start on a 4-byte boundary

static void CMod_FreeCopy (void)
{
	if (cmod_copy)
	{
		free (cmod_copy);
		cmod_copy = NULL;
	}
}

/*
=================
CMod_LumpItems

The count items of size bytes in a lump: the lump must be inside the map file and a whole number of items. Records
(items of more than one byte) at an offset that is not a multiple of 4, as some community maps have them, are returned
in a copy, kept until the next call or the end of the load.
=================
*/
static void *CMod_LumpItems (const lump_t *l, int size, int *count)
{
	CMod_FreeCopy ();
	if (l->fileofs < 0 || l->filelen < 0 || l->fileofs > cmod_length - l->filelen || l->filelen % size)
		Com_Error (ERR_DROP, "MOD_LoadBmodel: funny lump size");
	*count = l->filelen / size;
	if (size > 1 && *count && (l->fileofs & 3))
	{
		cmod_copy = malloc (l->filelen);
		if (!cmod_copy)
			Com_Error (ERR_DROP, "MOD_LoadBmodel: out of memory copying unaligned lump");
		memcpy (cmod_copy, cmod_base + l->fileofs, l->filelen);
		return cmod_copy;
	}
	return cmod_base + l->fileofs;
}

/*
=================
CMod_LoadSubmodels
=================
*/
void CMod_LoadSubmodels (lump_t *l)
{
	dmodel_t	*in;
	cmodel_t	*out;
	int			i, j, count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_MODELS;

	in = CMod_LumpItems (l, sizeof(*in), &count);

	if (count < 1)
		Com_Error (ERR_DROP, "Map with no models");
	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many models");

	cap_cmodels = count;
	map_cmodels = (cmodel_t *)CM_Calloc (cap_cmodels, sizeof(*map_cmodels), "map_cmodels");
	numcmodels = count;

	for ( i=0 ; i<count ; i++, in++)
	{
		out = &map_cmodels[i];

		for (j=0 ; j<3 ; j++)
		{	// spread the mins / maxs by a pixel
			out->mins[j] = LittleFloat (in->mins[j]) - 1;
			out->maxs[j] = LittleFloat (in->maxs[j]) + 1;
			out->origin[j] = LittleFloat (in->origin[j]);
		}
		out->headnode = LittleLong (in->headnode);
		if (out->headnode >= numnodes || -1 - out->headnode >= numleafs)
			Com_Error (ERR_DROP, "Map model %i has a bad headnode", i);
	}
}


/*
=================
CMod_LoadSurfaces
=================
*/
void CMod_LoadSurfaces (lump_t *l)
{
	texinfo_t	*in;
	mapsurface_t	*out;
	int			i, count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_TEXINFO;

	in = CMod_LumpItems (l, sizeof(*in), &count);
	if (count < 1)
		Com_Error (ERR_DROP, "Map with no surfaces");
	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many surfaces");

	cap_surfaces = count;
	map_surfaces = (mapsurface_t *)CM_Calloc (cap_surfaces, sizeof(*map_surfaces), "map_surfaces");
	numtexinfo = count;
	out = map_surfaces;

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		strncpy (out->c.name, in->texture, sizeof(out->c.name)-1);
		strncpy (out->rname, in->texture, sizeof(out->rname)-1);
		out->c.flags = LittleLong (in->flags);
		out->c.value = LittleLong (in->value);
	}
}


/*
=================
CMod_CheckNodeTree

The nodes are trees: a node is the child of one node at most, and no node is its own ancestor (the walks of the tree would
not end). The path from a node to the top of its tree is no longer than MAX_NODE_DEPTH nodes.
=================
*/
#define	MAX_NODE_DEPTH	2048

static void CMod_CheckNodeTree (void)
{
	int			*parent;
	int			i, j, up;

	free (cm_node_parents);
	cm_node_parents = (int *)CM_Calloc (numnodes, sizeof(*cm_node_parents), "cm_node_parents");
	parent = cm_node_parents;

	for (i=0 ; i<numnodes ; i++)
		parent[i] = -1;
	for (i=0 ; i<numnodes ; i++)
		for (j=0 ; j<2 ; j++)
		{
			if (map_nodes[i].children[j] < 0)
				continue;
			if (parent[map_nodes[i].children[j]] != -1)
				Com_Error (ERR_DROP, "Map node %i has two parents", map_nodes[i].children[j]);
			parent[map_nodes[i].children[j]] = i;
		}
	for (i=0 ; i<numnodes ; i++)
		for (up = parent[i], j = 0 ; up != -1 ; up = parent[up], j++)
			if (j >= MAX_NODE_DEPTH || up == i)
				Com_Error (ERR_DROP, "Map nodes are not a tree");

	free (cm_node_parents);
	cm_node_parents = NULL;
}

/*
=================
CMod_LoadNodes

=================
*/
void CMod_LoadNodes (lump_t *l)
{
	int			child, pnum;
	cnode_t		*out;
	int			i, j, count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_NODES;

	if (cmod_is_qbsp)
	{
		dnode_q_t	*in = CMod_LumpItems (l, sizeof(*in), &count);

		if (count < 1)
			Com_Error (ERR_DROP, "Map has no nodes");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many nodes");

		cap_nodes = count + 12;
		map_nodes = (cnode_t *)CM_Calloc (cap_nodes, sizeof(*map_nodes), "map_nodes");
		out = map_nodes;
		numnodes = count;

		for (i=0 ; i<count ; i++, out++, in++)
		{
			pnum = LittleLong (in->planenum);
			if (pnum < 0 || pnum >= numplanes)
				Com_Error (ERR_DROP, "Map node %i has a bad plane", i);
			out->plane = map_planes + pnum;
			for (j=0 ; j<2 ; j++)
			{
				child = LittleLong (in->children[j]);
				if (child >= 0 ? child >= count : -1 - child >= numleafs)
					Com_Error (ERR_DROP, "Map node %i has a bad child", i);
				out->children[j] = child;
			}
		}
	}
	else
	{
		dnode_t		*in = CMod_LumpItems (l, sizeof(*in), &count);

		if (count < 1)
			Com_Error (ERR_DROP, "Map has no nodes");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many nodes");

		cap_nodes = count + 12;
		map_nodes = (cnode_t *)CM_Calloc (cap_nodes, sizeof(*map_nodes), "map_nodes");
		out = map_nodes;
		numnodes = count;

		for (i=0 ; i<count ; i++, out++, in++)
		{
			pnum = LittleLong (in->planenum);
			if (pnum < 0 || pnum >= numplanes)
				Com_Error (ERR_DROP, "Map node %i has a bad plane", i);
			out->plane = map_planes + pnum;
			for (j=0 ; j<2 ; j++)
			{
				child = LittleLong (in->children[j]);
				if (child >= 0 ? child >= count : -1 - child >= numleafs)
					Com_Error (ERR_DROP, "Map node %i has a bad child", i);
				out->children[j] = child;
			}
		}
	}

	CMod_CheckNodeTree ();
}

/*
=================
CMod_LoadBrushes

=================
*/
void CMod_LoadBrushes (lump_t *l)
{
	dbrush_t	*in;
	cbrush_t	*out;
	int			i, count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_BRUSHES;

	in = CMod_LumpItems (l, sizeof(*in), &count);

	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many brushes");

	cap_brushes = count + 1;
	map_brushes = (cbrush_t *)CM_Calloc (cap_brushes, sizeof(*map_brushes), "map_brushes");
	out = map_brushes;
	numbrushes = count;

	for (i=0 ; i<count ; i++, out++, in++)
	{
		out->firstbrushside = LittleLong(in->firstside);
		out->numsides = LittleLong(in->numsides);
		out->contents = LittleLong(in->contents);
		if (out->firstbrushside < 0 || out->numsides < 0 || out->firstbrushside > numbrushsides - out->numsides)
			Com_Error (ERR_DROP, "Map brush %i has bad sides", i);
	}
}

/*
=================
CMod_LoadLeafs
=================
*/
void CMod_LoadLeafs (lump_t *l)
{
	int			i;
	cleaf_t		*out;
	int			count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_LEAFS;

	if (cmod_is_qbsp)
	{
		dleaf_q_t	*in = CMod_LumpItems (l, sizeof(*in), &count);

		if (count < 1)
			Com_Error (ERR_DROP, "Map with no leafs");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many leafs");

		cap_leafs = count + 1;
		map_leafs = (cleaf_t *)CM_Calloc (cap_leafs, sizeof(*map_leafs), "map_leafs");
		out = map_leafs;
		numleafs = count;
		numclusters = 0;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			out->contents = LittleLong (in->contents);
			out->cluster = LittleLong (in->cluster);
			out->area = LittleLong (in->area);
			out->firstleafbrush = (unsigned int)LittleLong (in->firstleafbrush);
			out->numleafbrushes = (unsigned int)LittleLong (in->numleafbrushes);
			if (out->cluster < -1 || out->area < 0 || out->area >= numareas
				|| out->firstleafbrush > (unsigned int)numleafbrushes
				|| out->numleafbrushes > (unsigned int)numleafbrushes - out->firstleafbrush)
				Com_Error (ERR_DROP, "Map leaf %i has a bad cluster, area or brushes", i);

			if (out->cluster >= numclusters)
				numclusters = out->cluster + 1;
		}
	}
	else
	{
		dleaf_t		*in = CMod_LumpItems (l, sizeof(*in), &count);

		if (count < 1)
			Com_Error (ERR_DROP, "Map with no leafs");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many leafs");

		cap_leafs = count + 1;
		map_leafs = (cleaf_t *)CM_Calloc (cap_leafs, sizeof(*map_leafs), "map_leafs");
		out = map_leafs;
		numleafs = count;
		numclusters = 0;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			out->contents = LittleLong (in->contents);
			out->cluster = LittleShort (in->cluster);
			out->area = LittleShort (in->area);
			out->firstleafbrush = (unsigned short)LittleShort (in->firstleafbrush);
			out->numleafbrushes = (unsigned short)LittleShort (in->numleafbrushes);
			if (out->cluster < -1 || out->area < 0 || out->area >= numareas
				|| out->firstleafbrush > (unsigned int)numleafbrushes
				|| out->numleafbrushes > (unsigned int)numleafbrushes - out->firstleafbrush)
				Com_Error (ERR_DROP, "Map leaf %i has a bad cluster, area or brushes", i);

			if (out->cluster >= numclusters)
				numclusters = out->cluster + 1;
		}
	}
	if (numvisibility && numclusters > map_vis->numclusters)
		Com_Error (ERR_DROP, "Map leaves use more clusters than its visibility has");

	if (map_leafs[0].contents != CONTENTS_SOLID)
		Com_Error (ERR_DROP, "Map leaf 0 is not CONTENTS_SOLID");
	solidleaf = 0;
	emptyleaf = -1;
	for (i=1 ; i<numleafs ; i++)
	{
		if (!map_leafs[i].contents)
		{
			emptyleaf = i;
			break;
		}
	}
	if (emptyleaf == -1)
		Com_Error (ERR_DROP, "Map does not have an empty leaf");
}

/*
=================
CMod_LoadPlanes
=================
*/
void CMod_LoadPlanes (lump_t *l)
{
	int			i, j;
	cplane_t	*out;
	dplane_t 	*in;
	int			count;
	int			bits;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_PLANES;

	in = CMod_LumpItems (l, sizeof(*in), &count);

	if (count < 1)
		Com_Error (ERR_DROP, "Map with no planes");
	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many planes");

	cap_planes = count + 12;
	map_planes = (cplane_t *)CM_Calloc (cap_planes, sizeof(*map_planes), "map_planes");
	out = map_planes;
	numplanes = count;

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
CMod_LoadLeafBrushes
=================
*/
void CMod_LoadLeafBrushes (lump_t *l)
{
	int			i;
	unsigned int *out;
	int			count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_LEAFBRUSHES;

	if (cmod_is_qbsp)
	{
		unsigned int *in = CMod_LumpItems (l, sizeof(*in), &count);

		if (count < 1)
			Com_Error (ERR_DROP, "Map with no leafbrushes");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many leafbrushes");

		cap_leafbrushes = count + 1;
		map_leafbrushes = (unsigned int *)CM_Calloc (cap_leafbrushes, sizeof(*map_leafbrushes), "map_leafbrushes");
		out = map_leafbrushes;
		numleafbrushes = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			*out = (unsigned int)LittleLong (*in);
			if (*out >= (unsigned int)numbrushes)
				Com_Error (ERR_DROP, "Map leaf brush %i is not a brush", i);
		}
	}
	else
	{
		unsigned short *in = CMod_LumpItems (l, sizeof(*in), &count);

		if (count < 1)
			Com_Error (ERR_DROP, "Map with no planes");
		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many leafbrushes");

		cap_leafbrushes = count + 1;
		map_leafbrushes = (unsigned int *)CM_Calloc (cap_leafbrushes, sizeof(*map_leafbrushes), "map_leafbrushes");
		out = map_leafbrushes;
		numleafbrushes = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			*out = (unsigned short)LittleShort (*in);
			if (*out >= (unsigned int)numbrushes)
				Com_Error (ERR_DROP, "Map leaf brush %i is not a brush", i);
		}
	}
}

/*
=================
CMod_LoadBrushSides
=================
*/
void CMod_LoadBrushSides (lump_t *l)
{
	int			i, j;
	cbrushside_t *out;
	int			count;
	int			num;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_BRUSHSIDES;

	if (cmod_is_qbsp)
	{
		dbrushside_q_t *in = CMod_LumpItems (l, sizeof(*in), &count);

		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many brushsides");

		cap_brushsides = count + 6;
		map_brushsides = (cbrushside_t *)CM_Calloc (cap_brushsides, sizeof(*map_brushsides), "map_brushsides");
		out = map_brushsides;
		numbrushsides = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			num = LittleLong (in->planenum);
			if (num < 0 || num >= numplanes)
				Com_Error (ERR_DROP, "Map brush side %i has a bad plane", i);
			out->plane = &map_planes[num];
			j = LittleLong (in->texinfo);
			if (j >= numtexinfo)
				Com_Error (ERR_DROP, "Bad brushside texinfo");
			out->surface = j < 0 ? &nullsurface : &map_surfaces[j];
		}
	}
	else
	{
		dbrushside_t *in = CMod_LumpItems (l, sizeof(*in), &count);

		if (count > limit)
			Com_Error (ERR_DROP, "Map has too many planes");

		cap_brushsides = count + 6;
		map_brushsides = (cbrushside_t *)CM_Calloc (cap_brushsides, sizeof(*map_brushsides), "map_brushsides");
		out = map_brushsides;
		numbrushsides = count;

		for ( i=0 ; i<count ; i++, in++, out++)
		{
			num = (unsigned short)LittleShort (in->planenum);
			if (num < 0 || num >= numplanes)
				Com_Error (ERR_DROP, "Map brush side %i has a bad plane", i);
			out->plane = &map_planes[num];
			j = LittleShort (in->texinfo);
			if (j >= numtexinfo)
				Com_Error (ERR_DROP, "Bad brushside texinfo");
			out->surface = j < 0 ? &nullsurface : &map_surfaces[j];
		}
	}
}

/*
=================
CMod_LoadAreas
=================
*/
#define KPX_MAX_AREABITS	64						/* up to 512 areas in Protocol 33; Protocol 32 clamps to 32 bytes */
#define KPX_MAX_AREAS		(KPX_MAX_AREABITS * 8)

void CMod_LoadAreas (lump_t *l)
{
	int			i;
	carea_t		*out;
	darea_t 	*in;
	int			count;
	int			limit = (CM_ExtEnabled () && kp_extlimits_game && kp_extlimits_game->value != 0) ? KPX_MAX_AREAS : MAX_MAP_AREAS;

	in = CMod_LumpItems (l, sizeof(*in), &count);

	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many areas");

	cap_areas = count > 0 ? count : 1;
	map_areas = (carea_t *)CM_Calloc (cap_areas, sizeof(*map_areas), "map_areas");
	out = map_areas;
	numareas = count > 0 ? count : 1;

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		out->numareaportals = LittleLong (in->numareaportals);
		out->firstareaportal = LittleLong (in->firstareaportal);
		if (out->numareaportals < 0 || out->firstareaportal < 0 || out->firstareaportal > numareaportals - out->numareaportals)
			Com_Error (ERR_DROP, "Map area %i has bad area portals", i);
		out->floodvalid = 0;
		out->floodnum = 0;
	}
	for (i=0 ; i<numareaportals ; i++)
		if (map_areaportals[i].otherarea < 0 || map_areaportals[i].otherarea >= count)
			Com_Error (ERR_DROP, "Map area portal %i has a bad area", i);
}

/*
=================
CMod_LoadAreaPortals
=================
*/
void CMod_LoadAreaPortals (lump_t *l)
{
	int			i;
	dareaportal_t		*out;
	dareaportal_t 	*in;
	int			count;
	int			limit = CM_ExtEnabled () ? KPX_MAX_MAP_LUMP_ELEMS : MAX_MAP_AREAPORTALS;

	in = CMod_LumpItems (l, sizeof(*in), &count);

	if (count > limit)
		Com_Error (ERR_DROP, "Map has too many area portals");

	cap_areaportals = count > 0 ? count : 1;
	map_areaportals = (dareaportal_t *)CM_Calloc (cap_areaportals, sizeof(*map_areaportals), "map_areaportals");
	out = map_areaportals;
	numareaportals = count;

	cap_portalopen = (count + 1 > MAX_MAP_AREAPORTALS) ? (count + 1) : MAX_MAP_AREAPORTALS;
	portalopen = (qboolean *)CM_Calloc (cap_portalopen, sizeof(*portalopen), "portalopen");

	for ( i=0 ; i<count ; i++, in++, out++)
	{
		out->portalnum = LittleLong (in->portalnum);
		out->otherarea = LittleLong (in->otherarea);
		if (out->portalnum < 0 || out->portalnum >= cap_portalopen)
			Com_Error (ERR_DROP, "Map area portal %i has a bad number", i);
	}
}

/*
=================
CMod_LoadVisibility
=================
*/
void CMod_LoadVisibility (lump_t *l)
{
	int		i, j, size;
	int		limit = CM_ExtEnabled () ? KPX_MAX_MAP_VISIBILITY : MAX_MAP_VISIBILITY;

	CMod_LumpItems (l, 1, &size);
	numvisibility = size;
	if (size > limit)
		Com_Error (ERR_DROP, "Map has too large visibility lump");

	cap_visibility = size > (int)sizeof(dvis_t) ? size : (int)sizeof(dvis_t);
	map_visibility = (byte *)CM_Calloc (cap_visibility, 1, "map_visibility");
	map_vis = (dvis_t *)map_visibility;

	if (!size)
	{
		map_vis->numclusters = 0;
		return;
	}
	if (size < (int)sizeof(int))
		Com_Error (ERR_DROP, "Map has a funny visibility lump");

	memcpy (map_visibility, cmod_base + l->fileofs, size);

	// the table of offsets (one pair per cluster) and the rows it points to are inside the lump
	map_vis->numclusters = LittleLong (map_vis->numclusters);
	if (map_vis->numclusters < 0 || map_vis->numclusters > (size - (int)sizeof(int)) / (int)sizeof(map_vis->bitofs[0]))
		Com_Error (ERR_DROP, "Map has a bad cluster count in its visibility lump");
	for (i=0 ; i<map_vis->numclusters ; i++)
		for (j=0 ; j<2 ; j++)
		{
			map_vis->bitofs[i][j] = LittleLong (map_vis->bitofs[i][j]);
			if (map_vis->bitofs[i][j] < 0 || map_vis->bitofs[i][j] >= size)
				Com_Error (ERR_DROP, "Map has a bad offset in its visibility lump");
		}
}


/*
=================
CMod_LoadEntityString
=================
*/
void CMod_LoadEntityString (lump_t *l)
{
	int		size;
	int		limit = CM_ExtEnabled () ? KPX_MAX_MAP_ENTSTRING : MAX_MAP_ENTSTRING;

	CMod_LumpItems (l, 1, &size);
	numentitychars = size;
	if (size > limit)
		Com_Error (ERR_DROP, "Map has too large entity lump");

	cap_entitystring = size + 1;
	map_entitystring = (char *)CM_Calloc (cap_entitystring, 1, "map_entitystring");
	if (size > 0)
		memcpy (map_entitystring, cmod_base + l->fileofs, size);
	map_entitystring[size] = 0;
}



/*
==================
CM_SourcesChanged

The files maps are read from have changed (the game folder, a link): a map of the same name that is loaded is not the file
the next load would read, so the next CM_LoadMap reads it again (a client load while the local server runs does not: it
keeps the server's map).
==================
*/
void CM_SourcesChanged (void)
{
	cm_sources_changed = true;
}

/*
==================
CM_KeepLoaded

Whether the loaded map still answers for this load. A client load keeps the map of the server that runs in this process
(reading the file again would close the server's open area portals, and the server decides which file its map is), and
the change stays marked for the server's next load of the name; otherwise a change of the files the map is read from
makes the load read it again.
==================
*/
static qboolean CM_KeepLoaded (const char *name, qboolean clientload)
{
	if (!name || strcmp (map_name, name))
		return false;
	if (!clientload && Cvar_VariableValue ("flushmap"))
		return false;
	return !cm_sources_changed || (clientload && Com_ServerState ());
}

/*
==================
CM_LoadMap

Loads in the map and all submodels
==================
*/
cmodel_t *CM_LoadMap (char *name, qboolean clientload, unsigned *checksum)
{
	unsigned		*buf;
	int				i;
	dheader_t		header;
	int				length;
	static unsigned	last_checksum;

	map_noareas = Cvar_Get ("map_noareas", "0", 0);

	if (CM_KeepLoaded (name, clientload))
	{
		CM_EnsureNullMap ();
		*checksum = last_checksum;
		if (!clientload)
		{
			memset (portalopen, 0, cap_portalopen * sizeof(*portalopen));
			FloodAreaConnections ();
		}
		return &map_cmodels[0];		// still have the right version
	}

	cm_sources_changed = false;

	// the file of a load that was refused
	CMod_FreeCopy ();
	if (cmod_file)
	{
		FS_FreeFile (cmod_file);
		cmod_file = NULL;
	}

	// free old stuff
	CM_FreeMapData ();
	// the box hull lived in the arrays of the old map: CM_HeadnodeForBox builds it again where the next map ends
	box_planes = NULL;
	numbrushsides = 0;
	numtexinfo = 0;
	numplanes = 0;
	numnodes = 0;
	numleafs = 0;
	numleafbrushes = 0;
	numcmodels = 0;
	numbrushes = 0;
	numvisibility = 0;
	numentitychars = 0;
	numareas = 0;
	numareaportals = 0;
	map_name[0] = 0;

	if (!name || !name[0])
	{
		numleafs = 1;
		numclusters = 1;
		numareas = 1;
		CM_EnsureNullMap ();
		*checksum = 0;
		return &map_cmodels[0];			// cinematic servers won't have anything at all
	}

	//
	// load the file
	//
	length = FS_LoadFile (name, (void **)&buf);
	if (!buf)
		Com_Error (ERR_DROP, "Couldn't load %s", name);

	cmod_file = buf;
	if (length < (int)sizeof(header))
		Com_Error (ERR_DROP, "CMod_LoadBrushModel: %s is shorter than a map's header", name);

	last_checksum = LittleLong (Com_BlockChecksum (buf, length));
	*checksum = last_checksum;

	header = *(dheader_t *)buf;
	for (i=0 ; i<sizeof(dheader_t)/4 ; i++)
		((int *)&header)[i] = LittleLong ( ((int *)&header)[i]);

	if (header.ident == IDQBSPHEADER)
	{
		if (!CM_ExtEnabled ())
			Com_Error (ERR_DROP, "CMod_LoadBrushModel: %s uses QBSP extended format (enable kp_extlimits_world 1)", name);
		cmod_is_qbsp = true;
	}
	else if (header.ident == IDBSPHEADER)
	{
		cmod_is_qbsp = false;
	}
	else
	{
		Com_Error (ERR_DROP, "CMod_LoadBrushModel: %s has unknown ident %i", name, header.ident);
	}

	if (header.version != BSPVERSION)
	{
		Com_Error (ERR_DROP, "CMod_LoadBrushModel: %s has wrong version number (%i should be %i)"
		, name, header.version, BSPVERSION);
	}

	for (i=0 ; i<HEADER_LUMPS ; i++)
	{
		if (i == LUMP_POP)
			continue;
		if (header.lumps[i].fileofs < 0 || header.lumps[i].filelen < 0 ||
			header.lumps[i].fileofs > length - header.lumps[i].filelen)
		{
			Com_Error (ERR_DROP, "CMod_LoadBrushModel: %s lump %d is out of bounds", name, i);
		}
	}

	cmod_base = (byte *)buf;
	cmod_length = length;

	// load into heap, each lump after the ones its indices refer to
	CMod_LoadSurfaces (&header.lumps[LUMP_TEXINFO]);
	CMod_LoadPlanes (&header.lumps[LUMP_PLANES]);
	CMod_LoadBrushSides (&header.lumps[LUMP_BRUSHSIDES]);
	CMod_LoadBrushes (&header.lumps[LUMP_BRUSHES]);
	CMod_LoadLeafBrushes (&header.lumps[LUMP_LEAFBRUSHES]);
	CMod_LoadAreaPortals (&header.lumps[LUMP_AREAPORTALS]);
	CMod_LoadAreas (&header.lumps[LUMP_AREAS]);
	CMod_LoadVisibility (&header.lumps[LUMP_VISIBILITY]);
	CMod_LoadLeafs (&header.lumps[LUMP_LEAFS]);
	CMod_LoadNodes (&header.lumps[LUMP_NODES]);
	CMod_LoadSubmodels (&header.lumps[LUMP_MODELS]);
	CMod_LoadEntityString (&header.lumps[LUMP_ENTITIES]);

	CMod_FreeCopy ();
	FS_FreeFile (buf);
	cmod_file = NULL;

	CM_EnsureNullMap ();
	CM_InitBoxHull ();

	memset (portalopen, 0, cap_portalopen * sizeof(*portalopen));
	FloodAreaConnections ();

	strcpy (map_name, name);

	return &map_cmodels[0];
}

/*
==================
CM_InlineModel
==================
*/
cmodel_t	*CM_InlineModel (char *name)
{
	int		num;

	if (!name || name[0] != '*')
		Com_Error (ERR_DROP, "CM_InlineModel: bad name");
	num = atoi (name+1);
	if (num < 1 || num >= numcmodels)		// the message says which and what the loaded map has
		Com_Error (ERR_DROP, "CM_InlineModel: bad number: %s, map \"%s\" has %d brush models", name, map_name, numcmodels);

	return &map_cmodels[num];
}

int		CM_NumClusters (void)
{
	return numclusters;
}

int		CM_NumInlineModels (void)
{
	return numcmodels;
}

qboolean	CM_IsQBSP (void)
{
	return cmod_is_qbsp;
}

int		CM_NumAreas (void)
{
	return numareas;
}

void	CM_WorldBounds (vec3_t mins, vec3_t maxs)
{
	if (numcmodels > 0 && map_cmodels)
	{
		VectorCopy (map_cmodels[0].mins, mins);
		VectorCopy (map_cmodels[0].maxs, maxs);
	}
	else
	{
		VectorClear (mins);
		VectorClear (maxs);
	}
}

char	*CM_EntityString (void)
{
	return map_entitystring ? map_entitystring : cm_empty_entstring;
}

int		CM_LeafCluster (int leafnum)
{
	if (leafnum < 0 || leafnum >= numleafs)
		Com_Error (ERR_DROP, "CM_LeafCluster: bad number");
	return map_leafs[leafnum].cluster;
}

int		CM_LeafArea (int leafnum)
{
	if (leafnum < 0 || leafnum >= numleafs)
		Com_Error (ERR_DROP, "CM_LeafArea: bad number");
	return map_leafs[leafnum].area;
}

//=======================================================================


/*
===================
CM_InitBoxHull

Set up the planes and nodes so that the six floats of a bounding box
can just be stored out and get a proper clipping hull structure.
===================
*/
void CM_InitBoxHull (void)
{
	int			i;
	int			side;
	cnode_t		*c;
	cplane_t	*p;
	cbrushside_t	*s;

	// before any map has loaded (or after an empty cinematic map), allocate empty-map room for the box hull
	if (!map_nodes && numnodes == 0)
	{
		cap_nodes = 6;
		map_nodes = (cnode_t *)CM_Calloc (cap_nodes, sizeof(*map_nodes), "map_nodes");
	}
	if (!map_planes && numplanes == 0)
	{
		cap_planes = 12;
		map_planes = (cplane_t *)CM_Calloc (cap_planes, sizeof(*map_planes), "map_planes");
	}
	if (!map_brushes && numbrushes == 0)
	{
		cap_brushes = 1;
		map_brushes = (cbrush_t *)CM_Calloc (cap_brushes, sizeof(*map_brushes), "map_brushes");
	}
	if (!map_leafbrushes && numleafbrushes == 0)
	{
		cap_leafbrushes = 1;
		map_leafbrushes = (unsigned int *)CM_Calloc (cap_leafbrushes, sizeof(*map_leafbrushes), "map_leafbrushes");
	}
	if (!map_brushsides && numbrushsides == 0)
	{
		cap_brushsides = 6;
		map_brushsides = (cbrushside_t *)CM_Calloc (cap_brushsides, sizeof(*map_brushsides), "map_brushsides");
	}
	if (numleafs + 1 > cap_leafs && numnodes == 0 && numplanes == 0)
	{
		cleaf_t *grown = (cleaf_t *)realloc (map_leafs, (size_t)(numleafs + 1) * sizeof(*map_leafs));
		if (!grown)
			Com_Error (ERR_FATAL, "cmodel: out of memory allocating box leaf");
		memset (grown + cap_leafs, 0, (size_t)(numleafs + 1 - cap_leafs) * sizeof(*map_leafs));
		map_leafs = grown;
		cap_leafs = numleafs + 1;
		if (emptyleaf >= cap_leafs)
			emptyleaf = 0;
	}

	box_headnode = numnodes;
	box_planes = &map_planes[numplanes];
	if (numnodes+6 > cap_nodes
		|| numbrushes+1 > cap_brushes
		|| numleafbrushes+1 > cap_leafbrushes
		|| numbrushsides+6 > cap_brushsides
		|| numplanes+12 > cap_planes
		|| numleafs+1 > cap_leafs)
		Com_Error (ERR_DROP, "Not enough room for box tree");

	box_brush = &map_brushes[numbrushes];
	box_brush->numsides = 6;
	box_brush->firstbrushside = numbrushsides;
	box_brush->contents = CONTENTS_MONSTER;

	box_leaf = &map_leafs[numleafs];
	box_leaf->contents = CONTENTS_MONSTER;
	box_leaf->firstleafbrush = numleafbrushes;
	box_leaf->numleafbrushes = 1;

	map_leafbrushes[numleafbrushes] = numbrushes;

	for (i=0 ; i<6 ; i++)
	{
		side = i&1;

		// brush sides
		s = &map_brushsides[numbrushsides+i];
		s->plane = 	map_planes + (numplanes+i*2+side);
		s->surface = &nullsurface;

		// nodes
		c = &map_nodes[box_headnode+i];
		c->plane = map_planes + (numplanes+i*2);
		c->children[side] = -1 - emptyleaf;
		if (i != 5)
			c->children[side^1] = box_headnode+i + 1;
		else
			c->children[side^1] = -1 - numleafs;

		// planes
		p = &box_planes[i*2];
		p->type = i>>1;
		p->signbits = 0;
		VectorClear (p->normal);
		p->normal[i>>1] = 1;

		p = &box_planes[i*2+1];
		p->type = 3 + (i>>1);
		p->signbits = 0;
		VectorClear (p->normal);
		p->normal[i>>1] = -1;
	}	
}


/*
===================
CM_HeadnodeForBox

To keep everything totally uniform, bounding boxes are turned into small
BSP trees instead of being compared directly.
Before any map has loaded, the hull is built in the empty arrays.
===================
*/
int	CM_HeadnodeForBox (vec3_t mins, vec3_t maxs)
{
	if (!box_planes)
		CM_InitBoxHull ();

	box_planes[0].dist = maxs[0];
	box_planes[1].dist = -maxs[0];
	box_planes[2].dist = mins[0];
	box_planes[3].dist = -mins[0];
	box_planes[4].dist = maxs[1];
	box_planes[5].dist = -maxs[1];
	box_planes[6].dist = mins[1];
	box_planes[7].dist = -mins[1];
	box_planes[8].dist = maxs[2];
	box_planes[9].dist = -maxs[2];
	box_planes[10].dist = mins[2];
	box_planes[11].dist = -mins[2];

	return box_headnode;
}


/*
==================
CM_PointLeafnum_r

==================
*/
int CM_PointLeafnum_r (vec3_t p, int num)
{
	float		d;
	cnode_t		*node;
	cplane_t	*plane;

	while (num >= 0)
	{
		if (!map_nodes || num >= numnodes + 6)
			return 0;
		node = map_nodes + num;
		plane = node->plane;
		
		if (plane->type < 3)
			d = p[plane->type] - plane->dist;
		else
			d = DotProduct (plane->normal, p) - plane->dist;
		if (d < 0)
			num = node->children[1];
		else
			num = node->children[0];
	}

	c_pointcontents++;		// optimize counter

	return -1 - num;
}

int CM_PointLeafnum (vec3_t p)
{
	if (!numplanes)
		return 0;		// sound may call this without map loaded
	return CM_PointLeafnum_r (p, 0);
}



/*
=============
CM_BoxLeafnums

Fills in a list of all the leafs touched
=============
*/
int		leaf_count, leaf_maxcount;
int		*leaf_list;
float	*leaf_mins, *leaf_maxs;
int		leaf_topnode;

void CM_BoxLeafnums_r (int nodenum)
{
	cplane_t	*plane;
	cnode_t		*node;
	int		s;

	while (1)
	{
		if (nodenum < 0)
		{
			if (leaf_count >= leaf_maxcount)
			{
//				Com_Printf ("CM_BoxLeafnums_r: overflow\n");
				return;
			}
			leaf_list[leaf_count++] = -1 - nodenum;
			return;
		}
	
		node = &map_nodes[nodenum];
		plane = node->plane;
//		s = BoxOnPlaneSide (leaf_mins, leaf_maxs, plane);
		s = BOX_ON_PLANE_SIDE(leaf_mins, leaf_maxs, plane);
		if (s == 1)
			nodenum = node->children[0];
		else if (s == 2)
			nodenum = node->children[1];
		else
		{	// go down both
			if (leaf_topnode == -1)
				leaf_topnode = nodenum;
			CM_BoxLeafnums_r (node->children[0]);
			nodenum = node->children[1];
		}

	}
}

int	CM_BoxLeafnums_headnode (vec3_t mins, vec3_t maxs, int *list, int listsize, int headnode, int *topnode)
{
	leaf_list = list;
	leaf_count = 0;
	leaf_maxcount = listsize;
	leaf_mins = mins;
	leaf_maxs = maxs;

	leaf_topnode = -1;

	CM_BoxLeafnums_r (headnode);

	if (topnode)
		*topnode = leaf_topnode;

	return leaf_count;
}

int	CM_BoxLeafnums (vec3_t mins, vec3_t maxs, int *list, int listsize, int *topnode)
{
	CM_EnsureNullMap ();
	return CM_BoxLeafnums_headnode (mins, maxs, list,
		listsize, map_cmodels[0].headnode, topnode);
}



/*
==================
CM_PointContents

==================
*/
int CM_PointContents (vec3_t p, int headnode)
{
	int		l;

	if (!numnodes)	// map not loaded
		return 0;

	l = CM_PointLeafnum_r (p, headnode);

	return map_leafs[l].contents;
}

/*
==================
CM_TransformedPointContents

Handles offseting and rotation of the end points for moving and
rotating entities
==================
*/
int	CM_TransformedPointContents (vec3_t p, int headnode, vec3_t origin, vec3_t angles)
{
	vec3_t		p_l;
	vec3_t		temp;
	vec3_t		forward, right, up;
	int			l;

	// subtract origin offset
	VectorSubtract (p, origin, p_l);

	// rotate start and end into the models frame of reference
	if (headnode != box_headnode && 
	(angles[0] || angles[1] || angles[2]) )
	{
		AngleVectors (angles, forward, right, up);

		VectorCopy (p_l, temp);
		p_l[0] = DotProduct (temp, forward);
		p_l[1] = -DotProduct (temp, right);
		p_l[2] = DotProduct (temp, up);
	}

	l = CM_PointLeafnum_r (p_l, headnode);

	return map_leafs[l].contents;
}


/*
===============================================================================

BOX TRACING

===============================================================================
*/

// 1/32 epsilon to keep floating point happy
#define	DIST_EPSILON	(0.03125)

vec3_t	trace_start, trace_end;
vec3_t	trace_mins, trace_maxs;
vec3_t	trace_extents;

trace_t	trace_trace;
int		trace_contents;
int		trace_reject_contents;
qboolean	trace_ispoint;		// optimized case

/*
================
CM_ClipBoxToBrush
================
*/
void CM_ClipBoxToBrush (vec3_t mins, vec3_t maxs, vec3_t p1, vec3_t p2,
					  trace_t *trace, cbrush_t *brush)
{
	int			i, j;
	cplane_t	*plane, *clipplane;
	float		dist;
	float		enterfrac, leavefrac;
	vec3_t		ofs;
	float		d1, d2;
	qboolean	getout, startout;
	float		f;
	cbrushside_t	*side, *leadside;

	enterfrac = -1;
	leavefrac = 1;
	clipplane = NULL;

	if (!brush->numsides)
		return;

	c_brush_traces++;

	getout = false;
	startout = false;
	leadside = NULL;

	for (i=0 ; i<brush->numsides ; i++)
	{
		side = &map_brushsides[brush->firstbrushside+i];
		plane = side->plane;

		// FIXME: special case for axial

		if (!trace_ispoint)
		{	// general box case

			// push the plane out apropriately for mins/maxs

			// FIXME: use signbits into 8 way lookup for each mins/maxs
			for (j=0 ; j<3 ; j++)
			{
				if (plane->normal[j] < 0)
					ofs[j] = maxs[j];
				else
					ofs[j] = mins[j];
			}
			dist = DotProduct (ofs, plane->normal);
			dist = plane->dist - dist;
		}
		else
		{	// special point case
			dist = plane->dist;
		}

		d1 = DotProduct (p1, plane->normal) - dist;
		d2 = DotProduct (p2, plane->normal) - dist;

		if (d2 > 0)
			getout = true;	// endpoint is not in solid
		if (d1 > 0)
			startout = true;

		// if completely in front of face, no intersection
		if (d1 > 0 && d2 >= d1)
			return;

		if (d1 <= 0 && d2 <= 0)
			continue;

		// crosses face
		if (d1 > d2)
		{	// enter
			f = (d1-DIST_EPSILON) / (d1-d2);
			if (f > enterfrac)
			{
				enterfrac = f;
				clipplane = plane;
				leadside = side;
			}
		}
		else
		{	// leave
			f = (d1+DIST_EPSILON) / (d1-d2);
			if (f < leavefrac)
				leavefrac = f;
		}
	}

	if (!startout)
	{	// original point was inside brush
		trace->startsolid = true;
		if (!getout)
			trace->allsolid = true;
		return;
	}
	if (enterfrac < leavefrac)
	{
		if (enterfrac > -1 && enterfrac < trace->fraction)
		{
			if (enterfrac < 0)
				enterfrac = 0;
			trace->fraction = enterfrac;
			trace->plane = *clipplane;
			trace->surface = &(leadside->surface->c);
			trace->contents = brush->contents;
		}
	}
}

/*
================
CM_TestBoxInBrush
================
*/
void CM_TestBoxInBrush (vec3_t mins, vec3_t maxs, vec3_t p1,
					  trace_t *trace, cbrush_t *brush)
{
	int			i, j;
	cplane_t	*plane;
	float		dist;
	vec3_t		ofs;
	float		d1;
	cbrushside_t	*side;

	if (!brush->numsides)
		return;

	for (i=0 ; i<brush->numsides ; i++)
	{
		side = &map_brushsides[brush->firstbrushside+i];
		plane = side->plane;

		// FIXME: special case for axial

		// general box case

		// push the plane out apropriately for mins/maxs

		// FIXME: use signbits into 8 way lookup for each mins/maxs
		for (j=0 ; j<3 ; j++)
		{
			if (plane->normal[j] < 0)
				ofs[j] = maxs[j];
			else
				ofs[j] = mins[j];
		}
		dist = DotProduct (ofs, plane->normal);
		dist = plane->dist - dist;

		d1 = DotProduct (p1, plane->normal) - dist;

		// if completely in front of face, no intersection
		if (d1 > 0)
			return;

	}

	// inside this brush
	trace->startsolid = trace->allsolid = true;
	trace->fraction = 0;
	trace->contents = brush->contents;
}


/*
================
CM_TraceToLeaf
================
*/
void CM_TraceToLeaf (int leafnum)
{
	int			k;
	int			brushnum;
	cleaf_t		*leaf;
	cbrush_t	*b;

	leaf = &map_leafs[leafnum];
	if ( !(leaf->contents & trace_contents))
		return;
	// trace line against all brushes in the leaf
	for (k=0 ; k<leaf->numleafbrushes ; k++)
	{
		brushnum = map_leafbrushes[leaf->firstleafbrush+k];
		b = &map_brushes[brushnum];
		if (b->checkcount == checkcount)
			continue;	// already checked this brush in another leaf
		b->checkcount = checkcount;

		if ( !(b->contents & trace_contents) || (b->contents & trace_reject_contents))
			continue;
		CM_ClipBoxToBrush (trace_mins, trace_maxs, trace_start, trace_end, &trace_trace, b);
		if (!trace_trace.fraction)
			return;
	}

}


/*
================
CM_TestInLeaf
================
*/
void CM_TestInLeaf (int leafnum)
{
	int			k;
	int			brushnum;
	cleaf_t		*leaf;
	cbrush_t	*b;

	leaf = &map_leafs[leafnum];
	if ( !(leaf->contents & trace_contents))
		return;
	// trace line against all brushes in the leaf
	for (k=0 ; k<leaf->numleafbrushes ; k++)
	{
		brushnum = map_leafbrushes[leaf->firstleafbrush+k];
		b = &map_brushes[brushnum];
		if (b->checkcount == checkcount)
			continue;	// already checked this brush in another leaf
		b->checkcount = checkcount;

		if ( !(b->contents & trace_contents) || (b->contents & trace_reject_contents))
			continue;
		CM_TestBoxInBrush (trace_mins, trace_maxs, trace_start, &trace_trace, b);
		if (!trace_trace.fraction)
			return;
	}

}


/*
==================
CM_RecursiveHullCheck

==================
*/
void CM_RecursiveHullCheck (int num, float p1f, float p2f, vec3_t p1, vec3_t p2)
{
	cnode_t		*node;
	cplane_t	*plane;
	float		t1, t2, offset;
	float		frac, frac2;
	float		idist;
	int			i;
	vec3_t		mid;
	int			side;
	float		midf;

	if (trace_trace.fraction <= p1f)
		return;		// already hit something nearer

	// if < 0, we are in a leaf node
	if (num < 0)
	{
		CM_TraceToLeaf (-1-num);
		return;
	}
	if (!map_nodes || num >= numnodes + 6)
		return;

	//
	// find the point distances to the seperating plane
	// and the offset for the size of the box
	//
	node = map_nodes + num;
	plane = node->plane;

	if (plane->type < 3)
	{
		t1 = p1[plane->type] - plane->dist;
		t2 = p2[plane->type] - plane->dist;
		offset = trace_extents[plane->type];
	}
	else
	{
		t1 = DotProduct (plane->normal, p1) - plane->dist;
		t2 = DotProduct (plane->normal, p2) - plane->dist;
		if (trace_ispoint)
			offset = 0;
		else
			offset = fabs(trace_extents[0]*plane->normal[0]) +
				fabs(trace_extents[1]*plane->normal[1]) +
				fabs(trace_extents[2]*plane->normal[2]);
	}


#if 0
CM_RecursiveHullCheck (node->children[0], p1f, p2f, p1, p2);
CM_RecursiveHullCheck (node->children[1], p1f, p2f, p1, p2);
return;
#endif

	// see which sides we need to consider
	if (t1 >= offset && t2 >= offset)
	{
		CM_RecursiveHullCheck (node->children[0], p1f, p2f, p1, p2);
		return;
	}
	if (t1 < -offset && t2 < -offset)
	{
		CM_RecursiveHullCheck (node->children[1], p1f, p2f, p1, p2);
		return;
	}

	// put the crosspoint DIST_EPSILON pixels on the near side
	if (t1 < t2)
	{
		idist = 1.0/(t1-t2);
		side = 1;
		frac2 = (t1 + offset + DIST_EPSILON)*idist;
		frac = (t1 - offset + DIST_EPSILON)*idist;
	}
	else if (t1 > t2)
	{
		idist = 1.0/(t1-t2);
		side = 0;
		frac2 = (t1 - offset - DIST_EPSILON)*idist;
		frac = (t1 + offset + DIST_EPSILON)*idist;
	}
	else
	{
		side = 0;
		frac = 1;
		frac2 = 0;
	}

	// move up to the node
	if (frac < 0)
		frac = 0;
	if (frac > 1)
		frac = 1;
		
	midf = p1f + (p2f - p1f)*frac;
	for (i=0 ; i<3 ; i++)
		mid[i] = p1[i] + frac*(p2[i] - p1[i]);

	CM_RecursiveHullCheck (node->children[side], p1f, midf, p1, mid);


	// go past the node
	if (frac2 < 0)
		frac2 = 0;
	if (frac2 > 1)
		frac2 = 1;
		
	midf = p1f + (p2f - p1f)*frac2;
	for (i=0 ; i<3 ; i++)
		mid[i] = p1[i] + frac2*(p2[i] - p1[i]);

	CM_RecursiveHullCheck (node->children[side^1], midf, p2f, mid, p2);
}



//======================================================================

/*
==================
CM_BoxTraceEx

Same as CM_BoxTrace, but skips any brush whose contents intersect rejectmask
(e.g. CONTENTS_ALPHA | CONTENTS_LADDER | CONTENTS_PLAYERCLIP for visual LOS).
==================
*/
trace_t		CM_BoxTraceEx (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask, int rejectmask)
{
	int		i;

	checkcount++;		// for multi-check avoidance

	c_traces++;			// for statistics, may be zeroed

	// fill in a default trace
	memset (&trace_trace, 0, sizeof(trace_trace));
	trace_trace.fraction = 1;
	trace_trace.surface = &(nullsurface.c);

	if (!numnodes)	// map not loaded
		return trace_trace;

	trace_contents = brushmask;
	trace_reject_contents = rejectmask;
	VectorCopy (start, trace_start);
	VectorCopy (end, trace_end);
	VectorCopy (mins, trace_mins);
	VectorCopy (maxs, trace_maxs);

	//
	// check for position test special case
	//
	if (start[0] == end[0] && start[1] == end[1] && start[2] == end[2])
	{
		int		leafs[2048];
		int		i, numleafs;
		vec3_t	c1, c2;
		int		topnode;

		VectorAdd (start, mins, c1);
		VectorAdd (start, maxs, c2);
		for (i=0 ; i<3 ; i++)
		{
			c1[i] -= 1;
			c2[i] += 1;
		}

		numleafs = CM_BoxLeafnums_headnode (c1, c2, leafs, 2048, headnode, &topnode);
		for (i=0 ; i<numleafs ; i++)
		{
			CM_TestInLeaf (leafs[i]);
			if (trace_trace.allsolid)
				break;
		}
		VectorCopy (start, trace_trace.endpos);
		return trace_trace;
	}

	//
	// check for point special case
	//
	if (mins[0] == 0 && mins[1] == 0 && mins[2] == 0
		&& maxs[0] == 0 && maxs[1] == 0 && maxs[2] == 0)
	{
		trace_ispoint = true;
		VectorClear (trace_extents);
	}
	else
	{
		trace_ispoint = false;
		trace_extents[0] = -mins[0] > maxs[0] ? -mins[0] : maxs[0];
		trace_extents[1] = -mins[1] > maxs[1] ? -mins[1] : maxs[1];
		trace_extents[2] = -mins[2] > maxs[2] ? -mins[2] : maxs[2];
	}

	//
	// general sweeping through world
	//
	CM_RecursiveHullCheck (headnode, 0, 1, start, end);

	if (trace_trace.fraction == 1)
	{
		VectorCopy (end, trace_trace.endpos);
	}
	else
	{
		for (i=0 ; i<3 ; i++)
			trace_trace.endpos[i] = start[i] + trace_trace.fraction * (end[i] - start[i]);
	}
	return trace_trace;
}

trace_t		CM_BoxTrace (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask)
{
	return CM_BoxTraceEx (start, end, mins, maxs, headnode, brushmask, 0);
}


/*
==================
CM_TransformedBoxTraceEx

Handles offseting and rotation of the end points for moving and
rotating entities, skipping brushes matching rejectmask.
==================
*/
#ifdef _MSC_VER
#pragma optimize( "", off )
#endif


trace_t		CM_TransformedBoxTraceEx (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask, int rejectmask,
						  vec3_t origin, vec3_t angles)
{
	trace_t		trace;
	vec3_t		start_l, end_l;
	vec3_t		forward, right, up;
	vec3_t		temp;
	qboolean	rotated;
	int			i;

	// subtract origin offset
	VectorSubtract (start, origin, start_l);
	VectorSubtract (end, origin, end_l);

	// rotate start and end into the models frame of reference
	if (headnode != box_headnode && 
	(angles[0] || angles[1] || angles[2]) )
		rotated = true;
	else
		rotated = false;

	if (rotated)
	{
		AngleVectors (angles, forward, right, up);

		VectorCopy (start_l, temp);
		start_l[0] = DotProduct (temp, forward);
		start_l[1] = -DotProduct (temp, right);
		start_l[2] = DotProduct (temp, up);

		VectorCopy (end_l, temp);
		end_l[0] = DotProduct (temp, forward);
		end_l[1] = -DotProduct (temp, right);
		end_l[2] = DotProduct (temp, up);
	}

	// sweep the box through the model
	trace = CM_BoxTraceEx (start_l, end_l, mins, maxs, headnode, brushmask, rejectmask);

	if (rotated && trace.fraction != 1.0)
	{
		// turn the normal back into the world: the inverse of the rotation above is its transpose
		VectorCopy (trace.plane.normal, temp);
		for (i=0 ; i<3 ; i++)
			trace.plane.normal[i] = temp[0]*forward[i] - temp[1]*right[i] + temp[2]*up[i];
	}

	trace.endpos[0] = start[0] + trace.fraction * (end[0] - start[0]);
	trace.endpos[1] = start[1] + trace.fraction * (end[1] - start[1]);
	trace.endpos[2] = start[2] + trace.fraction * (end[2] - start[2]);

	return trace;
}

trace_t		CM_TransformedBoxTrace (vec3_t start, vec3_t end,
						  vec3_t mins, vec3_t maxs,
						  int headnode, int brushmask,
						  vec3_t origin, vec3_t angles)
{
	return CM_TransformedBoxTraceEx (start, end, mins, maxs, headnode, brushmask, 0, origin, angles);
}

#ifdef _MSC_VER
#pragma optimize( "", on )
#endif



/*
===============================================================================

PVS / PHS

===============================================================================
*/

/*
===================
CM_DecompressVis
===================
*/
void CM_DecompressVis (byte *in, byte *out)
{
	int		c;
	byte	*out_p, *in_end;
	int		row;

	row = (numclusters+7)>>3;	
	out_p = out;
	in_end = map_visibility + numvisibility;

	if (!in || !numvisibility)
	{	// no vis info, so make all visible
		while (row)
		{
			*out_p++ = 0xff;
			row--;
		}
		return;		
	}

	// the rows are inside the lump; what runs out is left not visible
	do
	{
		if (in >= in_end)
		{
			memset (out_p, 0, row - (out_p - out));
			return;
		}
		if (*in)
		{
			*out_p++ = *in++;
			continue;
		}
		if (in_end - in < 2)
		{
			memset (out_p, 0, row - (out_p - out));
			return;
		}
	
		c = in[1];
		in += 2;
		if ((out_p - out) + c > row)
		{
			c = row - (out_p - out);
			Com_DPrintf ("warning: Vis decompression overrun\n");
		}
		while (c)
		{
			*out_p++ = 0;
			c--;
		}
	} while (out_p - out < row);
}

byte	*CM_ClusterPVS (int cluster)
{
	CM_EnsureVisRows (numclusters);
	if (cluster < 0 || cluster >= numclusters)
		memset (pvsrow, 0, visrow_cap);
	else if (!numvisibility || !map_vis || cluster >= map_vis->numclusters)
	{
		memset (pvsrow, 0, visrow_cap);
		CM_DecompressVis (NULL, pvsrow);
	}
	else
	{
		memset (pvsrow + ((numclusters+7)>>3), 0, visrow_cap - ((numclusters+7)>>3));
		CM_DecompressVis (map_visibility + map_vis->bitofs[cluster][DVIS_PVS], pvsrow);
	}
	return pvsrow;
}

byte	*CM_ClusterPHS (int cluster)
{
	CM_EnsureVisRows (numclusters);
	if (cluster < 0 || cluster >= numclusters)
		memset (phsrow, 0, visrow_cap);
	else if (!numvisibility || !map_vis || cluster >= map_vis->numclusters)
	{
		memset (phsrow, 0, visrow_cap);
		CM_DecompressVis (NULL, phsrow);
	}
	else
	{
		memset (phsrow + ((numclusters+7)>>3), 0, visrow_cap - ((numclusters+7)>>3));
		CM_DecompressVis (map_visibility + map_vis->bitofs[cluster][DVIS_PHS], phsrow);
	}
	return phsrow;
}


/*
===============================================================================

AREAPORTALS

===============================================================================
*/

void FloodArea_r (carea_t *area, int floodnum)
{
	int		i;
	dareaportal_t	*p;

	if (area->floodvalid == floodvalid)
	{
		if (area->floodnum == floodnum)
			return;
		Com_Error (ERR_DROP, "FloodArea_r: reflooded");
	}

	area->floodnum = floodnum;
	area->floodvalid = floodvalid;
	p = &map_areaportals[area->firstareaportal];
	for (i=0 ; i<area->numareaportals ; i++, p++)
	{
		if (portalopen[p->portalnum])
			FloodArea_r (&map_areas[p->otherarea], floodnum);
	}
}

/*
====================
FloodAreaConnections


====================
*/
void	FloodAreaConnections (void)
{
	int		i;
	carea_t	*area;
	int		floodnum;

	// all current floods are now invalid
	floodvalid++;
	floodnum = 0;

	// area 0 is not used
	for (i=1 ; i<numareas ; i++)
	{
		area = &map_areas[i];
		if (area->floodvalid == floodvalid)
			continue;		// already flooded into
		floodnum++;
		FloodArea_r (area, floodnum);
	}

}

void	CM_SetAreaPortalState (int portalnum, qboolean open)
{
	if (portalnum < 0 || portalnum >= numareaportals)
		Com_Error (ERR_DROP, "areaportal > numareaportals");

	portalopen[portalnum] = open;
	FloodAreaConnections ();
}

qboolean	CM_AreasConnected (int area1, int area2)
{
	if (map_noareas->value)
		return true;

	if (area1 < 0 || area1 >= numareas || area2 < 0 || area2 >= numareas)
		Com_Error (ERR_DROP, "area > numareas");

	if (map_areas[area1].floodnum == map_areas[area2].floodnum)
		return true;
	return false;
}


/*
=================
CM_WriteAreaBits

Writes a length byte followed by a bit vector of all the areas
that area in the same flood as the area parameter

This is used by the client refreshes to cull visibility
=================
*/
int CM_WriteAreaBits (byte *buffer, int area)
{
	int		i;
	int		floodnum;
	int		max_areas;
	int		bytes;

	if (!buffer)
		return 0;

	max_areas = numareas;
	if (max_areas < 1)
		max_areas = 1;
	if (max_areas > KPX_MAX_AREAS)
		max_areas = KPX_MAX_AREAS;
	if (area < 0 || area >= numareas)
		area = 0;

	bytes = (max_areas+7)>>3;
	if (bytes > KPX_MAX_AREABITS)
		bytes = KPX_MAX_AREABITS;

	if (map_noareas->value)
	{	// for debugging, send everything
		memset (buffer, 255, bytes);
	}
	else
	{
		memset (buffer, 0, bytes);

		floodnum = map_areas[area].floodnum;
		for (i=0 ; i<max_areas ; i++)
		{
			if (map_areas[i].floodnum == floodnum || !area)
				buffer[i>>3] |= 1<<(i&7);
		}
	}

	return bytes;
}


/*
===================
CM_WritePortalState

Writes the portal state to a savegame file.
Always preserves the exact 1024-portal retail prefix; appends extra portals (>1024)
via a tagged KPXS/PTRL footer when extended maps have more than MAX_MAP_AREAPORTALS.
===================
*/
#define KPX_PORTAL_MAGIC	0x5358504Bu	/* "KPXS" */
#define KPX_PORTAL_TAG		0x5054524Cu	/* "PTRL" */

void	CM_WritePortalState (FILE *f)
{
	CM_EnsureNullMap ();
	fwrite (portalopen, sizeof(qboolean) * MAX_MAP_AREAPORTALS, 1, f);
	if (cap_portalopen > MAX_MAP_AREAPORTALS)
	{
		unsigned int hdr[3];
		unsigned int extra = (unsigned int)(cap_portalopen - MAX_MAP_AREAPORTALS);
		hdr[0] = KPX_PORTAL_MAGIC;
		hdr[1] = KPX_PORTAL_TAG;
		hdr[2] = extra;
		fwrite (hdr, sizeof(hdr), 1, f);
		fwrite (portalopen + MAX_MAP_AREAPORTALS, sizeof(qboolean), (size_t)extra, f);
	}
}

/*
===================
CM_ReadPortalState

Reads the portal state from a savegame file
and recalculates the area connections
===================
*/
void	CM_ReadPortalState (FILE *f)
{
	long			pos_after_stock;
	unsigned int	hdr[3];

	CM_EnsureNullMap ();
	if (cap_portalopen > MAX_MAP_AREAPORTALS)
		memset (portalopen + MAX_MAP_AREAPORTALS, 0, sizeof(qboolean) * (size_t)(cap_portalopen - MAX_MAP_AREAPORTALS));
	FS_Read (portalopen, sizeof(qboolean) * MAX_MAP_AREAPORTALS, f);

	pos_after_stock = ftell (f);
	if (pos_after_stock >= 0
		&& fread (hdr, sizeof(hdr), 1, f) == 1
		&& hdr[0] == KPX_PORTAL_MAGIC
		&& hdr[1] == KPX_PORTAL_TAG
		&& hdr[2] <= (unsigned int)KPX_MAX_MAP_LUMP_ELEMS)
	{
		unsigned int extra = hdr[2];
		unsigned int avail = (cap_portalopen > MAX_MAP_AREAPORTALS)
			? (unsigned int)(cap_portalopen - MAX_MAP_AREAPORTALS) : 0u;
		unsigned int to_read = (extra < avail) ? extra : avail;
		if (to_read > 0)
			FS_Read (portalopen + MAX_MAP_AREAPORTALS, (int)(sizeof(qboolean) * to_read), f);
		if (extra > to_read)
			fseek (f, (long)(sizeof(qboolean) * (extra - to_read)), SEEK_CUR);
	}
	else if (pos_after_stock >= 0)
	{
		clearerr (f);
		fseek (f, pos_after_stock, SEEK_SET);
	}

	FloodAreaConnections ();
}

/*
=============
CM_HeadnodeVisible

Returns true if any leaf under headnode has a cluster that
is potentially visible
=============
*/
qboolean CM_HeadnodeVisible (int nodenum, byte *visbits)
{
	int		leafnum;
	int		cluster;
	cnode_t	*node;

	if (nodenum < 0)
	{
		leafnum = -1-nodenum;
		cluster = map_leafs[leafnum].cluster;
		if (cluster == -1)
			return false;
		if (visbits[cluster>>3] & (1<<(cluster&7)))
			return true;
		return false;
	}

	node = &map_nodes[nodenum];
	if (CM_HeadnodeVisible(node->children[0], visbits))
		return true;
	return CM_HeadnodeVisible(node->children[1], visbits);
}

#ifdef KP_OPTIONAL_RAGDOLL
int CM_EnumRagdollModelBrushes (unsigned int model_index, cm_ragdoll_brush_cb_t cb, void *user)
{
	unsigned char *nodes = NULL, *leaves = NULL, *brushes = NULL;
	int *stack = NULL;
	double *planes = NULL;
	unsigned int plane_cap = 0;
	unsigned int depth = 0, i, j;
	int ok = 0;

	if (!cb || numcmodels < 1 || model_index >= (unsigned int)numcmodels ||
		numnodes <= 0 || numplanes <= 0 || numleafs <= 0 ||
		numbrushes <= 0 || numbrushsides < 0 || numleafbrushes < 0 ||
		!map_cmodels || !map_nodes || !map_leafs || !map_brushes || !map_planes)
		return 0;

	nodes = (unsigned char *)calloc ((size_t)numnodes, 1);
	leaves = (unsigned char *)calloc ((size_t)numleafs, 1);
	brushes = (unsigned char *)calloc ((size_t)numbrushes, 1);
	stack = (int *)malloc (((size_t)numnodes + 1) * sizeof *stack);
	if (!nodes || !leaves || !brushes || !stack)
		goto done;

	stack[depth++] = map_cmodels[model_index].headnode;
	while (depth)
	{
		int at = stack[--depth];
		if (at >= 0)
		{
			if (at >= numnodes || nodes[at] || depth + 2 > (unsigned int)numnodes + 1)
				goto done;
			nodes[at] = 1;
			stack[depth++] = map_nodes[at].children[0];
			stack[depth++] = map_nodes[at].children[1];
		}
		else
		{
			int index = -1 - at;
			cleaf_t *leaf;
			if (index < 0 || index >= numleafs)
				goto done;
			if (leaves[index])
				continue;
			leaves[index] = 1;
			leaf = &map_leafs[index];
			if ((unsigned long long)leaf->firstleafbrush + (unsigned long long)leaf->numleafbrushes > (unsigned long long)numleafbrushes)
				goto done;
			for (i = 0; i < leaf->numleafbrushes; ++i)
			{
				unsigned int brush = map_leafbrushes[leaf->firstleafbrush + i];
				if (brush >= (unsigned int)numbrushes)
					goto done;
				brushes[brush] = 1;
			}
		}
	}

	for (i = 0; i < (unsigned int)numbrushes; ++i)
	{
		cbrush_t *brush;
		if (!brushes[i])
			continue;
		brush = &map_brushes[i];
		if (brush->firstbrushside < 0 || brush->numsides < 4 ||
			(unsigned long long)(unsigned int)brush->firstbrushside + (unsigned long long)(unsigned int)brush->numsides > (unsigned long long)numbrushsides)
			goto done;
		if ((unsigned int)brush->numsides > plane_cap)
		{
			double *grown = (double *)realloc (planes, (size_t)brush->numsides * 4 * sizeof *planes);
			if (!grown)
				goto done;
			planes = grown;
			plane_cap = (unsigned int)brush->numsides;
		}
		for (j = 0; j < (unsigned int)brush->numsides; ++j)
		{
			cplane_t *p = map_brushsides[brush->firstbrushside + j].plane;
			uintptr_t addr = (uintptr_t)p, base = (uintptr_t)map_planes;
			if (!p || addr < base || (addr - base) % sizeof *p || (addr - base) / sizeof *p >= (unsigned int)numplanes)
				goto done;
			planes[4 * j + 0] = p->normal[0];
			planes[4 * j + 1] = p->normal[1];
			planes[4 * j + 2] = p->normal[2];
			planes[4 * j + 3] = p->dist;
		}
		if (!cb (brush->contents, planes, (unsigned int)brush->numsides, user))
			goto done;
	}
	ok = 1;
done:
	free (nodes);
	free (leaves);
	free (brushes);
	free (stack);
	free (planes);
	return ok;
}
#endif

