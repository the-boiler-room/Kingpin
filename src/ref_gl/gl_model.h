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

/*

d*_t structures are on-disk representations
m*_t structures are in-memory

*/

/*
==============================================================================

BRUSH MODELS

==============================================================================
*/


//
// in memory representation
//
// !!! if this is changed, it must be changed in asm_draw.h too !!!
typedef struct
{
	vec3_t		position;
} mvertex_t;

typedef struct
{
	vec3_t		mins, maxs;
	vec3_t		origin;		// for sounds or lights
	float		radius;
	int			headnode;
	int			visleafs;		// not including the solid leaf 0
	int			firstface, numfaces;
} mmodel_t;


#define	SIDE_FRONT	0
#define	SIDE_BACK	1
#define	SIDE_ON		2


#define	SURF_PLANEBACK		2
#define	SURF_DRAWSKY		4
#define SURF_DRAWTURB		0x10
#define SURF_DRAWBACKGROUND	0x40
#define SURF_UNDERWATER		0x80
#define SURF_RECACHE		0x100		// rebuild the lightmap once on the next draw (cleared when used)
// faces a map overlay draws instead. Hidden faces are skipped by the world, inline-model and
// reflection loops only; R_LightPoint, dynamic-light marking, lightpaint, the world vertex buffer and the lightmap pages keep them.
#define SURF_HIDDEN_OVL		0x200		// hidden by the map's overlay (set at load)
#define SURF_HIDDEN_DIAG	0x400		// hidden by the r_hidefaces diagnostic
#define SURF_HIDDEN			(SURF_HIDDEN_OVL|SURF_HIDDEN_DIAG)
// surfaces of the map overlay (gl_rovl.c), stored after the BSP faces in the world's surface array
#define SURF_OVERLAY		0x800		// an overlay triangle: in no node or leaf list; drawn by OVL_Draw through GL_RenderLightmappedPoly
#define SURF_OVL_GPU		0x1000		// its lightmap rectangle is too large for the CPU lightmap paths (R_BuildLightMap): the world shader only
// a translucent face without light data: no lightmap, drawn flat (set at load)
#define SURF_UNLIT			0x2000
// an alpha-tested face whose polygon fits one tile of its texture: the texture's T wrap is clamped to the edge (set at load)
#define SURF_CLAMP_T		0x4000

// groups of texinfo flags (SURF_*, q_shared.h)
#define SURF_NOLIGHTMAP		(SURF_SKY | SURF_WARP)						// no lightmap: sky, and water (drawn warped, unlit)
#define SURF_SEE_THROUGH	(SURF_TRANS33 | SURF_TRANS66 | SURF_ALPHA)	// blended or alpha-tested: not in the world's vertex buffer, never an overlay's base material
// a map author's flag on a translucent face: it keeps the lightmap the map was compiled with (no neutral fill)
#define SURF_BAKED_LIGHT	0x10000

// !!! if this is changed, it must be changed in asm_draw.h too !!!
typedef struct
{
	unsigned int	v[2];
	unsigned int	cachededgeoffset;
} medge_t;

// the world's material properties of one texinfo: the values derived from the BSP surface flags and
// the legacy rules, then the texture's own .props (image_t.props). The world draw reads these; differs says which a .props changed.
enum { RMW_ALPHA_OPAQUE, RMW_ALPHA_MASK, RMW_ALPHA_BLEND };
enum { RMW_DLIGHT_AUTO, RMW_DLIGHT_ON, RMW_DLIGHT_OFF };
#define RMW_D_SPEC		0x0001		// specular, roughness
#define RMW_D_ENV		0x0002		// env, env strength
#define RMW_D_RGB		0x0004		// lighting rgb
#define RMW_D_ALPHA		0x0008
#define RMW_D_REFL		0x0010		// reflection strength (window reflections)
#define RMW_D_FLOW		0x0020
#define RMW_D_DLIGHT	0x0040
#define RMW_D_NORMAL	0x0080		// normal texture (+ normal scale / relief / ripple params)
#define RMW_D_SHADER	(RMW_D_SPEC | RMW_D_ENV | RMW_D_RGB | RMW_D_NORMAL)	// a lightmapped surface with one of these takes the world shader's PROPS program

typedef struct rm_wmat_s
{
	int			spec;				// specular: flag 0x400 (the BSP's, or gl_test_specular's name rules at load)
	float		roughness;			// 1
	int			roughness_set;		// 1 when roughness was explicitly written in .props
	int			env;				// 0 none, 1 engine (textures/reflmap.tga), 2 PATH
	char		env_path[64];
	struct image_s	*env_image;
	float		env_strength;		// 0.4
	float		refl_strength;		// window reflection: 0.1 (SURF_REFLECT_WEAK), 0.3 (SURF_REFLECT_STRONG), 0 none (doubled on the hardware renderers at draw)
	int			refl_fake;			// SURF_REFLECT_FAKE (with gl_reflections: blended GL_ONE, GL_SRC_COLOR)
	int			alpha;				// RMW_ALPHA_*: SURF_ALPHA -> mask (alpha test GL_GREATER 0.6, 0.03 with a transparent border), TRANS33 / TRANS66 -> blend
	float		alpha_value;		// mask: the cutoff; blend: 0.33 / 0.66; opaque 1
	float		flow;				// flow speed, units per second: SURF_FLOWING -> 32 (64 units every 2 s), else 0
	int			dlight;				// RMW_DLIGHT_*: auto = no dynamic lights on a specular surface while gl_specular is on
	float		rgb[3];				// lighting rgb (1, 1, 1)
	char		normal_path[64];	// normal texture = PATH (OpenGL +Y tangent-space normal map)
	struct image_s	*normal_image;	// PBR_IMG_RELIEF (walls/floors/bmodels) or PBR_IMG_WATERN (SURF_WARP water)
	float		normal_scale;		// normal scale (0..10, default 1)
	float		normal_mean[3];		// mean level-0 vector (n_bar) of normal_image (PBR_IMG_RELIEF)
	float		relief_direct;		// relief direct (0..4, default 0.6)
	float		relief_spec[3];		// relief specular (0..100, default 0; auto 1 when specular=1 or on rippled water)
	int			relief_spec_set;	// 1 when relief specular was explicitly written in .props
	float		ripple_tiling[2];	// ripple tiling (0.01..64, default 1.0, 1.7)
	float		ripple_scroll[2][2];// ripple scroll (-64..64, UV/sec for layers 0 & 1)
	int			ripple_scroll_set;	// 1 when ripple scroll was explicitly written in .props
	int			differs;			// RMW_D_*: keys a texture's .props set to another value than the derived one
} rm_wmat_t;

typedef struct mtexinfo_s
{
	float		vecs[2][4];
	int			flags;
	int			value;				// BSP texinfo emission value (SURF_LIGHT)
	int			numframes;
	struct mtexinfo_s	*next;		// animation chain
	image_t		*image;
	rm_wmat_t	*wmat;				// the material properties (always set at load)
} mtexinfo_t;

#define	VERTEXSIZE	7

typedef struct glpoly_s
{
	struct	glpoly_s	*next;
	struct	glpoly_s	*chain;
	int		numverts;
	int		flags;			// for SURF_UNDERWATER (not needed anymore?)
	float	verts[4][VERTEXSIZE];	// variable sized (xyz s1t1 s2t2)
} glpoly_t;

typedef struct msurface_s
{
	int			visframe;		// should be drawn when node is crossed

	cplane_t	*plane;
	int			flags;

	int			firstedge;	// look up in model->surfedges[], negative numbers
	int			numedges;	// are backwards edges

	int			texturemins[2];	// the lightmap's frame: luxel 0's position on its axes (R_LightmapVecs), and
	int			extents[2];		// 16 x (its size in luxels - 1); a fine lightmap's (DECOUPLED_LM) where the face has one

	int			light_s, light_t;	// gl lightmap coordinates
	int			dlight_s, dlight_t; // gl lightmap coordinates for dynamic lightmaps
	glpoly_t	*polys;				// multiple if warped
	struct	msurface_s	*texturechain;
	struct  msurface_s	*lightmapchain;
	struct entity_s	*alpha_entity;		// on the translucent chain: the brush entity it belongs to (NULL = the world)

	mtexinfo_t	*texinfo;

// lighting info
	int			dlightframe;
	unsigned	dlightbits;

	int			lightmaptexturenum;
	byte		styles[MAXLIGHTMAPS];
	float		cached_light[MAXLIGHTMAPS];	// values currently used in lightmap
	byte		*samples;		// [numstyles*surfsize]
	byte		*orig_samples;	// unmodified static lightmap samples (before lightpaint charring)
	float		(*lmvecs)[4];	// a fine lightmap's axes (DECOUPLED_LM: 16 x its record's rows); NULL: the texinfo's

	// world vertex buffer: the polygon's first vertex and count (vbo_n 0 = not in the buffer)
	int			vbo_first;
	int			vbo_n;
} msurface_t;

// The axes of a surface's lightmap: a world point's position on them less texturemins, divided by 16, is its luxel
// position (luxel (i, j) lit at (i, j)). A fine lightmap's own, else the texinfo's.
static inline float (*R_LightmapVecs (const msurface_t *surf))[4]
{
	return surf->lmvecs ? surf->lmvecs : surf->texinfo->vecs;
}

typedef struct mnode_s
{
// common with leaf
	int			contents;		// -1, to differentiate from leafs
	int			visframe;		// node needs to be traversed if current
	
	float		minmaxs[6];		// for bounding box culling

	struct mnode_s	*parent;

// node specific
	cplane_t	*plane;
	struct mnode_s	*children[2];	

	unsigned int		firstsurface;
	unsigned int		numsurfaces;
} mnode_t;



typedef struct mleaf_s
{
// common with node
	int			contents;		// wil be a negative contents number
	int			visframe;		// node needs to be traversed if current

	float		minmaxs[6];		// for bounding box culling

	struct mnode_s	*parent;

// leaf specific
	int			cluster;
	int			area;

	msurface_t	**firstmarksurface;
	int			nummarksurfaces;
} mleaf_t;


//===================================================================

//
// Whole model
//

typedef enum {mod_bad, mod_brush, mod_sprite, mod_alias } modtype_t;

typedef struct model_s
{
	char		name[MAX_QPATH];

	int			registration_sequence;

	modtype_t	type;
	int			numframes;
	
	int			flags;

//
// volume occupied by the model graphics
//		
	vec3_t		mins, maxs;
	float		radius;

//
// solid volume for clipping 
//
	qboolean	clipbox;
	vec3_t		clipmins, clipmaxs;

//
// brush model
//
	int			firstmodelsurface, nummodelsurfaces;
	int			lightmap;		// only for submodels
	qboolean	has_anim_tex;	// submodel contains at least one animated (texinfo->next) surface

	int			numsubmodels;
	mmodel_t	*submodels;

	int			numplanes;
	cplane_t	*planes;

	int			numleafs;		// number of visible leafs, not counting 0
	mleaf_t		*leafs;

	int			numvertexes;
	mvertex_t	*vertexes;

	int			numedges;
	medge_t		*edges;

	int			numnodes;
	int			firstnode;
	mnode_t		*nodes;

	int			numtexinfo;
	mtexinfo_t	*texinfo;

	int			numsurfaces;
	msurface_t	*surfaces;
	int			numovlsurfaces;	// map overlay surfaces at surfaces[numsurfaces ..], 0 without an overlay

	int			numsurfedges;
	int			*surfedges;

	int			nummarksurfaces;
	msurface_t	**marksurfaces;

	dvis_t		*vis;
	int			vissize;		// bytes of vis
	int			num_vis_clusters;
	int			*cluster_leaf_offsets;
	int			*cluster_leafs;

	byte		*lightdata;
	int			lightsize;		// bytes of lightdata; the map's own copy of it follows, which light paint never changes
	byte		*orig_lightdata;
	struct lightgrid_s	*lightgrid;	// the map's light grid (BSPX LIGHTGRID_OCTREE, gl_bspx.h) in its memory; NULL: none

	// for alias models and skins
	image_t		*skins[MAX_MD2SKINS];
	image_t		*fallback_skin;		// resolved actor "001" fallback when skins[] is empty (never occupies skins[0])

	int			extradatasize;
	void		*extradata;

	void			*fxprops;	// sprite models: their .props resolved (an fx_props_t in the hunk), NULL when none
	struct rmodel_s	*rm;		// MD2 / MDX: the render model (gl_rmodel.h), allocated in the model's hunk
} model_t;

//============================================================================

void	Mod_Init (void);
void	Mod_ClearAll (void);
model_t *Mod_ForName (char *name, qboolean crash);
extern model_t	*loadmodel;				// the model being loaded (gl_model.c)
float	Mod_LinearToSrgb (float x);
qboolean Mod_LumpFits (int fileofs, int filelen, int size, int filesize);	// a lump inside a file of filesize bytes, in whole items
void	LP_LoadMapFile (model_t *map);		// the map's light paint file (maps/NAME.pnt)
mleaf_t *Mod_PointInLeaf (vec3_t p, model_t *model);
byte	*Mod_ClusterPVS (int cluster, model_t *model);

void	Mod_Modellist_f (void);

void	*Hunk_Begin (int maxsize);
void	*Hunk_Alloc (int size);
int		Hunk_End (void);
void	Hunk_Free (void *base);

void	Mod_FreeAll (void);
void	Mod_Shutdown (void);
model_t	*Mod_KnownModel (int slot);
void	Mod_Free (model_t *mod);
