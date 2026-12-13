/*
Copyright (C) 2026 The kp-refgl contributors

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
 * gl_rovl.c: map overlays.
 *
 * A map overlay is `maps/NAME.overlay.glb`. Its pieces become WORLD SURFACES (one pipeline for both): every surface is an
 * msurface_t stored after the BSP faces in the world model's surface array, with a texinfo, a plane, a glpoly_t of the engine's 7 floats per
 * vertex, lightmap styles and samples, so the world vertex buffer, the buckets, the world lighting shader, the fixed-function path with the
 * combined static lightmap page and the CPU lightmap paths (R_BuildLightMap, R_AddDynamicLights, lightpaint) take it as they take a BSP face.
 * A surface is one triangle of the file, except that the triangles of a piece that are a hidden face's whole polygon (vertex for vertex)
 * become one surface in the face's fan order (a "copy"). Surfaces are in no node or leaf list:
 *  - a surface that lies on a hidden face (its "host") is drawn in that face's place during R_RecursiveWorldNode (OVL_DrawHosted) and takes
 *    the face's dynamic-light bits and lightpaint; a copy whose texinfo mapping, rectangle, styles and samples equal its face's draws from
 *    the face's lightmap page (same texels, same bucket, the original's draw order);
 *  - any other surface is drawn after the traversal (OVL_Draw) when one of its leaves is visible (PVS, area bits), its box is in the frustum
 *    and the eye is on its front side. Its leaves (OVL_Finish): the non-solid leaves its box touches, plus, for a piece with a hide list, the
 *    leaves of the piece's hidden faces near it, and for a surface inside solid of a piece without one, the leaves of the overlay's hidden
 *    faces near it: geometry placed behind the old planes is seen through the faces it replaces (OVL_SeenThrough).
 *
 * Load (all or nothing; a problem refuses the whole overlay with one console line and the map draws as 1999):
 *   OVL_Begin         Mod_LoadBrushModel, before the lumps: find the file (same or higher-ranked game directory than the .bsp), parse it
 *                     (cgltf), check the map's SHA-256 and units, the keys, the hide lists (in range, model 0, not sky), read the
 *                     lightmaps (.hdr, raw 1999 byte units), build the triangles in game space.
 *   OVL_BuildSurfaces Mod_LoadFaces, after the BSP faces: materials (the BSP's image and world material for extras.kingpin.texture),
 *                     the surfaces.
 *   OVL_BuildPages    GL_EndBuildingLightmaps, after the last BSP page: the overlay pages get the page numbers after the BSP's; their
 *                     combined static textures are made by R_BuildLightMap from the surfaces' samples (the BSP's own code).
 *   WL_Prepare        (gl_rworld.c) uploads the raw style-slot textures of the overlay pages (OVL_SlotImage).
 *   OVL_Finish        end of Mod_LoadBrushModel: the leaves each surface touches; the summary line.
 * Per frame: OVL_Frame (R_DrawWorld) sets or clears SURF_HIDDEN_OVL on the hidden faces: the overlay is drawn only while the world
 * lighting shader path is selected (WL_Mode); otherwise the whole map draws as 1999 and one line says so.
 */
#define R_LOG_AREA	LA_MAP		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_rmodel.h"
#include "gl_prof.h"
#include "gl_core.h"
#include "gl_glstate.h"

#pragma warning (push, 0)
#include "cgltf.h"
#pragma warning (pop)
#include "mikktspace.h"

// stb_image's Radiance .hdr reader only, private to this file (gl_imgdec.c keeps its own PNG / JPEG decoder: the dispatch of those is unchanged)
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_HDR
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 4096
#pragma warning (push, 0)
#include "stb_image.h"
#pragma warning (pop)

#define OVL_MAXFILE		(256 << 20)
#define OVL_MAXSURFS	(1 << 20)
#define OVL_MAXPAGES	64
#define OVL_LM_MAXDIM	2048
#define OVL_CPU_TEXELS	867			// R_BuildLightMap's s_blocklights holds this many texels (gl_light.c: size > sizeof (s_blocklights) >> 4)
#define OVL_LEAF_EPS	1.0f		// the surface box is grown by this much before it is pushed down the BSP (a face on a node plane stays in its leaf)
#define OVL_HIDE_NEAR	64.0f		// a surface seen through hidden faces takes the leaves of those within this many units of the nearest (estimated)

extern int	tex_spec_alpha;
float	Mod_LinearToSrgb (float x);		// gl_model.c
unsigned char *GL_DecodeImage (const unsigned char *buf, int len, int *width, int *height, const char **reason);	// gl_imgdec.c
image_t	*GL_LoadDecodedWall (char *name, byte *pixels, int w, int h);	// gl_image.c
image_t	*GL_LoadDecodedEmissive (char *name, byte *pixels, int w, int h);	// gl_image.c
extern int	r_visframecount;
void	R_BuildLightMap (msurface_t *surf, byte *dest, int stride);
void	LP_PaintSurface (lightpaint_t *lp, msurface_t *surf, float dist);
void	R_SetCacheState (msurface_t *surf);
int		LM_NumPages (void);
void	LM_UploadOverlayPage (int page, int w, int h, const byte *rgba);
void	R_DrawOverlaySurface (msurface_t *s);
qboolean RW_OverlayPathOn (void);
qboolean RW_WorldShaderReady (void);
const float *R_ModelOrg (void);
image_t	*R_TextureAnimation (mtexinfo_t *tex);	// gl_rsurf.c

typedef struct
{
	char	path[MAX_QPATH];
	int		w, h;
	byte	*rgb;					// w * h * 3 bytes: the .hdr values rounded (raw 1999 lightmap byte units)
} ovl_lmfile_t;

typedef struct
{
	int		file[4];				// ovl_lmfile_t per style slot, -1 none
	int		w, h;
	int		white;					// the 1 x 1 page of pieces without a lightmap
} ovl_page_t;

typedef struct
{
	char	name[64];
	int		page;					// ovl_page_t index
	int		lit;					// has a lightmap (TEXCOORD_1, samples)
	byte	styles[4];
	int		nstyles;
	int		firsthide, numhide;		// in ovl.hide
	int		firstsurf, numsurfs;
} ovl_piece_t;

typedef struct
{
	float	xyz[3][3];				// game space, in the file's order (counter-clockwise around the front, glTF's rule)
	float	st[3][2];
	float	lm[3][2];
	int		piece, mat;
	int		degenerate;				// no area (kept: its vertices can complete a face it was cut from)
	int		host;					// the hidden face it lies on, -1 none
	float	fr[3][7];				// relief materials only: per corner the normal (3), the tangent (3) and its handedness w, game space
} ovl_tri_t;

typedef struct
{
	int		piece, mat, host;
	int		nv, firstv;				// vertices in ovl.dv, 7 floats each, in the engine's order (clockwise around the front)
	int		copy;					// the host's whole polygon, vertex for vertex (its triangles merged back into the face's fan)
	int		tri;					// a triangle of a polygon that is not a copy
} ovl_poly_t;

typedef struct
{
	char	texture[MAX_QPATH];		// extras.kingpin.texture: a game texture name ("bricks/b_rc_v16a"), else ""
	int		alpha;					// RMW_ALPHA_OPAQUE / RMW_ALPHA_MASK
	float	cutoff;
	int		image;					// glTF image index of the colour texture (base colour, or emissive for an emissive unlit material), -1 none
	float	mul[4];					// the colour factor in display space (sRGB-encoded rgb, linear alpha), multiplied into the texels
	int		unlit;					// drawn without lightmap at full intensity (the 1 x 1 white page): extras.kingpin.unlit, or emission >= 1
	int		emissive;				// unlit by its emission: the image is uploaded gamma only (emitted light, as gl_model.c does for model emission)
	float	glow[3];				// emissive: the bloom's emissive source: its display colour (mul) x the emission's magnitude
	int		water;					// extras.kingpin.water: alphaMode BLEND, drawn in the translucent pass with the piece's lightmap (OVL_DrawAlpha)
	float	opacity;				// water: baseColorFactor alpha (the draw's alpha, times the texel alpha)
	float	flow;					// water: extras.kingpin.water.flow, texels per second (has_flow); else the world material's flow speed
	int		has_flow;
	int		warp;					// water: extras.kingpin.water.warp, the 1999 water's turbulence of the texture coordinates
	// water ripples: a water material with a normalTexture draws lamp highlights and Fresnel opacity (OVL_DrawAlpha)
	int		ripple;					// has a normalTexture
	int		nimg;					// glTF image index of the normalTexture, -1 none
	image_t	*nimage;				// its upload (PBR_IMG_WATERN), made by OVL_MatRef
	float	nscale;					// normalTexture.scale (the slopes' factor)
	float	rough;					// pbrMetallicRoughness.roughnessFactor (glTF's perceptual roughness; GGX alpha = rough^2)
	float	spec[3];				// extras.kingpin.water.specular: the lamps' radiometry into the bake's encode (2^EV x light tint), default 1
	float	scroll[2][2];			// extras.kingpin.water.ripple.scroll: TEXCOORD_0 units per second of the two layers
	int		has_scroll;
	float	tiling[2];				// extras.kingpin.water.ripple.tiling: the layers' repeats per TEXCOORD_0 unit
	// relief: an opaque or MASK lit material with a normalTexture; the lightmap redistributed by the overlay's lamps (OVL_DrawRelief)
	int		relief;
	int		rimg;					// glTF image index of its normalTexture
	float	rscale;					// normalTexture.scale (baked into the upload)
	float	rk;						// extras.kingpin.relief.direct: the share of the page that is the lamps' direct light, in display terms
	float	rspec[3];				// extras.kingpin.relief.specular: 2^EV x light tint of the page encode; 0 = no specular pass
	int		has_rspec;
	float	rrough;					// pbrMetallicRoughness.roughnessFactor (the specular lobe)
	int		rmap;					// its upload in ovl.rmaps (shared by the materials with the same image and scale), -1 none yet
	int		rnorm;					// relief from its own normalTexture; 0 with relief set: in the pass for its detail only (the flat map, OVL_FLATMAP)
	// detail: extras.kingpin.detail, a small tiling colour modulation and / or detail normal map, applied in the relief pass
	int		detail;
	int		dimg, dnimg;			// glTF image indices of detail.texture / detail.normal, -1 none
	float	dnscale;				// detail.normal.scale (baked into the upload, as normalTexture.scale)
	float	dtile[2];				// detail.tiling: repeats per TEXCOORD_0 unit (s, t)
	float	dstr[2];				// detail.strength: colour, normal (0..4; 1 = the maps as authored)
	float	dfade[2];				// detail.fade: [start, end] distance from the eye in game units: full detail before start, none after end
	int		dcol, dnrm;				// the uploads: ovl.dcols index, ovl.rmaps index; -1 none
} ovl_mat_t;

typedef struct
{
	int		piece, mat;
	image_t	*image;
	mtexinfo_t	*base;				// the BSP texinfo whose flags, world material and animation the surfaces take, or NULL
	rm_wmat_t	*wmat;
	int		flags;
} ovl_matref_t;

typedef struct
{
	float	mins[3], maxs[3];
	int		firstleaf, numleafs;
	int		host;					// the hidden face this surface lies on (its dynamic lights, lightpaint), -1 none
	int		piece;
	int		copy;					// the host's polygon (merged triangles)
	int		alias;					// a copy whose lightmap is the host's, byte for byte: it uses the host's lightmap page (OVL_BuildSurfaces)
	int		page;					// ovl_page_t index: the piece's page, or the white page for a surface of an unlit material
	int		mat;					// ovl_mat_t index
} ovl_sinfo_t;

static struct
{
	model_t			*model;			// the world model the overlay belongs to (NULL: none)
	char			file[MAX_QPATH];
	char			map[MAX_QPATH];
	void			*glb;			// the file (FS) and its parse, kept from OVL_Begin to OVL_BuildSurfaces
	cgltf_data		*data;
	ovl_tri_t		*tris;
	int				ntris, ndegenerate;
	ovl_piece_t		*pieces;
	int				npieces;
	ovl_mat_t		*mats;
	int				nmats;
	ovl_lmfile_t	lm[OVL_MAXPAGES * 4];
	int				nlm;
	ovl_page_t		pages[OVL_MAXPAGES];
	int				npages;
	int				firstpage;		// engine page number of overlay page 0
	int				*hide;			// per piece lists
	int				nhide;
	int				*hideset;		// the union, each id once
	int				nhideset;
	int				bspfaces;
	ovl_matref_t	*refs;
	int				nrefs, refcap;
	// built
	msurface_t		*surfs;			// model->surfaces + bspfaces
	int				nsurfs;
	msurface_t		*surfarray;		// the whole (BSP + overlay) surface array, malloc'd: freed with the model
	mtexinfo_t		*texinfos;
	cplane_t		*planes;
	byte			*polys;			// the glpoly_t of the surfaces (variable size)
	int				ncopies;		// surfaces that are a hidden face's polygon (merged triangles)
	int				naliases;		// copies that draw from their face's lightmap page
	int				aliasfail[5];	// development (r_overlay_diag 2): texinfo, no samples, styles, rectangle, samples
	int				mergefail[4];	// triangle groups on a hidden face not merged: other geometry, area, a seam, a corner without attributes
	byte			*samples;
	rm_wmat_t		*wmats;			// alpha-tested copies of world materials
	int				nwmats;
	ovl_sinfo_t		*info;
	int				*leafs;
	int				nleafs;
	int				ngpu;
	int				nhosted;		// surfaces lying on one of their piece's hidden faces
	int				*facehost;		// per BSP face: the first overlay surface it hosts, -1 none (lightpaint)
	int				*hostnext;		// per overlay surface: the next surface of the same host face
	int				npaints;		// lightpaints taken over from host faces (development count)
	int				*leafframe, *leafbits;	// dynamic lights of hostless surfaces: the leaves R_MarkLights' walk reaches, per frame
	int				nlights;		// KHR_lights_punctual lights in the file
	int				whitepage;		// the 1 x 1 white page of unlit materials, -1 none yet
	int				nunlit;			// surfaces of unlit materials
	int				nthrough, nthrough_solid, ncovered;	// visibility (OVL_Finish): surfaces given hidden faces' leaves, of those inside solid; in solid, nothing hidden near
	char			ignored[160];	// features of the file this version does not apply (announced once)
	int				usable;			// loaded completely and the world lighting shader exists
	int				active;			// SURF_HIDDEN_OVL set on the hidden faces (the overlay is drawn)
	int				off_said;
	int				drawn, drawn_frame;	// overlay surfaces drawn by the last world draw
	int				fogmode;		// asset.extras.kingpin.fog: OVL_FOG_MAP (absent: the map's own fog), OVL_FOG_SET (fogcolor, fogdensity), OVL_FOG_OFF
	float			fogcolor[3], fogdensity;
	int				bloom;			// asset.extras.kingpin.bloom present; bloomv: strength, threshold, radius (< 0: the cvar's value)
	float			bloomv[4];
	int				nwater;			// surfaces of water materials (the translucent pass, OVL_DrawAlpha)
	int				nwaterhide;		// hidden faces that are water or translucent (warp, trans33, trans66)
	// water ripples
	struct ovl_wlight_s	*wl;		// the KHR_lights_punctual lights of the file's nodes, in game space
	int				nwl;
	int				nripple;		// surfaces of water materials with a normal map
	float			*wframe;		// per overlay surface (ripple ones): tangent (s), bitangent (-t), front normal, world space, 9 floats
	short			*wlist;			// per overlay surface: OVL_WLIGHTS light indices (ovl.wl), -1 = none
	int				nwpairs, nwblocked;	// light-surface pairs kept; lights left out because the map's solid is between them and the surface
	// the translucent group: the visible blended surfaces of this frame (OVL_QueueAlpha), sorted and drawn by R_DrawAlphaSurfaces
	struct ovl_akey_s	*akey;		// ovl.nsurfs entries (allocated at the first queued surface)
	msurface_t		**asorted;		// the same surfaces in drawing order (OVL_AlphaSorted)
	int				naq;
	// relief
	int				nrelief;		// surfaces of relief materials
	struct ovl_rmap_s	*rmaps;		// the relief normal maps' uploads (one per image and scale)
	int				nrmaps;
	byte			*rvert;			// the relief surfaces' vertices, OVL_RSTRIDE bytes each (OVL_BuildSurfaces; the light indices: OVL_PickReliefLights)
	int				nrvert;
	int				*rfirst;		// per overlay surface: its first vertex in rvert, -1 = no relief
	int				nrpairs, nrblocked;	// light-surface pairs kept; left out because the map's solid is between
	int				nrgen, nrgiven;	// relief triangles whose tangents were generated (MikkTSpace) / read from TANGENT
	int				nrnoarea;		// relief triangles with area but no TEXCOORD_0 area: drawn without relief
	int				*rq;			// this frame's visible relief surfaces (OVL_DrawHosted, OVL_Draw), drawn by OVL_DrawRelief
	int				nrq;
	int				*eq;			// this frame's visible surfaces of emissive materials (the bloom's emissive source, OVL_DrawEmissive)
	int				neq, maxeq;
	struct ovl_rkey_s	*rkeys;		// the same, with their drawing keys (sorted)
	int				nrspec;			// relief surfaces of materials with a specular pass
	// detail
	struct ovl_dcol_s	*dcols;		// the detail colour tiles' uploads (one per image)
	int				ndcols;
	int				ndetail;		// relief-pass surfaces of materials with detail
	int				flatmap;		// ovl.rmaps index of the flat normal map (materials in the pass for their detail only), -1 none yet
	glbuf_t			rvbo, ribo;		// the vertices (static, made at the first draw) and the index stream
} ovl;

typedef struct ovl_akey_s
{
	int		q;						// the eye's distance to the surface's plane in 1/64 units (farther = drawn first)
	int		idx;					// the surface's index: the file's order for coplanar layers (lower index drawn first)
} ovl_akey_t;

#define OVL_WLIGHTS		8			// lights per water surface (the nearest the map does not block; assumed enough for a channel)
#define OVL_WSUNK		24.0f		// a light this close behind the map's solid is a lamp sunk into an old wall: it still lights (estimated)

typedef struct ovl_wlight_s
{
	int		kind;					// 1 point, 2 spot, 3 directional
	float	pos[3];					// game space
	float	dir[3];					// the direction the light shines (spot, directional), game space
	float	rad[3];					// colour x intensity / 683: W/sr (point, spot) or W/m^2 (directional) in Blender's units (1 unit = 1 game unit)
	float	range;					// 0 = infinite
	float	spot_scale, spot_offset;	// KHR_lights_punctual's cone: clamp (cos x scale + offset, 0, 1)^2
} ovl_wlight_t;

// relief. A vertex: position (3 floats), TEXCOORD_0 (2), lightmap (2) (the glpoly's 7 floats, copied when the buffer is made),
// normal (3), tangent + w (4), 8 light indices (bytes, 255 none)
#define OVL_RSTRIDE		64
#define OVL_RLIGHTS		32			// the overlay's lights the relief program holds (more are not used by relief: listed)
#define OVL_RPERSURF	8			// lights per relief surface (the strongest at its centre, in front of it)

typedef struct ovl_rkey_s
{
	int		det;					// drawn with the detail program (a material with detail, r_overlay_detail on)
	int		surf, rmap, mat, tex, lm;
} ovl_rkey_t;

// a detail colour tile's upload (linear box mips: every level keeps the mean, so a minified tile converges to neutral)
typedef struct ovl_dcol_s
{
	int		img;					// glTF image index
	image_t	*image;
	float	mean[3];				// the mean of the uploaded level-0 texels as the shader samples them (byte / 255): the neutral value
	int		w, h;
} ovl_dcol_t;

typedef struct ovl_rmap_s
{
	int		img;					// glTF image index
	float	scale;					// normalTexture.scale baked in
	image_t	*image;					// PBR_IMG_RELIEF upload
	float	mean[3];				// the mean of the level-0 vectors (tangent space), as the shader decodes them
	int		w, h;					// the upload's size
} ovl_rmap_t;

#define OVL_FOG_MAP		0
#define OVL_FOG_SET		1
#define OVL_FOG_OFF		2

// the lit translucent pass of water materials (OVL_DrawAlpha): built when an overlay with water loads, forgotten by OVL_Shutdown (GLP_FreeAll deletes it)
static glprog_t	ovl_wprog;
static int		ovl_wprog_built, ovl_wprog_ok, ovl_wu_color, ovl_wu_flow, ovl_wu_warp, ovl_wu_fogon;
// the ripple program (normal map, lamp highlights, Fresnel opacity): optional; without it ripple water draws with ovl_wprog
static glprog_t	ovl_rprog;
static int		ovl_rprog_built, ovl_rprog_ok, ovl_ru_color, ovl_ru_flow, ovl_ru_warp, ovl_ru_fogon, ovl_ru_ripple, ovl_ru_rtile, ovl_ru_spec, ovl_ru_eye,
				ovl_ru_tan, ovl_ru_bit, ovl_ru_nrmg, ovl_ru_lpos, ovl_ru_lcol, ovl_ru_ldir, ovl_ru_loff;

static void	OVL_Lights (void);
static float	*ovl_rtmp_n, *ovl_rtmp_t;		// the frames of the primitive being read (OVL_PrimFrames; freed by the next one and OVL_Clear)
static byte		*ovl_rtmp_bad;					// its triangles with area but no TEXCOORD_0 area (no relief)
// the relief programs (the multiplicative relief pass; the optional specular pass), built at the first draw that needs them
static glprog_t	ovl_fprog, ovl_sprog;
static int		ovl_fprog_built, ovl_fprog_ok, ovl_sprog_built, ovl_sprog_ok;
static int		ovl_fu_dbg, ovl_fu_fogon, ovl_fu_lpos, ovl_fu_lcol, ovl_fu_ldir, ovl_fu_loff, ovl_fu_mean, ovl_fu_k;
static int		ovl_su_fogon, ovl_su_lpos, ovl_su_lcol, ovl_su_ldir, ovl_su_loff, ovl_su_mean, ovl_su_spec, ovl_su_eye, ovl_su_rgh;
static cvar_t	*r_overlay_relief;		// 0 = draw no relief (the A/B switch); 1 (default)
static cvar_t	*r_overlay_reliefmax;	// the largest side of a relief normal map's upload (read at load; default 2048)
static cvar_t	*r_overlay_detail;		// 0 = draw no detail (the A/B switch: relief stays); 1 (default)
// the detail program (the relief program with the detail tiles), built at the first draw that needs it
static glprog_t	ovl_dprog;
static int		ovl_dprog_built, ovl_dprog_ok;
static int		ovl_du_dbg, ovl_du_fogon, ovl_du_lpos, ovl_du_lcol, ovl_du_ldir, ovl_du_loff, ovl_du_mean, ovl_du_dmean, ovl_du_dnmean, ovl_du_dtile,
				ovl_du_eye;
static char	ovl_err[320];
// a refusal (or NOT USED) is said at the first world frame after the load, not during it: CL_PrepRefresh and SCR_EndLoadingPlaque
// clear the notify lines (Con_ClearNotify) after the map has loaded, so a line printed during the load was only in the console, never on screen
static char	ovl_notice[480];
static cvar_t	*r_overlay_diag;	// development: 1 = hide the faces but draw no overlay surface (the holes are a mask of where it draws);
									// 2 = at load and at r_shot frames, what the copies of hidden faces differ in from their face (kpshotlights.log);
									// 5 (at load) = copies never draw from their face's lightmap page (their own overlay page)

static void Ovl_Copy (char *dst, const char *src, int size)
{
	strncpy (dst, src, size - 1);
	dst[size - 1] = 0;
}

static void Ovl_Cat (char *dst, const char *src, int size)
{
	int		n = (int)strlen (dst);

	if (n < size - 1)
		Ovl_Copy (dst + n, src, size - n);
}

/* ====================================================================================================================
 * SHA-256 (FIPS 180-4), written for this file
 * ==================================================================================================================== */

typedef struct
{
	unsigned	h[8];
	unsigned	len_lo, len_hi;
	byte		buf[64];
	int			n;
} sha256_t;

static const unsigned sha_k[64] =
{
	0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3,
	0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
	0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
	0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
	0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208,
	0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2
};

#define SHA_ROR(x, n)	(((x) >> (n)) | ((x) << (32 - (n))))

static void Sha_Block (sha256_t *c, const byte *p)
{
	unsigned	w[64], a, b, d, e, f, g, h, cc, t1, t2;
	int			i;

	for (i = 0; i < 16; i++)
		w[i] = ((unsigned)p[i * 4] << 24) | ((unsigned)p[i * 4 + 1] << 16) | ((unsigned)p[i * 4 + 2] << 8) | p[i * 4 + 3];
	for (i = 16; i < 64; i++)
	{
		unsigned	s0 = SHA_ROR (w[i - 15], 7) ^ SHA_ROR (w[i - 15], 18) ^ (w[i - 15] >> 3);
		unsigned	s1 = SHA_ROR (w[i - 2], 17) ^ SHA_ROR (w[i - 2], 19) ^ (w[i - 2] >> 10);

		w[i] = w[i - 16] + s0 + w[i - 7] + s1;
	}
	a = c->h[0]; b = c->h[1]; cc = c->h[2]; d = c->h[3]; e = c->h[4]; f = c->h[5]; g = c->h[6]; h = c->h[7];
	for (i = 0; i < 64; i++)
	{
		t1 = h + (SHA_ROR (e, 6) ^ SHA_ROR (e, 11) ^ SHA_ROR (e, 25)) + ((e & f) ^ (~e & g)) + sha_k[i] + w[i];
		t2 = (SHA_ROR (a, 2) ^ SHA_ROR (a, 13) ^ SHA_ROR (a, 22)) + ((a & b) ^ (a & cc) ^ (b & cc));
		h = g; g = f; f = e; e = d + t1; d = cc; cc = b; b = a; a = t1 + t2;
	}
	c->h[0] += a; c->h[1] += b; c->h[2] += cc; c->h[3] += d; c->h[4] += e; c->h[5] += f; c->h[6] += g; c->h[7] += h;
}

static void Sha_Init (sha256_t *c)
{
	static const unsigned	iv[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };

	memcpy (c->h, iv, sizeof(iv));
	c->len_lo = c->len_hi = 0;
	c->n = 0;
}

static void Sha_Update (sha256_t *c, const byte *p, size_t len)
{
	while (len--)
	{
		c->buf[c->n++] = *p++;
		if ((c->len_lo += 8) < 8)
			c->len_hi++;
		if (c->n == 64)
		{
			Sha_Block (c, c->buf);
			c->n = 0;
		}
	}
}

// lowercase hex into out[65]
static void Sha_Final (sha256_t *c, char *out)
{
	unsigned	lo = c->len_lo, hi = c->len_hi;
	byte		pad = 0x80, z = 0, len[8];
	int			i;

	Sha_Update (c, &pad, 1);
	while (c->n != 56)
		Sha_Update (c, &z, 1);
	for (i = 0; i < 4; i++)
	{
		len[i] = (byte)(hi >> (24 - i * 8));
		len[4 + i] = (byte)(lo >> (24 - i * 8));
	}
	Sha_Update (c, len, 8);
	for (i = 0; i < 8; i++)
		sprintf (out + i * 8, "%08x", c->h[i]);
	out[64] = 0;
}

/* ====================================================================================================================
 * extras: the JSON text of an extras value (cgltf has validated it), walked member by member
 * ==================================================================================================================== */

static const char *J_Ws (const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
		p++;
	return p;
}

static const char *J_SkipStr (const char *p)
{
	p++;
	while (*p && *p != '"')
	{
		if (*p == '\\' && p[1])
			p++;
		p++;
	}
	return *p == '"' ? p + 1 : NULL;
}

static const char *J_Skip (const char *p, int depth)
{
	if (depth > 32)
		return NULL;
	p = J_Ws (p);
	if (*p == '"')
		return J_SkipStr (p);
	if (*p == '{' || *p == '[')
	{
		char	close = *p == '{' ? '}' : ']';

		p = J_Ws (p + 1);
		if (*p == close)
			return p + 1;
		for (;;)
		{
			if (close == '}')
			{
				if (*p != '"' || !(p = J_SkipStr (p)))
					return NULL;
				p = J_Ws (p);
				if (*p != ':')
					return NULL;
				p++;
			}
			p = J_Skip (p, depth + 1);
			if (!p)
				return NULL;
			p = J_Ws (p);
			if (*p == ',')
			{
				p = J_Ws (p + 1);
				continue;
			}
			return *p == close ? p + 1 : NULL;
		}
	}
	if (!*p)
		return NULL;
	while (*p && *p != ',' && *p != '}' && *p != ']' && *p != ' ' && *p != '\t' && *p != '\n' && *p != '\r')
		p++;
	return p;
}

// a string value (v at its quote) into out; -1 when it is not a string or does not fit
static int J_Str (const char *v, char *out, int size)
{
	int		n = 0;

	if (!v || *v != '"')
		return -1;
	for (v++; *v && *v != '"'; v++)
	{
		char	c = *v;

		if (c == '\\' && v[1])
		{
			v++;
			c = *v == 'n' ? '\n' : *v == 't' ? '\t' : *v == 'r' ? '\r' : *v == 'u' ? '?' : *v;
			if (*v == 'u')
				v += 4;
		}
		if (n >= size - 1)
			return -1;
		out[n++] = c;
	}
	out[n] = 0;
	return n;
}

static int J_Int (const char *v, int *out)
{
	char	*end;
	double	d;

	if (!v || (*v != '-' && (*v < '0' || *v > '9')))
		return 0;
	d = strtod (v, &end);
	if (end == v || d != floor (d) || d < -1e9 || d > 1e9)
		return 0;
	*out = (int)d;
	return 1;
}

static int J_Num (const char *v, double *out)
{
	char	*end;
	double	d;

	if (!v || (*v != '-' && (*v < '0' || *v > '9')))
		return 0;
	d = strtod (v, &end);
	if (end == v || !(d > -1e9 && d < 1e9))
		return 0;
	*out = d;
	return 1;
}

static int J_Bool (const char *v, int *out)
{
	if (v && !strncmp (v, "true", 4))
		*out = 1;
	else if (v && !strncmp (v, "false", 5))
		*out = 0;
	else
		return 0;
	return 1;
}

// the next member of an object: *pos at '{' first; 0 at the end
static int J_Next (const char **pos, char *key, int ksize, const char **val)
{
	const char	*p = J_Ws (*pos);

	if (*p == '{' || *p == ',')
		p = J_Ws (p + 1);
	else
		return 0;
	if (*p != '"' || J_Str (p, key, ksize) < 0)
		return 0;
	p = J_Ws (J_SkipStr (p));
	if (*p != ':')
		return 0;
	*val = J_Ws (p + 1);
	p = J_Skip (*val, 0);
	if (!p)
		return 0;
	*pos = p;
	return 1;
}

// the next element of an array: *pos at '[' first; 0 at the end
static int J_Elem (const char **pos, const char **val)
{
	const char	*p = J_Ws (*pos);

	if (*p == '[' || *p == ',')
		p = J_Ws (p + 1);
	else
		return 0;
	if (*p == ']')
		return 0;
	*val = p;
	p = J_Skip (p, 0);
	if (!p)
		return 0;
	*pos = p;
	return 1;
}

// an array of exactly n numbers in lo..hi; 0 when it is anything else
static int J_Nums (const char *v, float *out, int n, double lo, double hi)
{
	const char	*pos = v, *e;
	double		d;
	int			k = 0;

	if (!v || *v != '[')
		return 0;
	while (J_Elem (&pos, &e))
	{
		if (k == n || !J_Num (e, &d) || d < lo || d > hi)
			return 0;
		out[k++] = (float)d;
	}
	return k == n;
}

// the value of extras.kingpin (an object), NULL when absent; *bad set when extras.kingpin is there but not an object
static const char *J_Kingpin (const cgltf_extras *ex, int *bad)
{
	const char	*pos, *val;
	char		key[64];

	*bad = 0;
	if (!ex || !ex->data)
		return NULL;
	pos = J_Ws (ex->data);
	if (*pos != '{')
		return NULL;
	while (J_Next (&pos, key, sizeof(key), &val))
		if (!strcmp (key, "kingpin"))
		{
			if (*val != '{')
			{
				*bad = 1;
				return NULL;
			}
			return val;
		}
	return NULL;
}

/* ====================================================================================================================
 * load
 * ==================================================================================================================== */

static int OVL_Refuse (const char *fmt, ...)
{
	va_list		ap;

	va_start (ap, fmt);
	_vsnprintf (ovl_err, sizeof(ovl_err) - 1, fmt, ap);
	va_end (ap);
	ovl_err[sizeof(ovl_err) - 1] = 0;
	return 0;
}

// the pending notice, now (PRINT_ALL: in normal play, not only with developer 1)
static void OVL_SayNotice (void)
{
	if (!ovl_notice[0])
		return;
	if (ri.Log_Printf)	// a warning, so it shows in the notify lines (console.c shows info there only for the game)
		ri.Log_Printf (R_LOG_AREA, LL_WARN, "%s", ovl_notice);
	else
		ri.Con_Printf (PRINT_ALL, "%s", ovl_notice);
	ovl_notice[0] = 0;
}

// one line, said by OVL_Frame at the first world frame after the load (a notice of an earlier load that never drew is said first)
static void OVL_Notice (const char *fmt, ...)
{
	va_list		ap;

	OVL_SayNotice ();
	va_start (ap, fmt);
	_vsnprintf (ovl_notice, sizeof(ovl_notice) - 2, fmt, ap);
	va_end (ap);
	ovl_notice[sizeof(ovl_notice) - 2] = 0;
	if (!strchr (ovl_notice, '\n'))
		strcat (ovl_notice, "\n");
}

// a game path from a file name in the overlay: no "..", no drive, no absolute path, no backslash
static int OVL_SafePath (const char *p)
{
	if (!p || !*p || *p == '/' || strchr (p, '\\') || strchr (p, ':') || strstr (p, "..") || strlen (p) >= MAX_QPATH)
		return 0;
	return 1;
}

static cgltf_result OVL_FsRead (const struct cgltf_memory_options *m, const struct cgltf_file_options *f, const char *path, cgltf_size *size, void **data)
{
	void	*buf = NULL;
	int		n;

	(void)m; (void)f;
	if (!OVL_SafePath (path))
		return cgltf_result_io_error;
	n = ri.FS_LoadFile ((char *)path, &buf);
	if (n <= 0 || !buf)
	{
		if (buf)
			ri.FS_FreeFile (buf);
		return cgltf_result_file_not_found;
	}
	if (*size && (cgltf_size)n < *size)
	{
		ri.FS_FreeFile (buf);
		return cgltf_result_data_too_short;
	}
	*size = (cgltf_size)n;
	*data = buf;
	return cgltf_result_success;
}

static void OVL_FsRelease (const struct cgltf_memory_options *m, const struct cgltf_file_options *f, void *data, cgltf_size size)
{
	(void)m; (void)f; (void)size;
	if (data)
		ri.FS_FreeFile (data);
}

static void OVL_FreeParse (void)
{
	if (ovl.data)
		cgltf_free (ovl.data);
	ovl.data = NULL;
	if (ovl.glb)
		ri.FS_FreeFile (ovl.glb);
	ovl.glb = NULL;
}

// everything the overlay holds (the model's surface array is freed with the model: OVL_FreeModel)
static void OVL_Clear (void)
{
	int		i;

	OVL_FreeParse ();
	free (ovl.tris);
	free (ovl.pieces);
	free (ovl.mats);
	for (i = 0; i < ovl.nlm; i++)
		free (ovl.lm[i].rgb);
	free (ovl.hide);
	free (ovl.hideset);
	free (ovl.refs);
	free (ovl.texinfos);
	free (ovl.planes);
	free (ovl.polys);
	free (ovl.samples);
	free (ovl.wmats);
	free (ovl.info);
	free (ovl.leafs);
	free (ovl.leafframe);
	free (ovl.leafbits);
	free (ovl.facehost);
	free (ovl.hostnext);
	free (ovl.wl);
	free (ovl.wframe);
	free (ovl.wlist);
	free (ovl.akey);
	free (ovl.asorted);
	free (ovl.rmaps);
	free (ovl.dcols);
	free (ovl.rvert);
	free (ovl.rfirst);
	free (ovl.rq);
	free (ovl.eq);
	free (ovl.rkeys);
	free (ovl_rtmp_n);
	free (ovl_rtmp_t);
	free (ovl_rtmp_bad);
	ovl_rtmp_n = ovl_rtmp_t = NULL;
	ovl_rtmp_bad = NULL;
	GLB_Free (&ovl.rvbo);
	GLB_Free (&ovl.ribo);
	{
		msurface_t	*arr = ovl.surfarray;		// owned by the model that uses it (OVL_FreeModel)

		memset (&ovl, 0, sizeof(ovl));
		ovl.surfarray = arr;
	}
}

// a Radiance .hdr lightmap: the values are raw 1999 lightmap bytes (255 = the byte 255); above 255 is baked HDR light
static int OVL_LoadLightmap (const char *path)
{
	int				i, len, w, h, c;
	void			*buf = NULL;
	float			*px;
	ovl_lmfile_t	*f;

	for (i = 0; i < ovl.nlm; i++)
		if (!strcmp (ovl.lm[i].path, path))
			return i;
	if (ovl.nlm == OVL_MAXPAGES * 4)
		return OVL_Refuse ("more than %d lightmap files", OVL_MAXPAGES * 4), -1;
	if (!OVL_SafePath (path))
		return OVL_Refuse ("lightmap \"%s\" is not a game path", path), -1;
	len = strlen (path);
	if (len < 5 || Q_stricmp (path + len - 4, ".hdr"))
		return OVL_Refuse ("lightmap %s is not a Radiance .hdr", path), -1;
	len = ri.FS_LoadFile ((char *)path, &buf);
	if (len <= 0 || !buf)
	{
		if (buf)
			ri.FS_FreeFile (buf);
		return OVL_Refuse ("lightmap %s not found", path), -1;
	}
	px = stbi_loadf_from_memory ((const stbi_uc *)buf, len, &w, &h, &c, 3);
	ri.FS_FreeFile (buf);
	if (!px)
		return OVL_Refuse ("lightmap %s does not decode as a Radiance .hdr (%s)", path, stbi_failure_reason ()), -1;
	if (w < 1 || h < 1 || w > OVL_LM_MAXDIM || h > OVL_LM_MAXDIM)
	{
		stbi_image_free (px);
		return OVL_Refuse ("lightmap %s is %d x %d (at most %d x %d)", path, w, h, OVL_LM_MAXDIM, OVL_LM_MAXDIM), -1;
	}
	f = &ovl.lm[ovl.nlm];
	f->rgb = (byte *)R_Malloc ((size_t)w * h * 3, "OVL_LoadLightmap");
	for (i = 0; i < w * h * 3; i++)
	{
		const float	*c = px + i / 3 * 3;
		float		v = px[i], mx = max (max (c[0], c[1]), c[2]), half = 0;

		// The value is the file's mantissa x 2^(exponent - 136). stb_image (v2.34, like Radiance's own reader) decodes the centre of the
		// mantissa step, (m + 0.5) x 2^(e - 136); the half step is taken off again: the 1999 bytes written by kp_overlay.py come back exactly.
		// The step follows from the largest channel, whose mantissa is 128..255 in a normalised RGBE pixel: 2^(floor (log2 max) - 7).
		if (mx > 0)
		{
			int		e;

			(void)frexp (mx, &e);
			half = 0.5f * (float)ldexp (1.0, e - 8);
			v -= half;
		}
		if (!(v >= 0) || v >= 255.5f)
		{
			int		k = i / 3;

			stbi_image_free (px);
			free (f->rgb);
			f->rgb = NULL;
			return OVL_Refuse ("lightmap %s: value %g at texel (%d, %d) is above 255: baked HDR light needs float lightmap pages (not built yet)",
				path, v, k % w, k / w), -1;
		}
		f->rgb[i] = (byte)(int)(v + 0.5f);
	}
	stbi_image_free (px);
	Ovl_Copy (f->path, path, sizeof(f->path));
	f->w = w;
	f->h = h;
	return ovl.nlm++;
}

// the page of a tuple of slot files (a page = a distinct tuple)
static int OVL_Page (const int file[4], int white)
{
	int		i, k;

	for (i = 0; i < ovl.npages; i++)
	{
		if (ovl.pages[i].white != white)
			continue;
		for (k = 0; k < 4 && ovl.pages[i].file[k] == file[k]; k++)
			;
		if (k == 4)
			return i;
	}
	if (ovl.npages == OVL_MAXPAGES)
		return OVL_Refuse ("more than %d lightmap pages", OVL_MAXPAGES), -1;
	for (k = 1; k < 4; k++)
		if (file[k] >= 0 && (ovl.lm[file[k]].w != ovl.lm[file[0]].w || ovl.lm[file[k]].h != ovl.lm[file[0]].h))
			return OVL_Refuse ("lightmap %s is %d x %d, its slot 0 file %s is %d x %d", ovl.lm[file[k]].path, ovl.lm[file[k]].w, ovl.lm[file[k]].h,
				ovl.lm[file[0]].path, ovl.lm[file[0]].w, ovl.lm[file[0]].h), -1;
	memcpy (ovl.pages[ovl.npages].file, file, sizeof(ovl.pages[0].file));
	ovl.pages[ovl.npages].white = white;
	ovl.pages[ovl.npages].w = white ? 1 : ovl.lm[file[0]].w;
	ovl.pages[ovl.npages].h = white ? 1 : ovl.lm[file[0]].h;
	return ovl.npages++;
}

// a piece with a water material (extras.kingpin.water) on one of its primitives: it may hide water and translucent faces
static int OVL_NodeWater (const cgltf_node *node)
{
	cgltf_size	i;

	for (i = 0; node->mesh && i < node->mesh->primitives_count; i++)
	{
		const cgltf_material	*m = node->mesh->primitives[i].material;

		if (m && ovl.mats[m - ovl.data->materials].water)
			return 1;
	}
	return 0;
}

// a piece's extras.kingpin
static int OVL_PieceKeys (const cgltf_node *node, ovl_piece_t *pc, const byte *bsp, int *hidecap)
{
	const dheader_t	*hdr = (const dheader_t *)bsp;
	const dface_t	*faces = (const dface_t *)(bsp + LittleLong (hdr->lumps[LUMP_FACES].fileofs));
	const texinfo_t	*tinfo = (const texinfo_t *)(bsp + LittleLong (hdr->lumps[LUMP_TEXINFO].fileofs));
	int				ntinfo = LittleLong (hdr->lumps[LUMP_TEXINFO].filelen) / (int)sizeof(texinfo_t);
	const dmodel_t	*models = (const dmodel_t *)(bsp + LittleLong (hdr->lumps[LUMP_MODELS].fileofs));
	int				first0 = LittleLong (models[0].firstface), num0 = LittleLong (models[0].numfaces);
	const char		*kp, *pos, *val;
	char			key[64], lmpath[MAX_QPATH] = "";
	int				bad, file[4] = { -1, -1, -1, -1 }, nslots = 0, have_styles = 0, k;

	pc->styles[0] = 0;
	pc->styles[1] = pc->styles[2] = pc->styles[3] = 255;
	pc->nstyles = 1;
	pc->firsthide = ovl.nhide;
	kp = J_Kingpin (&node->extras, &bad);
	if (bad)
		return OVL_Refuse ("piece '%s': extras.kingpin is not an object", pc->name);
	if (kp)
	{
		pos = kp;
		while (J_Next (&pos, key, sizeof(key), &val))
		{
			if (!strcmp (key, "hide_faces"))
			{
				const char	*ap = val, *ev;

				if (*val != '[')
					return OVL_Refuse ("piece '%s': hide_faces is not an array", pc->name);
				while (J_Elem (&ap, &ev))
				{
					int		id;

					if (!J_Int (ev, &id))
						return OVL_Refuse ("piece '%s': hide_faces holds a value that is not an integer", pc->name);
					if (id < 0 || id >= ovl.bspfaces)
						return OVL_Refuse ("piece '%s': hide_faces: face %d is out of range (0..%d)", pc->name, id, ovl.bspfaces - 1);
					if (id < first0 || id >= first0 + num0)
						return OVL_Refuse ("piece '%s': hide_faces: face %d belongs to an inline model (doors, lifts: not in this version)", pc->name, id);
					k = LittleShort (faces[id].texinfo);
					if (k >= 0 && k < ntinfo && (LittleLong (tinfo[k].flags) & SURF_SKY))
						return OVL_Refuse ("piece '%s': hide_faces: face %d is sky (sky faces cannot be hidden)", pc->name, id);
					// water and translucent faces (warp, trans33, trans66) keep their 1999 pass unless a water piece replaces them
					if (k >= 0 && k < ntinfo && (LittleLong (tinfo[k].flags) & (SURF_WARP | SURF_TRANS33 | SURF_TRANS66)))
					{
						if (!OVL_NodeWater (node))
							return OVL_Refuse ("piece '%s': hide_faces: face %d is water or translucent (only a piece with a water material may hide it)", pc->name, id);
						ovl.nwaterhide++;
					}
					if (ovl.nhide == *hidecap)
					{
						*hidecap = *hidecap ? *hidecap * 2 : 1024;
						ovl.hide = (int *)R_Realloc (ovl.hide, *hidecap * sizeof(int), "OVL_PieceKeys");
					}
					ovl.hide[ovl.nhide++] = id;
				}
			}
			else if (!strcmp (key, "lightmap"))
			{
				if (J_Str (val, lmpath, sizeof(lmpath)) < 0)
					return OVL_Refuse ("piece '%s': lightmap is not a string (or too long)", pc->name);
			}
			else if (!strcmp (key, "lightmap_styles"))
			{
				const char	*ap = val, *ev;

				if (*val != '[')
					return OVL_Refuse ("piece '%s': lightmap_styles is not an array", pc->name);
				have_styles = 1;
				while (J_Elem (&ap, &ev))
				{
					const char	*op = ev, *ov;
					char		k2[32], path[MAX_QPATH] = "";
					int			style = -1, j;

					if (*ev != '{')
						return OVL_Refuse ("piece '%s': lightmap_styles holds a value that is not an object", pc->name);
					if (nslots == 4)
						return OVL_Refuse ("piece '%s': more than 4 lightmap_styles", pc->name);
					while (J_Next (&op, k2, sizeof(k2), &ov))
					{
						if (!strcmp (k2, "style"))
						{
							if (!J_Int (ov, &style) || style < 0 || style > 254)
								return OVL_Refuse ("piece '%s': lightmap_styles: style is not an integer 0..254", pc->name);
						}
						else if (!strcmp (k2, "path"))
						{
							if (J_Str (ov, path, sizeof(path)) < 0)
								return OVL_Refuse ("piece '%s': lightmap_styles: path is not a string", pc->name);
						}
						else
							return OVL_Refuse ("piece '%s': lightmap_styles: unknown key %s", pc->name, k2);
					}
					if (style < 0 || !path[0])
						return OVL_Refuse ("piece '%s': lightmap_styles: an entry without style or path", pc->name);
					for (j = 0; j < nslots; j++)
						if (pc->styles[j] == style)
							return OVL_Refuse ("piece '%s': lightmap_styles: style %d twice", pc->name, style);
					file[nslots] = OVL_LoadLightmap (path);
					if (file[nslots] < 0)
						return 0;
					pc->styles[nslots++] = (byte)style;
				}
			}
			else if (!strcmp (key, "free"))
			{
				int		b;

				if (!J_Bool (val, &b))
					return OVL_Refuse ("piece '%s': free is not a boolean", pc->name);
			}
			else if (!strcmp (key, "bmodel"))
				return OVL_Refuse ("piece '%s': bmodel (pieces on doors and lifts) is not supported in this version", pc->name);
			else
				return OVL_Refuse ("piece '%s': unknown key extras.kingpin.%s", pc->name, key);
		}
	}
	pc->numhide = ovl.nhide - pc->firsthide;
	if (have_styles)
	{
		if (!nslots)
			return OVL_Refuse ("piece '%s': lightmap_styles is empty", pc->name);
		if (!lmpath[0])
			return OVL_Refuse ("piece '%s': lightmap_styles without lightmap", pc->name);
		if (strcmp (lmpath, ovl.lm[file[0]].path))
			return OVL_Refuse ("piece '%s': lightmap_styles[0].path is not the lightmap (%s)", pc->name, lmpath);
		pc->nstyles = nslots;
	}
	else if (lmpath[0])
	{
		file[0] = OVL_LoadLightmap (lmpath);
		if (file[0] < 0)
			return 0;
	}
	pc->lit = lmpath[0] != 0;
	pc->page = OVL_Page (file, !pc->lit);
	return pc->page >= 0;
}

// a linear colour factor in display space; 0 and 1 stay exact (a white factor leaves the texels untouched)
static float OVL_Srgb (float x)
{
	return x >= 1 ? 1 : x <= 0 ? 0 : Mod_LinearToSrgb (x);
}

// the materials: extras.kingpin.texture and unlit, alphaMode, the colour image and factor (base colour, or emission for an emissive unlit one)
static int OVL_Materials (void)
{
	cgltf_data	*d = ovl.data;
	cgltf_size	i;

	ovl.nmats = (int)d->materials_count;
	ovl.mats = (ovl_mat_t *)R_Calloc (d->materials_count + 1, sizeof(ovl_mat_t), "OVL_Materials");
	for (i = 0; i < d->materials_count; i++)
	{
		const cgltf_material	*m = &d->materials[i];
		ovl_mat_t				*om = &ovl.mats[i];
		const char				*kp, *pos, *val, *nm = m->name ? m->name : "(unnamed)";
		char					key[64];
		int						bad;

		const float				*bf = m->pbr_metallic_roughness.base_color_factor;	// cgltf: 1, 1, 1, 1 when the file has none
		const cgltf_texture_view	*tv = &m->pbr_metallic_roughness.base_color_texture;
		float					e[3], em = 0, strength = m->has_emissive_strength ? m->emissive_strength.emissive_strength : 1;
		int						kp_unlit = 0, k, has_spec = 0, has_ripple = 0, has_relief = 0;

		om->image = -1;
		om->nimg = -1;
		om->rimg = -1;
		om->rmap = -1;
		om->dimg = om->dnimg = om->dcol = om->dnrm = -1;
		om->dtile[0] = om->dtile[1] = 1;
		om->dstr[0] = om->dstr[1] = 1;
		om->dfade[0] = 96;			// estimated defaults: full detail to 96 units, none from 256 (the mips have taken most of it by then)
		om->dfade[1] = 256;
		om->dnscale = 1;
		om->rk = 0.6f;				// estimated default (direct share near a lamp ~0.85 x the encode's slope ~0.5 to 0.7)
		om->spec[0] = om->spec[1] = om->spec[2] = 1;
		om->tiling[0] = 1;
		om->tiling[1] = 1.7f;		// chosen as a second repeat that shares no short period with the first
		kp = J_Kingpin (&m->extras, &bad);
		if (bad)
			return OVL_Refuse ("material '%s': extras.kingpin is not an object", nm);
		pos = kp;
		while (kp && J_Next (&pos, key, sizeof(key), &val))
		{
			if (!strcmp (key, "texture"))
			{
				if (J_Str (val, om->texture, sizeof(om->texture) - 16) <= 0 || !OVL_SafePath (om->texture))
					return OVL_Refuse ("material '%s': texture is not a texture name", nm);
			}
			else if (!strcmp (key, "unlit"))
			{
				if (!J_Bool (val, &kp_unlit))
					return OVL_Refuse ("material '%s': unlit is not a boolean", nm);
			}
			else if (!strcmp (key, "water"))
			{
				// true, or {"flow": texels per second, "warp": boolean}
				if (*val == '{')
				{
					const char	*wp = val, *wv;
					char		wk[32];
					double		d;

					while (J_Next (&wp, wk, sizeof(wk), &wv))
					{
						if (!strcmp (wk, "flow"))
						{
							if (!J_Num (wv, &d) || d < -4096 || d > 4096)
								return OVL_Refuse ("material '%s': water.flow is not a number -4096..4096 (texels per second)", nm);
							om->flow = (float)d;
							om->has_flow = 1;
						}
						else if (!strcmp (wk, "warp"))
						{
							if (!J_Bool (wv, &om->warp))
								return OVL_Refuse ("material '%s': water.warp is not a boolean", nm);
						}
						else if (!strcmp (wk, "specular"))
						{
							// a number or [r, g, b], 0..10000: 2^EV x light tint of the bake's page encode
							if (J_Num (wv, &d) && d >= 0 && d <= 10000)
								om->spec[0] = om->spec[1] = om->spec[2] = (float)d;
							else if (!J_Nums (wv, om->spec, 3, 0, 10000))
								return OVL_Refuse ("material '%s': water.specular is not a number or [r, g, b] 0..10000", nm);
							has_spec = 1;
						}
						else if (!strcmp (wk, "ripple"))
						{
							// {"scroll": [[u, v], [u, v]] TEXCOORD_0 units per second, "tiling": [a, b]}
							const char	*rp = wv, *rv;
							char		rk[32];

							if (*wv != '{')
								return OVL_Refuse ("material '%s': water.ripple is not an object {scroll, tiling}", nm);
							while (J_Next (&rp, rk, sizeof(rk), &rv))
							{
								if (!strcmp (rk, "scroll"))
								{
									const char	*sp = rv, *sv;
									int			nl = 0, ok = *rv == '[';

									while (ok && J_Elem (&sp, &sv))
									{
										if (nl == 2 || !J_Nums (sv, om->scroll[nl], 2, -64, 64))
											ok = 0;
										nl++;
									}
									if (!ok || nl != 2)
										return OVL_Refuse ("material '%s': water.ripple.scroll is not [[u, v], [u, v]] (TEXCOORD_0 units per second, -64..64)", nm);
									om->has_scroll = 1;
								}
								else if (!strcmp (rk, "tiling"))
								{
									if (!J_Nums (rv, om->tiling, 2, 0.001, 1024))
										return OVL_Refuse ("material '%s': water.ripple.tiling is not [a, b] (repeats per TEXCOORD_0 unit, 0.001..1024)", nm);
								}
								else
									return OVL_Refuse ("material '%s': unknown key extras.kingpin.water.ripple.%s", nm, rk);
							}
							has_ripple = 1;
						}
						else
							return OVL_Refuse ("material '%s': unknown key extras.kingpin.water.%s", nm, wk);
					}
					om->water = 1;
				}
				else if (!J_Bool (val, &om->water))
					return OVL_Refuse ("material '%s': water is not true or an object {flow, warp}", nm);
			}
			else if (!strcmp (key, "relief"))
			{
				// {"direct": 0..4, "specular": number or [r, g, b] 0..10000}
				const char	*rp = val, *rv;
				char		rk[32];
				double		d;

				if (*val != '{')
					return OVL_Refuse ("material '%s': relief is not an object {direct, specular}", nm);
				while (J_Next (&rp, rk, sizeof(rk), &rv))
				{
					if (!strcmp (rk, "direct"))
					{
						if (!J_Num (rv, &d) || d < 0 || d > 4)
							return OVL_Refuse ("material '%s': relief.direct is not a number 0..4 (the share of the lightmap that is the lamps' direct light)", nm);
						om->rk = (float)d;
					}
					else if (!strcmp (rk, "specular"))
					{
						if (J_Num (rv, &d) && d >= 0 && d <= 10000)
							om->rspec[0] = om->rspec[1] = om->rspec[2] = (float)d;
						else if (!J_Nums (rv, om->rspec, 3, 0, 10000))
							return OVL_Refuse ("material '%s': relief.specular is not a number or [r, g, b] 0..10000", nm);
						om->has_rspec = om->rspec[0] > 0 || om->rspec[1] > 0 || om->rspec[2] > 0;
					}
					else
						return OVL_Refuse ("material '%s': unknown key extras.kingpin.relief.%s", nm, rk);
				}
				has_relief = 1;
			}
			else if (!strcmp (key, "detail"))
			{
				// {"texture": {"index": n}, "normal": {"index": n, "scale": s}, "tiling": a | [a, b], "strength": s | [colour, normal],
				// "fade": [start, end]}; at least one of texture and normal
				const char	*dp = val, *dv;
				char		dk[32];
				double		dd;

				if (*val != '{')
					return OVL_Refuse ("material '%s': detail is not an object {texture, normal, tiling, strength, fade}", nm);
				while (J_Next (&dp, dk, sizeof(dk), &dv))
				{
					if (!strcmp (dk, "texture") || !strcmp (dk, "normal"))
					{
						// a glTF textureInfo: {"index": n} (+ "scale" on the normal), the texture of the file's textures array
						const char	*tp = dv, *tv;
						char		tk[16];
						int			ti = -1, isn = dk[0] == 'n';

						if (*dv != '{')
							return OVL_Refuse ("material '%s': detail.%s is not an object {\"index\": n%s} (a glTF textureInfo)", nm, dk, isn ? ", \"scale\": s" : "");
						while (J_Next (&tp, tk, sizeof(tk), &tv))
						{
							if (!strcmp (tk, "index"))
							{
								if (!J_Int (tv, &ti) || ti < 0 || ti >= (int)d->textures_count)
									return OVL_Refuse ("material '%s': detail.%s.index is not a texture of the file (0..%d)", nm, dk, (int)d->textures_count - 1);
							}
							else if (isn && !strcmp (tk, "scale"))
							{
								if (!J_Num (tv, &dd) || dd < 0 || dd > 10)
									return OVL_Refuse ("material '%s': detail.normal.scale is not a number 0..10", nm);
								om->dnscale = (float)dd;
							}
							else
								return OVL_Refuse ("material '%s': unknown key extras.kingpin.detail.%s.%s", nm, dk, tk);
						}
						if (ti < 0)
							return OVL_Refuse ("material '%s': detail.%s has no index", nm, dk);
						if (!d->textures[ti].image)
							return OVL_Refuse ("material '%s': detail.%s: texture %d has no image", nm, dk, ti);
						if (isn)
							om->dnimg = (int)(d->textures[ti].image - d->images);
						else
							om->dimg = (int)(d->textures[ti].image - d->images);
					}
					else if (!strcmp (dk, "tiling"))
					{
						if (J_Num (dv, &dd) && dd >= 0.01 && dd <= 4096)
							om->dtile[0] = om->dtile[1] = (float)dd;
						else if (!J_Nums (dv, om->dtile, 2, 0.01, 4096))
							return OVL_Refuse ("material '%s': detail.tiling is not a number or [s, t] 0.01..4096 (repeats per TEXCOORD_0 unit)", nm);
					}
					else if (!strcmp (dk, "strength"))
					{
						if (J_Num (dv, &dd) && dd >= 0 && dd <= 4)
							om->dstr[0] = om->dstr[1] = (float)dd;
						else if (!J_Nums (dv, om->dstr, 2, 0, 4))
							return OVL_Refuse ("material '%s': detail.strength is not a number or [colour, normal] 0..4", nm);
					}
					else if (!strcmp (dk, "fade"))
					{
						if (!J_Nums (dv, om->dfade, 2, 0, 65536) || !(om->dfade[0] < om->dfade[1]))
							return OVL_Refuse ("material '%s': detail.fade is not [start, end] with 0 <= start < end <= 65536 (game units from the eye)", nm);
					}
					else
						return OVL_Refuse ("material '%s': unknown key extras.kingpin.detail.%s", nm, dk);
				}
				if (om->dimg < 0 && om->dnimg < 0)
					return OVL_Refuse ("material '%s': detail needs a texture or a normal (or both)", nm);
				om->detail = 1;
			}
			else
				return OVL_Refuse ("material '%s': unknown key extras.kingpin.%s", nm, key);
		}
		// BLEND only on water materials: they are drawn in the translucent pass with the piece's lightmap; any other translucent
		// overlay surface would need a lit translucent path of its own (not built), so it is still refused
		if (m->alpha_mode == cgltf_alpha_mode_blend && !om->water)
			return OVL_Refuse ("material '%s': alphaMode BLEND is not supported on an overlay (opaque or MASK; BLEND only with extras.kingpin.water)", nm);
		if (om->water && m->alpha_mode != cgltf_alpha_mode_blend)
			return OVL_Refuse ("material '%s': extras.kingpin.water needs alphaMode BLEND (its opacity is the baseColorFactor alpha)", nm);
		om->alpha = m->alpha_mode == cgltf_alpha_mode_mask ? RMW_ALPHA_MASK : RMW_ALPHA_OPAQUE;
		om->cutoff = m->alpha_cutoff;
		for (k = 0; k < 4; k++)
			if (!(bf[k] >= 0 && bf[k] <= 1))
				return OVL_Refuse ("material '%s': baseColorFactor[%d] = %g is outside 0..1", nm, k, bf[k]);
		if (!(strength >= 0 && strength < 1e6))
			return OVL_Refuse ("material '%s': emissiveStrength %g is not a number >= 0", nm, strength);
		for (k = 0; k < 3; k++)
		{
			if (!(m->emissive_factor[k] >= 0 && m->emissive_factor[k] <= 1))
				return OVL_Refuse ("material '%s': emissiveFactor[%d] = %g is outside 0..1", nm, k, m->emissive_factor[k]);
			e[k] = m->emissive_factor[k] * strength;
			em = max (em, e[k]);
		}
		// unlit: extras.kingpin.unlit, or an emission that reaches 1 (glTF 2.0 3.9.3 + KHR_materials_emissive_strength: emissiveFactor x strength):
		// the surface is a light source, brighter than any light it could receive, so it is drawn with no lightmap at full intensity (the 1 x 1
		// white page) in its emissive colour, scaled so its largest channel is 1 (the hue kept; the engine has no HDR colour). An assumed rule.
		// A weaker emission is not drawn in this version (the world shader has no emission term): listed as not applied.
		om->unlit = kp_unlit || em >= 1;
		if (em > 0 && !om->unlit && !strstr (ovl.ignored, "emission"))
			Ovl_Cat (ovl.ignored, ovl.ignored[0] ? ", emission below 1" : "emission below 1", sizeof(ovl.ignored));
		if (om->unlit && em > 0)
		{
			tv = &m->emissive_texture;
			om->emissive = 1;
			for (k = 0; k < 3; k++)
			{
				om->mul[k] = OVL_Srgb (e[k] / max (em, 1.0f));
				om->glow[k] = om->mul[k] * em;
			}
			om->mul[3] = 1;
			if (om->alpha == RMW_ALPHA_MASK)
				return OVL_Refuse ("material '%s': alphaMode MASK on an emissive material is not supported (the colour is the emission)", nm);
		}
		else
		{
			// the base colour factor (glTF 2.0 3.9.2: it multiplies the texture, or is the colour alone): linear, the engine's texels are
			// display space, so it is sRGB-encoded first (as gl_model.c does for model materials); alpha stays linear
			for (k = 0; k < 3; k++)
				om->mul[k] = OVL_Srgb (bf[k]);
			om->mul[3] = bf[3];
		}
		if (om->water)
		{
			// the factor's alpha is the water's opacity, applied at the draw (a game texture's image is shared and is never multiplied)
			if (om->unlit)
				return OVL_Refuse ("material '%s': water is lit by the piece's lightmap; it cannot be unlit or emissive", nm);
			om->opacity = bf[3];
			om->mul[3] = 1;
			// a normalTexture makes it rippled water (lamp highlights, Fresnel opacity); on other materials it is not read (unchanged)
			if (m->normal_texture.texture)
			{
				const cgltf_texture_view	*nv = &m->normal_texture;

				if (!nv->texture->image)
					return OVL_Refuse ("material '%s': normalTexture has no image", nm);
				if (nv->texcoord != 0)
					return OVL_Refuse ("material '%s': the normal texture uses TEXCOORD_%d (it must use TEXCOORD_0)", nm, nv->texcoord);
				if (nv->has_transform)
					return OVL_Refuse ("material '%s': KHR_texture_transform on a water normalTexture is not supported (use extras.kingpin.water.ripple.tiling)", nm);
				if (!(nv->scale >= 0 && nv->scale <= 100))
					return OVL_Refuse ("material '%s': normalTexture.scale %g is not 0..100", nm, nv->scale);
				if (!(m->pbr_metallic_roughness.roughness_factor >= 0 && m->pbr_metallic_roughness.roughness_factor <= 1))
					return OVL_Refuse ("material '%s': roughnessFactor %g is outside 0..1", nm, m->pbr_metallic_roughness.roughness_factor);
				om->ripple = 1;
				om->nimg = (int)(nv->texture->image - d->images);
				om->nscale = nv->scale;
				om->rough = m->pbr_metallic_roughness.roughness_factor;
				if (m->pbr_metallic_roughness.metallic_roughness_texture.texture && !strstr (ovl.ignored, "metallicRoughnessTexture"))
					Ovl_Cat (ovl.ignored, ovl.ignored[0] ? ", metallicRoughnessTexture on water" : "metallicRoughnessTexture on water", sizeof(ovl.ignored));
			}
			else if (has_spec || has_ripple)
				return OVL_Refuse ("material '%s': water.%s needs a normalTexture on the material (the highlights are drawn on its ripples)", nm,
					has_spec ? "specular" : "ripple");
		}
		// a normalTexture on an opaque or MASK lit material draws relief: the lightmap redistributed by the overlay's lamps
		if (!om->water && m->normal_texture.texture)
		{
			const cgltf_texture_view	*nv = &m->normal_texture;

			if (om->unlit)
			{
				if (!strstr (ovl.ignored, "normal map on an unlit"))
					Ovl_Cat (ovl.ignored, ovl.ignored[0] ? ", normal map on an unlit material" : "normal map on an unlit material", sizeof(ovl.ignored));
			}
			else
			{
				if (!nv->texture->image)
					return OVL_Refuse ("material '%s': normalTexture has no image", nm);
				if (nv->texcoord != 0)
					return OVL_Refuse ("material '%s': the normal texture uses TEXCOORD_%d (it must use TEXCOORD_0, the base colour's)", nm, nv->texcoord);
				if (nv->has_transform)
					return OVL_Refuse ("material '%s': KHR_texture_transform on a normalTexture is not supported (put the tiling into TEXCOORD_0, as for the base colour)", nm);
				if (!(nv->scale >= 0 && nv->scale <= 10))
					return OVL_Refuse ("material '%s': normalTexture.scale %g is not 0..10", nm, nv->scale);
				if (!(m->pbr_metallic_roughness.roughness_factor >= 0 && m->pbr_metallic_roughness.roughness_factor <= 1))
					return OVL_Refuse ("material '%s': roughnessFactor %g is outside 0..1", nm, m->pbr_metallic_roughness.roughness_factor);
				om->relief = 1;
				om->rnorm = 1;
				om->rimg = (int)(nv->texture->image - d->images);
				om->rscale = nv->scale;
				om->rrough = m->pbr_metallic_roughness.roughness_factor;
				if ((m->pbr_metallic_roughness.metallic_roughness_texture.texture || m->occlusion_texture.texture)
					&& !strstr (ovl.ignored, "metallicRoughnessTexture and occlusionTexture on relief"))
					Ovl_Cat (ovl.ignored, ovl.ignored[0] ? ", metallicRoughnessTexture and occlusionTexture on relief materials"
						: "metallicRoughnessTexture and occlusionTexture on relief materials", sizeof(ovl.ignored));
			}
		}
		// detail is drawn in the relief pass, which multiplies the lit frame: lit opaque or MASK materials only
		if (om->detail && (om->water || om->unlit))
			return OVL_Refuse ("material '%s': extras.kingpin.detail is for lit opaque or MASK materials (not water, not unlit or emissive)", nm);
		if (has_relief && !om->relief && !om->detail)
			return OVL_Refuse ("material '%s': extras.kingpin.relief needs a normalTexture on the material (an opaque or MASK lit material, not water)", nm);
		if (has_relief && !om->rnorm && om->dnimg < 0)
			return OVL_Refuse ("material '%s': extras.kingpin.relief needs a normalTexture or a detail.normal on the material", nm);
		if (om->detail)
		{
			om->relief = 1;			// in the relief pass (with the flat map when it has no normalTexture of its own)
			if (om->dimg < 0)
				om->dstr[0] = 0;	// no colour tile: the factor is exactly 1
			if (om->dnimg < 0)
				om->dstr[1] = 0;
			if (!om->rnorm)
				om->rrough = m->pbr_metallic_roughness.roughness_factor;
		}
		if (tv->texture && tv->texture->image)
		{
			if (tv->texcoord != 0)
				return OVL_Refuse ("material '%s': the %s texture uses TEXCOORD_%d (it must use TEXCOORD_0)", nm,
					tv == &m->emissive_texture ? "emissive" : "base colour", tv->texcoord);
			om->image = (int)(tv->texture->image - d->images);
			if (!om->texture[0] && tv->has_transform)
				Ovl_Cat (ovl.ignored, ovl.ignored[0] ? ", KHR_texture_transform" : "KHR_texture_transform", sizeof(ovl.ignored));
		}
		if (om->texture[0] && (om->mul[0] != 1 || om->mul[1] != 1 || om->mul[2] != 1 || om->mul[3] != 1))
			return OVL_Refuse ("material '%s': a %s other than white with extras.kingpin.texture (the game texture is drawn as it is; "
				"tint it in a texture of its own)", nm, om->unlit && em > 0 ? "emissive colour" : "baseColorFactor");
		if (om->unlit && ovl.whitepage < 0)
		{
			static const int	none[4] = { -1, -1, -1, -1 };

			ovl.whitepage = OVL_Page (none, 1);
			if (ovl.whitepage < 0)
				return 0;
		}
	}
	return 1;
}

static void OVL_AddTri (const float *p[3], const float *st[3], const float *lm[3], int piece, int mat, int *cap)
{
	ovl_tri_t	*t;
	int			v;
	double		e1[3], e2[3], n[3];

	for (v = 0; v < 3; v++)
	{
		e1[v] = (double)p[1][v] - p[0][v];
		e2[v] = (double)p[2][v] - p[0][v];
	}
	n[0] = e1[1] * e2[2] - e1[2] * e2[1];
	n[1] = e1[2] * e2[0] - e1[0] * e2[2];
	n[2] = e1[0] * e2[1] - e1[1] * e2[0];
	if (ovl.ntris == *cap)
	{
		*cap = *cap ? *cap * 2 : 4096;
		ovl.tris = (ovl_tri_t *)R_Realloc (ovl.tris, (size_t)*cap * sizeof(ovl_tri_t), "OVL_AddTri");
	}
	t = &ovl.tris[ovl.ntris++];
	for (v = 0; v < 3; v++)
	{
		VectorCopy (p[v], t->xyz[v]);
		t->st[v][0] = st[v][0];
		t->st[v][1] = st[v][1];
		t->lm[v][0] = lm ? lm[v][0] : 0.5f;
		t->lm[v][1] = lm ? lm[v][1] : 0.5f;
	}
	t->piece = piece;
	t->mat = mat;
	t->host = -1;
	t->degenerate = n[0] * n[0] + n[1] * n[1] + n[2] * n[2] < 1e-8;
	if (t->degenerate)
		ovl.ndegenerate++;
}

/*
The tangent frames of a relief material's primitive, per corner (the corners in the file's triangle order), in node space: the
normal (NORMAL, else the triangle's flat normal: glTF's rule for a primitive without normals) and the tangent with its handedness (TANGENT, checked
as models check it, else MikkTSpace on NORMAL and TEXCOORD_0 read with v up, the convention of gl_rmgltf.c, so the bitangent points up the image
and agrees with a baker's TANGENT). Into ovl_rtmp_n (nidx x 3) and ovl_rtmp_t (nidx x 4). 0 = refused.
*/
typedef struct
{
	const float	*pos, *nrm, *uv;
	float		*tan;
	int			ntri;
} ovl_mikk_t;

static int Om_NumFaces (const SMikkTSpaceContext *c) { return ((const ovl_mikk_t *)c->m_pUserData)->ntri; }
static int Om_NumVerts (const SMikkTSpaceContext *c, const int f) { return 3; }
static void Om_Pos (const SMikkTSpaceContext *c, float out[], const int f, const int v)
{
	memcpy (out, ((const ovl_mikk_t *)c->m_pUserData)->pos + (f * 3 + v) * 3, 3 * sizeof(float));
}
static void Om_Nrm (const SMikkTSpaceContext *c, float out[], const int f, const int v)
{
	memcpy (out, ((const ovl_mikk_t *)c->m_pUserData)->nrm + (f * 3 + v) * 3, 3 * sizeof(float));
}
static void Om_Uv (const SMikkTSpaceContext *c, float out[], const int f, const int v)
{
	const float	*uv = ((const ovl_mikk_t *)c->m_pUserData)->uv + (f * 3 + v) * 2;

	out[0] = uv[0];
	out[1] = 1.0f - uv[1];
}
static void Om_Set (const SMikkTSpaceContext *c, const float t[], const float sign, const int f, const int v)
{
	float	*o = ((const ovl_mikk_t *)c->m_pUserData)->tan + (f * 3 + v) * 4;

	o[0] = t[0];
	o[1] = t[1];
	o[2] = t[2];
	o[3] = sign;
}

static int OVL_PrimFrames (const char *pname, const cgltf_primitive *pr, const cgltf_accessor *apos, const cgltf_accessor *ast, cgltf_size nidx)
{
	const cgltf_accessor	*anrm = NULL, *atan = NULL;
	float					*pos = NULL, *uv = NULL;
	cgltf_size				ai, t;
	int						k, ntri = (int)(nidx / 3);
	const char				*why = NULL;
	char					msg[160];

	free (ovl_rtmp_n);
	free (ovl_rtmp_t);
	ovl_rtmp_n = ovl_rtmp_t = NULL;
	if (!ast)
		return OVL_Refuse ("piece '%s': a normal-mapped material needs TEXCOORD_0", pname);
	for (ai = 0; ai < pr->attributes_count; ai++)
	{
		if (pr->attributes[ai].type == cgltf_attribute_type_normal)
			anrm = pr->attributes[ai].data;
		else if (pr->attributes[ai].type == cgltf_attribute_type_tangent)
			atan = pr->attributes[ai].data;
	}
	if (anrm && anrm->count != apos->count)
		return OVL_Refuse ("piece '%s': NORMAL has %u values, POSITION %u", pname, (unsigned)anrm->count, (unsigned)apos->count);
	if (atan && (atan->type != cgltf_type_vec4 || atan->component_type != cgltf_component_type_r_32f || atan->normalized))
		return OVL_Refuse ("piece '%s': TANGENT is not VEC4 float", pname);
	if (atan && atan->count != apos->count)
		return OVL_Refuse ("piece '%s': TANGENT has %u values, POSITION %u", pname, (unsigned)atan->count, (unsigned)apos->count);
	pos = (float *)malloc (nidx * 3 * sizeof(float) + 16);
	uv = (float *)malloc (nidx * 2 * sizeof(float) + 16);
	ovl_rtmp_n = (float *)malloc (nidx * 3 * sizeof(float) + 16);
	ovl_rtmp_t = (float *)malloc (nidx * 4 * sizeof(float) + 16);
	free (ovl_rtmp_bad);
	ovl_rtmp_bad = (byte *)calloc (nidx / 3 + 1, 1);
	if (!pos || !uv || !ovl_rtmp_n || !ovl_rtmp_t || !ovl_rtmp_bad)
	{
		why = "out of memory for the tangent frames";
		goto fail;
	}
	for (t = 0; t < nidx && !why; t++)
	{
		cgltf_size	ix = pr->indices ? cgltf_accessor_read_index (pr->indices, t) : t;

		if (ix >= apos->count)
			ix = 0;			// refused by the caller's own index check
		cgltf_accessor_read_float (apos, ix, pos + t * 3, 3);
		cgltf_accessor_read_float (ast, ix, uv + t * 2, 2);
		if (anrm)
			cgltf_accessor_read_float (anrm, ix, ovl_rtmp_n + t * 3, 3);
		if (atan)
		{
			float	*o = ovl_rtmp_t + t * 4;
			double	l;

			cgltf_accessor_read_float (atan, ix, o, 4);
			l = sqrt ((double)o[0] * o[0] + (double)o[1] * o[1] + (double)o[2] * o[2]);
			if (!(l >= 0.99 && l <= 1.01) || (o[3] != 1.0f && o[3] != -1.0f))
			{
				Com_sprintf (msg, sizeof(msg), "TANGENT of vertex %u has an xyz length of %g and w = %g (1 +- 0.01 and +-1 are required)", (unsigned)ix, l, o[3]);
				why = msg;
			}
		}
	}
	for (t = 0; t < (cgltf_size)ntri && !why; t++)
	{
		const float	*p0 = pos + t * 9, *p1 = p0 + 3, *p2 = p0 + 6, *u0 = uv + t * 6, *u1 = u0 + 2, *u2 = u0 + 4;
		double		e1[3], e2[3], n[3], len, ua;

		for (k = 0; k < 3; k++)
		{
			e1[k] = (double)p1[k] - p0[k];
			e2[k] = (double)p2[k] - p0[k];
		}
		n[0] = e1[1] * e2[2] - e1[2] * e2[1];
		n[1] = e1[2] * e2[0] - e1[0] * e2[2];
		n[2] = e1[0] * e2[1] - e1[1] * e2[0];
		len = sqrt (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		if (!anrm)
			for (k = 0; k < 9; k++)
				ovl_rtmp_n[t * 9 + k] = len > 0 ? (float)(n[k % 3] / len) : (k % 3 == 2 ? 1.0f : 0.0f);
		if (atan)
		{
			if (ovl_rtmp_t[t * 12 + 3] != ovl_rtmp_t[t * 12 + 7] || ovl_rtmp_t[t * 12 + 3] != ovl_rtmp_t[t * 12 + 11])
			{
				Com_sprintf (msg, sizeof(msg), "TANGENT: the corners of triangle %u have different handedness (w); glTF leaves its tangent space undefined", (unsigned)t);
				why = msg;
			}
			continue;
		}
		// a triangle with area but no texture-coordinate area: its tangent space is undefined, and its texture is a line (texgen's unroll mapping
		// gives such slivers at wall ends: 784 of v9's 16858 brick triangles, 0.2 % of the area). Models refuse the file; an overlay draws the
		// triangle without relief (counted on the developer line, warned by the validator): marked by w = 0 on its corners
		ua = ((double)u1[0] - u0[0]) * ((double)u2[1] - u0[1]) - ((double)u2[0] - u0[0]) * ((double)u1[1] - u0[1]);
		if (len > 1e-6 && fabs (ua) < 1e-14)
			ovl_rtmp_bad[t] = 1;
	}
	if (!why && atan)
		ovl.nrgiven += ntri;
	else if (!why)
	{
		SMikkTSpaceInterface	iface;
		SMikkTSpaceContext		ctx;
		ovl_mikk_t				g;

		memset (&iface, 0, sizeof(iface));
		iface.m_getNumFaces = Om_NumFaces;
		iface.m_getNumVerticesOfFace = Om_NumVerts;
		iface.m_getPosition = Om_Pos;
		iface.m_getNormal = Om_Nrm;
		iface.m_getTexCoord = Om_Uv;
		iface.m_setTSpaceBasic = Om_Set;
		g.pos = pos;
		g.nrm = ovl_rtmp_n;
		g.uv = uv;
		g.tan = ovl_rtmp_t;
		g.ntri = ntri;
		ctx.m_pInterface = &iface;
		ctx.m_pUserData = &g;
		for (t = 0; t < nidx; t++)
		{
			ovl_rtmp_t[t * 4 + 0] = 1;
			ovl_rtmp_t[t * 4 + 1] = ovl_rtmp_t[t * 4 + 2] = 0;
			ovl_rtmp_t[t * 4 + 3] = 1;
		}
		if (!genTangSpaceDefault (&ctx))
			why = "MikkTSpace could not generate the tangents (out of memory?)";
		else
			ovl.nrgen += ntri;
	}
	for (t = 0; t < (cgltf_size)ntri && !why; t++)
		if (ovl_rtmp_bad[t])
		{
			ovl_rtmp_t[t * 12 + 3] = ovl_rtmp_t[t * 12 + 7] = ovl_rtmp_t[t * 12 + 11] = 0;
			ovl.nrnoarea++;
		}
fail:
	free (pos);
	free (uv);
	if (why)
		return OVL_Refuse ("piece '%s': %s", pname, why);
	return 1;
}

// a direction of node space into game space: through the node's matrix (a normal: its cofactor matrix, the inverse transpose up to the
// determinant's scale, with the determinant's sign), then glTF (x, y, z) -> game (x, -z, y); normalised
static void OVL_FrameDir (const float *M, int identity, int normal, const float *in, float *out)
{
	float	g[3], h[3], len;
	int		k;

	if (identity)
		VectorCopy (in, g);
	else if (!normal)
		for (k = 0; k < 3; k++)
			g[k] = M[k] * in[0] + M[4 + k] * in[1] + M[8 + k] * in[2];
	else
	{
		// cofactors of the upper 3 x 3 (column-major: element (row r, column c) = M[c * 4 + r])
		float	a = M[0], b = M[4], c = M[8], d = M[1], e = M[5], f = M[9], gg = M[2], hh = M[6], i = M[10];
		float	C[3][3], det;

		C[0][0] = e * i - f * hh;		C[0][1] = -(d * i - f * gg);	C[0][2] = d * hh - e * gg;
		C[1][0] = -(b * i - c * hh);	C[1][1] = a * i - c * gg;		C[1][2] = -(a * hh - b * gg);
		C[2][0] = b * f - c * e;		C[2][1] = -(a * f - c * d);		C[2][2] = a * e - b * d;
		det = a * C[0][0] + b * C[0][1] + c * C[0][2];
		for (k = 0; k < 3; k++)
			g[k] = (C[k][0] * in[0] + C[k][1] * in[1] + C[k][2] * in[2]) * (det < 0 ? -1.0f : 1.0f);
	}
	h[0] = g[0];
	h[1] = -g[2];
	h[2] = g[1];
	len = (float)sqrt (h[0] * h[0] + h[1] * h[1] + h[2] * h[2]);
	for (k = 0; k < 3; k++)
		out[k] = len > 1e-12f ? h[k] / len : (k == 2 ? 1.0f : 0.0f);
}

// the mesh nodes: pieces and their triangles in game space
static int OVL_Pieces (const byte *bsp)
{
	cgltf_data	*d = ovl.data;
	cgltf_size	ni, pi;
	int			hidecap = 0, tricap = 0;

	for (ni = 0; ni < d->nodes_count; ni++)
		if (d->nodes[ni].mesh)
			ovl.npieces++;
	if (!ovl.npieces && !DRIP_Count ())
		return OVL_Refuse ("no mesh nodes (and no drip emitters)");
	if (!ovl.npieces)
		return 1;			// an overlay of drip emitters only
	ovl.pieces = (ovl_piece_t *)R_Calloc (ovl.npieces, sizeof(ovl_piece_t), "OVL_Pieces");
	ovl.npieces = 0;
	for (ni = 0; ni < d->nodes_count; ni++)
	{
		const cgltf_node	*node = &d->nodes[ni];
		ovl_piece_t			*pc;
		float				M[16];
		int					identity, flip, k;

		if (!node->mesh)
			continue;
		pc = &ovl.pieces[ovl.npieces];
		Ovl_Copy (pc->name, node->name ? node->name : "(unnamed)", sizeof(pc->name));
		if (node->skin || node->mesh->target_names_count || node->weights_count)
			return OVL_Refuse ("piece '%s': skins and morph targets are not supported on an overlay", pc->name);
		if (!OVL_PieceKeys (node, pc, bsp, &hidecap))
			return 0;
		cgltf_node_transform_world (node, M);
		identity = 1;
		for (k = 0; k < 16; k++)
			if (M[k] != ((k % 5) == 0 ? 1.0f : 0.0f))
				identity = 0;
		// a mirroring transform reverses the winding
		flip = (M[0] * (M[5] * M[10] - M[6] * M[9]) - M[4] * (M[1] * M[10] - M[2] * M[9]) + M[8] * (M[1] * M[6] - M[2] * M[5])) < 0;
		for (pi = 0; pi < node->mesh->primitives_count; pi++)
		{
			const cgltf_primitive	*pr = &node->mesh->primitives[pi];
			const cgltf_accessor	*apos = NULL, *ast = NULL, *alm = NULL;
			cgltf_size				ai, nidx, t;
			int						mat;

			if (pr->type != cgltf_primitive_type_triangles)
				return OVL_Refuse ("piece '%s': a primitive that is not a triangle list", pc->name);
			if (pr->targets_count)
				return OVL_Refuse ("piece '%s': morph targets are not supported on an overlay", pc->name);
			if (pr->has_draco_mesh_compression)
				return OVL_Refuse ("piece '%s': Draco compression is not supported", pc->name);
			for (ai = 0; ai < pr->attributes_count; ai++)
			{
				const cgltf_attribute	*a = &pr->attributes[ai];

				if (a->type == cgltf_attribute_type_position)
					apos = a->data;
				else if (a->type == cgltf_attribute_type_texcoord && a->index == 0)
					ast = a->data;
				else if (a->type == cgltf_attribute_type_texcoord && a->index == 1)
					alm = a->data;
			}
			if (!pr->material)
				return OVL_Refuse ("piece '%s': a primitive without a material", pc->name);
			mat = (int)(pr->material - d->materials);
			// TEXCOORD_0 for a textured material (a flat colour needs none), TEXCOORD_1 for a lit material of a piece with a lightmap
			if (!apos || (!ast && (ovl.mats[mat].image >= 0 || ovl.mats[mat].texture[0])))
				return OVL_Refuse ("piece '%s': a primitive without POSITION or TEXCOORD_0", pc->name);
			if (pc->lit && !alm && !ovl.mats[mat].unlit)
				return OVL_Refuse ("piece '%s': lightmap needs TEXCOORD_1 on every primitive (of a material that is not unlit)", pc->name);
			if (!pc->lit && alm)
				return OVL_Refuse ("piece '%s': TEXCOORD_1 without extras.kingpin.lightmap", pc->name);
			if ((ast && ast->count != apos->count) || (alm && alm->count != apos->count))
				return OVL_Refuse ("piece '%s': attribute counts differ", pc->name);
			nidx = pr->indices ? pr->indices->count : apos->count;
			if (nidx % 3)
				return OVL_Refuse ("piece '%s': a triangle list of %u indices", pc->name, (unsigned)nidx);
			if (ovl.mats[mat].relief && !OVL_PrimFrames (pc->name, pr, apos, ast, nidx))
				return 0;
			for (t = 0; t < nidx; t += 3)
			{
				float		P[3][3], ST[3][2], LM[3][2], g[3];
				const float	*pp[3], *sp[3], *lp[3];
				int			v;

				for (v = 0; v < 3; v++)
				{
					cgltf_size	ix = pr->indices ? cgltf_accessor_read_index (pr->indices, t + v) : t + v;

					if (ix >= apos->count)
						return OVL_Refuse ("piece '%s': an index out of range", pc->name);
					cgltf_accessor_read_float (apos, ix, g, 3);
					if (!identity)
					{
						float	h[3];

						h[0] = M[0] * g[0] + M[4] * g[1] + M[8] * g[2] + M[12];
						h[1] = M[1] * g[0] + M[5] * g[1] + M[9] * g[2] + M[13];
						h[2] = M[2] * g[0] + M[6] * g[1] + M[10] * g[2] + M[14];
						VectorCopy (h, g);
					}
					// glTF (x, y, z) = game (x, z, -y): game = (x, -z, y), one unit per unit
					P[v][0] = g[0];
					P[v][1] = -g[2];
					P[v][2] = g[1];
					ST[v][0] = ST[v][1] = 0;
					if (ast)
						cgltf_accessor_read_float (ast, ix, ST[v], 2);
					if (alm)
						cgltf_accessor_read_float (alm, ix, LM[v], 2);
					if (!(fabs (P[v][0]) < 65536 && fabs (P[v][1]) < 65536 && fabs (P[v][2]) < 65536))
						return OVL_Refuse ("piece '%s': a vertex outside +-65536 units", pc->name);
				}
				for (v = 0; v < 3; v++)
				{
					int		w = flip && v ? 3 - v : v;

					pp[v] = P[w];
					sp[v] = ST[w];
					lp[v] = LM[w];
				}
				OVL_AddTri (pp, sp, alm ? lp : NULL, ovl.npieces, mat, &tricap);
				if (ovl.mats[mat].relief)
				{
					// the corners' frames in game space, in the order the corners were stored (a mirroring node reverses the
					// winding and flips the handedness)
					ovl_tri_t	*nt = &ovl.tris[ovl.ntris - 1];

					for (v = 0; v < 3; v++)
					{
						int		w = flip && v ? 3 - v : v;

						OVL_FrameDir (M, identity, 1, ovl_rtmp_n + (t + w) * 3, nt->fr[v]);
						OVL_FrameDir (M, identity, 0, ovl_rtmp_t + (t + w) * 4, nt->fr[v] + 3);
						nt->fr[v][6] = ovl_rtmp_t[(t + w) * 4 + 3] * (flip ? -1.0f : 1.0f);
					}
				}
				if (ovl.ntris > OVL_MAXSURFS)
					return OVL_Refuse ("more than %d triangles", OVL_MAXSURFS);
			}
		}
		ovl.npieces++;
	}
	if (ovl.ntris == ovl.ndegenerate)
		return OVL_Refuse ("no triangles");
	return 1;
}

static int OVL_IntCmp (const void *a, const void *b)
{
	return *(const int *)a - *(const int *)b;
}

static void OVL_Fail (void)
{
	OVL_Notice ("map overlay: %s refused for %s: %s; the map draws as 1999\n", ovl.file, ovl.map, ovl_err);
	OVL_Clear ();
	DRIP_Clear ();
}

/*
asset.extras.kingpin.fog: the fog while this map is loaded, in place of the worldspawn's (fogval / fogdensity, R_SetMapEnvironment). "off", or
{"color": [r, g, b], "density": d}: the colour in the worldspawn's units (display space, 0..1), the density per unit of eye distance as GL_EXP takes
it (the worldspawn's "fogdensity"; pv_h has 0.001). Both members are required. The user's gl_fog 0 still turns every fog off (R_SetupFog).
*/
static int OVL_FogKey (const char *val)
{
	const char	*pos, *v;
	char		key[32], s[8];
	double		d;
	int			k, have_c = 0, have_d = 0;

	if (*val == '"')
	{
		if (J_Str (val, s, sizeof(s)) < 0 || strcmp (s, "off"))
			return OVL_Refuse ("asset.extras.kingpin.fog must be \"off\" or {\"color\": [r, g, b], \"density\": d}");
		ovl.fogmode = OVL_FOG_OFF;
		return 1;
	}
	if (*val != '{')
		return OVL_Refuse ("asset.extras.kingpin.fog must be \"off\" or {\"color\": [r, g, b], \"density\": d}");
	pos = val;
	while (J_Next (&pos, key, sizeof(key), &v))
	{
		if (!strcmp (key, "color"))
		{
			const char	*ap = v, *ev;

			if (*v != '[')
				return OVL_Refuse ("asset.extras.kingpin.fog.color must be an array of 3 numbers 0..1");
			for (k = 0; J_Elem (&ap, &ev); k++)
			{
				if (k >= 3 || !J_Num (ev, &d) || d < 0 || d > 1)
					return OVL_Refuse ("asset.extras.kingpin.fog.color must be an array of 3 numbers 0..1");
				ovl.fogcolor[k] = (float)d;
			}
			if (k != 3)
				return OVL_Refuse ("asset.extras.kingpin.fog.color must be an array of 3 numbers 0..1");
			have_c = 1;
		}
		else if (!strcmp (key, "density"))
		{
			if (!J_Num (v, &d) || d < 0 || d > 1)
				return OVL_Refuse ("asset.extras.kingpin.fog.density must be a number 0..1 (per unit of distance; 0.001 is a light haze)");
			ovl.fogdensity = (float)d;
			have_d = 1;
		}
		else
			return OVL_Refuse ("unknown key asset.extras.kingpin.fog.%s", key);
	}
	if (!have_c || !have_d)
		return OVL_Refuse ("asset.extras.kingpin.fog needs both color and density (or the value \"off\")");
	ovl.fogmode = OVL_FOG_SET;
	return 1;
}

/*
asset.extras.kingpin.bloom: this map asks for bloom while r_bloom is 1 (the default). An object; every member is optional, a missing one
takes the cvar's value: strength (0..4, the share of the bright light spread as glow), threshold (0..1, the display value above which a pixel
glows), radius (0.5..25, the glow's reach in % of the view height), emissive (0..16, the glow of the overlay's emissive surfaces per unit of
emission). The same ranges as the cvars (gl_post.c).
*/
static int OVL_BloomKey (const char *val)
{
	static const char	*names[4] = { "strength", "threshold", "radius", "emissive" };
	static const float	lo[4] = { 0, 0, 0.5f, 0 }, hi[4] = { 4, 1, 25, 16 };
	const char			*pos, *v;
	char				key[32];
	double				d;
	int					k;

	if (*val != '{')
		return OVL_Refuse ("asset.extras.kingpin.bloom must be an object {\"strength\": s, \"threshold\": t, \"radius\": r} (members optional)");
	ovl.bloomv[0] = ovl.bloomv[1] = ovl.bloomv[2] = ovl.bloomv[3] = -1;
	pos = val;
	while (J_Next (&pos, key, sizeof(key), &v))
	{
		for (k = 0; k < 4 && strcmp (key, names[k]); k++)
			;
		if (k == 4)
			return OVL_Refuse ("unknown key asset.extras.kingpin.bloom.%s (strength, threshold, radius, emissive)", key);
		if (!J_Num (v, &d) || !(d >= lo[k] && d <= hi[k]))
			return OVL_Refuse ("asset.extras.kingpin.bloom.%s must be a number %g..%g", key, (double)lo[k], (double)hi[k]);
		ovl.bloomv[k] = (float)d;
	}
	ovl.bloom = 1;
	return 1;
}

/*
extras.kingpin.drip on a node without a mesh (gl_rdrip.c): a drip emitter at the node's world position. Every member is optional:
rate (drops per second, 0.01..20, default 1), jitter (0..1 of the interval, default 0.5), size (units, 0.05..8, default 0.5), color ([r, g, b]
0..1, display space, default [0.55, 0.6, 0.6]), alpha (0..1, default 0.6), streak (units at impact, 0..64, default 4), gravity (units/s^2,
1..10000, default the world's sv_gravity), fall (units, 1..4096: a fixed height instead of the trace), splash (droplets, 0..32, default 6),
splash_speed (0..4, default 1), ring (on water, default true), lit (the light at the landing point, default true), brightness (0..16, default 4:
with lit, the factor on that light; a drop glints brighter than the diffuse light around it).
*/
static int OVL_DripKey (const cgltf_node *node, const char *nm, const char *val)
{
	drip_def_t	d;
	const char	*pos, *v;
	char		key[32];
	double		x;
	cgltf_float	m[16];
	int			b;

	if (*val != '{')
		return OVL_Refuse ("node '%s': extras.kingpin.drip must be an object", nm);
	memset (&d, 0, sizeof(d));
	Ovl_Copy (d.name, nm, sizeof(d.name));
	d.rate = 1;
	d.jitter = 0.5f;
	d.size = 0.5f;
	d.color[0] = 0.55f;
	d.color[1] = d.color[2] = 0.6f;
	d.alpha = 0.6f;
	d.streak = 4;
	d.splash = 6;
	d.splash_speed = 1;
	d.ring = 1;
	d.lit = 1;
	d.brightness = 4;
	pos = val;
	while (J_Next (&pos, key, sizeof(key), &v))
	{
#define DRIP_NUM(name, field, lo, hi, what) \
		else if (!strcmp (key, name)) \
		{ \
			if (!J_Num (v, &x) || x < (lo) || x > (hi)) \
				return OVL_Refuse ("node '%s': drip." name " must be a number %g..%g (%s)", nm, (double)(lo), (double)(hi), what); \
			d.field = (float)x; \
		}
		if (0)
			;
		DRIP_NUM ("rate", rate, 0.01, 20, "drops per second")
		DRIP_NUM ("jitter", jitter, 0, 1, "0 = a drop every 1/rate seconds, 1 = anywhere in its interval")
		DRIP_NUM ("size", size, 0.05, 8, "the drop's width in units")
		DRIP_NUM ("alpha", alpha, 0, 1, "opacity")
		DRIP_NUM ("streak", streak, 0, 64, "the drop's length in units at impact")
		DRIP_NUM ("splash_speed", splash_speed, 0, 4, "a factor on the splash droplets' speed")
		DRIP_NUM ("brightness", brightness, 0, 16, "with lit: a factor on the light at the landing point (a drop glints)")
		else if (!strcmp (key, "gravity"))
		{
			if (!J_Num (v, &x) || x < 1 || x > 10000)
				return OVL_Refuse ("node '%s': drip.gravity must be a number 1..10000 (units per second squared; absent: the world's sv_gravity)", nm);
			d.gravity = (float)x;
			d.has_gravity = 1;
		}
		else if (!strcmp (key, "fall"))
		{
			if (!J_Num (v, &x) || x < 1 || x > DRIP_MAXFALL)
				return OVL_Refuse ("node '%s': drip.fall must be a number 1..%d (units; absent: down to the first surface)", nm, (int)DRIP_MAXFALL);
			d.fall = (float)x;
			d.has_fall = 1;
		}
		else if (!strcmp (key, "splash"))
		{
			int		n;

			if (!J_Int (v, &n) || n < 0 || n > 32)
				return OVL_Refuse ("node '%s': drip.splash must be an integer 0..32 (droplets per impact)", nm);
			d.splash = n;
		}
		else if (!strcmp (key, "color"))
		{
			if (!J_Nums (v, d.color, 3, 0, 1))
				return OVL_Refuse ("node '%s': drip.color must be an array of 3 numbers 0..1", nm);
		}
		else if (!strcmp (key, "ring"))
		{
			if (!J_Bool (v, &b))
				return OVL_Refuse ("node '%s': drip.ring must be true or false", nm);
			d.ring = b;
		}
		else if (!strcmp (key, "lit"))
		{
			if (!J_Bool (v, &b))
				return OVL_Refuse ("node '%s': drip.lit must be true or false", nm);
			d.lit = b;
		}
		else
			return OVL_Refuse ("node '%s': unknown key extras.kingpin.drip.%s", nm, key);
#undef DRIP_NUM
	}
	if (!d.has_gravity)
	{
		cvar_t	*g = ri.Cvar_Get ("sv_gravity", "800", 0);

		d.gravity = g && g->value >= 1 && g->value <= 10000 ? g->value : 800;
	}
	cgltf_node_transform_world (node, m);
	// glTF (x, y, z) -> game (x, -z, y)
	d.org[0] = m[12];
	d.org[1] = -m[14];
	d.org[2] = m[13];
	if (!(fabs (d.org[0]) < 65536 && fabs (d.org[1]) < 65536 && fabs (d.org[2]) < 65536))
		return OVL_Refuse ("node '%s': drip outside +-65536 units", nm);
	if (!DRIP_Add (&d))
		return OVL_Refuse ("more than %d drip emitters", DRIP_MAXEMITTERS);
	return 1;
}

// extras.kingpin of the nodes without a mesh: only drip; drip on a mesh node is refused (a piece is not an emitter)
static int OVL_NodeKeys (void)
{
	cgltf_size	ni;

	for (ni = 0; ni < ovl.data->nodes_count; ni++)
	{
		const cgltf_node	*node = &ovl.data->nodes[ni];
		const char			*nm = node->name ? node->name : "(unnamed)", *kp, *pos, *val;
		char				key[64];
		int					bad;

		kp = J_Kingpin (&node->extras, &bad);
		if (bad && !node->mesh)
			return OVL_Refuse ("node '%s': extras.kingpin is not an object", nm);
		if (!kp)
			continue;
		pos = kp;
		while (J_Next (&pos, key, sizeof(key), &val))
		{
			if (!strcmp (key, "drip"))
			{
				if (node->mesh)
					return OVL_Refuse ("piece '%s': extras.kingpin.drip goes on an empty node (no mesh), not on a piece", nm);
				if (!OVL_DripKey (node, nm, val))
					return 0;
			}
			else if (!node->mesh)
				return OVL_Refuse ("node '%s': unknown key extras.kingpin.%s (a node without a mesh takes only drip)", nm, key);
		}
	}
	return 1;
}

/*
OVL_Begin: Mod_LoadBrushModel, before the lumps are loaded. Nothing happens without the file.
*/
void OVL_Begin (model_t *mod, const byte *bsp, int bsplen)
{
	char			path[MAX_QPATH], hex[65], key[64], val_s[80];
	int				len, rb, ro, i, bad, have_hash = 0;
	cgltf_options	opt;
	cgltf_result	res;
	const char		*kp, *pos, *val;
	cgltf_size		ci;

	OVL_SayNotice ();		// a notice of the map before that was never drawn
	OVL_Clear ();
	DRIP_Clear ();			// the emitters of the map before
	ovl.whitepage = -1;
	ovl.flatmap = -1;
	{
		cvar_t *r_overlay = ri.Cvar_Get ("r_overlay", "1", CVAR_ARCHIVE);
		if (r_overlay && !r_overlay->value)
			return;
	}
	len = (int)strlen (mod->name);
	if (len < 5 || Q_stricmp (mod->name + len - 4, ".bsp") || len - 4 + 12 >= MAX_QPATH)
		return;
	memcpy (path, mod->name, len - 4);
	strcpy (path + len - 4, ".overlay.glb");
	if (ri.FS_LoadFile (path, NULL) <= 0)
		return;
	Ovl_Copy (ovl.file, path, sizeof(ovl.file));
	Ovl_Copy (ovl.map, mod->name, sizeof(ovl.map));

	// the game-directory rank rule: the overlay counts only from the .bsp's own directory or a higher-ranked one
	rb = ri.FS_FileGamedir (mod->name);
	ro = ri.FS_FileGamedir (path);
	if (rb >= 0 && ro < rb)
	{
		OVL_Notice ("map overlay: %s ignored: %s comes from a higher-priority game directory\n", path, mod->name);
		OVL_Clear ();
		return;
	}
	len = ri.FS_LoadFile (path, &ovl.glb);
	if (len < 20 || len > OVL_MAXFILE || !ovl.glb)
	{
		OVL_Refuse ("file size %d not acceptable", len);
		OVL_Fail ();
		return;
	}
	memset (&opt, 0, sizeof(opt));
	opt.type = cgltf_file_type_glb;
	opt.file.read = OVL_FsRead;
	opt.file.release = OVL_FsRelease;
	res = cgltf_parse (&opt, ovl.glb, (cgltf_size)len, &ovl.data);
	if (res == cgltf_result_success)
		res = cgltf_load_buffers (&opt, ovl.data, path);
	if (res == cgltf_result_success)
		res = cgltf_validate (ovl.data);
	if (res != cgltf_result_success)
	{
		OVL_Refuse ("not a valid glTF binary (cgltf error %d)", (int)res);
		OVL_Fail ();
		return;
	}

	// asset.extras.kingpin: map_sha256 (required), units
	kp = J_Kingpin (&ovl.data->asset.extras, &bad);
	pos = kp;
	while (kp && J_Next (&pos, key, sizeof(key), &val))
	{
		if (!strcmp (key, "map_sha256"))
		{
			if (J_Str (val, val_s, sizeof(val_s)) != 64)
			{
				OVL_Refuse ("asset.extras.kingpin.map_sha256 is not 64 hexadecimal digits");
				OVL_Fail ();
				return;
			}
			have_hash = 1;
		}
		else if (!strcmp (key, "units"))
		{
			char	u[32];

			if (J_Str (val, u, sizeof(u)) < 0 || strcmp (u, "kingpin"))
			{
				OVL_Refuse ("asset.extras.kingpin.units must be \"kingpin\" (the file is in Kingpin units)");
				OVL_Fail ();
				return;
			}
		}
		else if (!strcmp (key, "fog"))
		{
			if (!OVL_FogKey (val))
			{
				OVL_Fail ();
				return;
			}
		}
		else if (!strcmp (key, "bloom"))
		{
			if (!OVL_BloomKey (val))
			{
				OVL_Fail ();
				return;
			}
		}
		else
		{
			OVL_Refuse ("unknown key asset.extras.kingpin.%s", key);
			OVL_Fail ();
			return;
		}
	}
	if (bad || !have_hash)
	{
		OVL_Refuse ("asset.extras.kingpin.map_sha256 is missing");
		OVL_Fail ();
		return;
	}
	{
		sha256_t	c;
		char		want[80];

		pos = kp;
		while (J_Next (&pos, key, sizeof(key), &val))
			if (!strcmp (key, "map_sha256"))
				J_Str (val, want, sizeof(want));
		Sha_Init (&c);
		Sha_Update (&c, bsp, (size_t)bsplen);
		Sha_Final (&c, hex);
		if (strcmp (hex, want))
		{
			OVL_Refuse ("made for another version of the map (map_sha256 %.16s..., the map is %.16s...)", want, hex);
			OVL_Fail ();
			return;
		}
	}

	// extensions
	// required: KHR_materials_emissive_strength is applied (OVL_Materials); KHR_lights_punctual is parsed and its lights are left out in this
	// version (counted on the summary line): the lights add to what the overlay draws and change nothing it draws wrong (Blender 5.3 lists
	// them as required); anything else refuses
	for (ci = 0; ci < ovl.data->extensions_required_count; ci++)
	{
		const char	*e = ovl.data->extensions_required[ci];

		if (e && (!strcmp (e, "KHR_lights_punctual") || !strcmp (e, "KHR_materials_emissive_strength")))
			continue;
		OVL_Refuse ("required extension %s is not supported", e ? e : "?");
		OVL_Fail ();
		return;
	}
	for (ci = 0; ci < ovl.data->extensions_used_count; ci++)
	{
		const char	*e = ovl.data->extensions_used[ci];

		if (e && !strcmp (e, "EXT_mesh_gpu_instancing"))
		{
			OVL_Refuse ("EXT_mesh_gpu_instancing is not supported yet");
			OVL_Fail ();
			return;
		}
		if (e && strcmp (e, "KHR_lights_punctual") && strcmp (e, "KHR_materials_emissive_strength"))
		{
			if (ovl.ignored[0])
				Ovl_Cat (ovl.ignored, ", ", sizeof(ovl.ignored));
			Ovl_Cat (ovl.ignored, e, sizeof(ovl.ignored));
		}
	}
	ovl.nlights = (int)ovl.data->lights_count;
	OVL_Lights ();

	// the map's face count, from the lump (the faces are loaded later)
	{
		const dheader_t	*hdr = (const dheader_t *)bsp;

		ovl.bspfaces = LittleLong (hdr->lumps[LUMP_FACES].filelen) / (int)sizeof(dface_t);
		if (LittleLong (hdr->lumps[LUMP_MODELS].filelen) < (int)sizeof(dmodel_t))
		{
			OVL_Refuse ("the map has no models lump");
			OVL_Fail ();
			return;
		}
	}
	if (!OVL_NodeKeys () || !OVL_Materials () || !OVL_Pieces (bsp))
	{
		OVL_Fail ();
		return;
	}

	// the union of the hide lists
	ovl.hideset = (int *)R_Malloc ((ovl.nhide + 1) * sizeof(int), "OVL_Begin");
	memcpy (ovl.hideset, ovl.hide, ovl.nhide * sizeof(int));
	qsort (ovl.hideset, ovl.nhide, sizeof(int), OVL_IntCmp);
	for (i = 0; i < ovl.nhide; i++)
		if (!ovl.nhideset || ovl.hideset[ovl.nhideset - 1] != ovl.hideset[i])
			ovl.hideset[ovl.nhideset++] = ovl.hideset[i];
	ovl.model = mod;
}

/*
OVL_Lights: the KHR_lights_punctual lights of the file's nodes (each node that names one is one light), in game space. They light
only the highlights of rippled water (OVL_DrawAlpha). Intensity: candela (point, spot) or lux (directional), as KHR_lights_punctual says;
divided by 683 it is Blender's W/sr (W/m^2) again (its exporter multiplies by 683 / 4 pi: a 60000 W point lamp is 3.26e6 cd), the unit
in which the bake's lightmap was rendered, distances in game units (the overlay's units: Blender metres = game units).
*/
static void OVL_Lights (void)
{
	cgltf_size	i;
	int			n = 0;

	for (i = 0; i < ovl.data->nodes_count; i++)
		if (ovl.data->nodes[i].light)
			n++;
	if (!n)
		return;
	ovl.wl = (ovl_wlight_t *)R_Calloc (n, sizeof(ovl_wlight_t), "OVL_Lights");
	for (i = 0; i < ovl.data->nodes_count; i++)
	{
		const cgltf_node	*nd = &ovl.data->nodes[i];
		const cgltf_light	*l = nd->light;
		ovl_wlight_t		*w;
		cgltf_float			m[16];
		float				dir[3], len, in;
		int					k;

		if (!l || (l->type != cgltf_light_type_point && l->type != cgltf_light_type_spot && l->type != cgltf_light_type_directional))
			continue;
		in = l->intensity;
		if (!(in >= 0 && in < 1e12f))
			continue;
		w = &ovl.wl[ovl.nwl];
		cgltf_node_transform_world (nd, m);
		// glTF (x, y, z) -> game (x, -z, y); a light shines along its node's -Z
		w->pos[0] = m[12];
		w->pos[1] = -m[14];
		w->pos[2] = m[13];
		dir[0] = -m[8];
		dir[1] = m[10];
		dir[2] = -m[9];
		len = (float)sqrt (dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
		if (len < 1e-6f)
			continue;
		for (k = 0; k < 3; k++)
		{
			w->dir[k] = dir[k] / len;
			w->rad[k] = (l->color[k] >= 0 ? l->color[k] : 0) * in / 683.0f;
		}
		w->kind = l->type == cgltf_light_type_point ? 1 : l->type == cgltf_light_type_spot ? 2 : 3;
		w->range = l->range > 0 && w->kind != 3 ? l->range : 0;
		if (w->kind == 2)
		{
			float	ci = (float)cos (l->spot_inner_cone_angle), co = (float)cos (l->spot_outer_cone_angle);

			w->spot_scale = 1.0f / max (0.001f, ci - co);
			w->spot_offset = -co * w->spot_scale;
		}
		ovl.nwl++;
	}
}

// Mod_LoadFaces: the size of the surface array (count BSP faces + the overlay's), malloc'd when there is an overlay
msurface_t *OVL_SurfaceArray (model_t *mod, int count)
{
	if (!ovl.model || ovl.model != mod || !ovl.ntris)
		return NULL;
	ovl.surfarray = (msurface_t *)calloc ((size_t)count + ovl.ntris, sizeof(msurface_t));
	if (!ovl.surfarray)
	{
		OVL_Refuse ("out of memory for %d surfaces", ovl.ntris);
		OVL_Fail ();
	}
	return ovl.surfarray;
}

// the normal map of a rippled water material, uploaded once (PBR_IMG_WATERN: Toksvig mips); a map that is not a tangent-space normal
// map refuses the overlay (RM_NormalMapCheck, the models' rule)
static int OVL_NormalImage (ovl_mat_t *om, const char *mname)
{
	const cgltf_image	*im = &ovl.data->images[om->nimg];
	const char			*reason = NULL;
	char				name[MAX_QPATH], msg[256];
	byte				*px;
	int					w, h;

	if (om->nimage)
		return 1;
	if (im->buffer_view)
	{
		px = GL_DecodeImage ((const byte *)im->buffer_view->buffer->data + im->buffer_view->offset, (int)im->buffer_view->size, &w, &h, &reason);
		Com_sprintf (name, sizeof(name), "%s#n%d", ovl.file, om->nimg);
	}
	else if (im->uri && OVL_SafePath (im->uri) && !strstr (im->uri, "data:"))
	{
		Com_sprintf (name, sizeof(name), "maps/%s", im->uri);
		px = GL_DecodePath (name, &w, &h, &reason);
	}
	else
		return OVL_Refuse ("material '%s': the normal texture's image is neither embedded nor a file beside the overlay", mname);
	if (!px)
		return OVL_Refuse ("material '%s': its normal texture does not decode (%s)", mname, reason ? reason : "PNG or JPEG");
	if (RM_NormalMapCheck (px, w, h, msg, sizeof(msg)))
	{
		free (px);
		return OVL_Refuse ("material '%s': normal texture: %s", mname, msg);
	}
	om->nimage = GL_LoadPbr (name, px, w, h, PBR_IMG_WATERN, NULL);
	free (px);
	if (!om->nimage)
		return OVL_Refuse ("material '%s': the normal texture could not be uploaded (%s)", mname, name);
	return 1;
}

/*
The normal map of a relief material, uploaded once per (image, scale). Refused like models' and water's maps (RM_NormalMapCheck:
a height map, blue below 128, an sRGB-converted map) and, for relief only, DirectX green (RM_NormalMapGreen). The scale is applied per texel
as glTF says (normalize ((t x 2 - 1) x (s, s, 1))), then the map is halved as vectors (the plain mean, not renormalised: the right prefilter for
the diffuse term, which is linear in the normal) until its sides are at most r_overlay_reliefmax, and uploaded with linear mips
(PBR_IMG_RELIEF). The mean of the uploaded level-0 vectors is the n_bar of the relief formula: every level keeps it, so f -> 1 with distance.
Everything is done on the decoded bytes in place: the peak is the decoded image (w x h x 4) plus GL_LoadPbr's two level buffers of the upload size.
*/
static int OVL_RMap (int img, float scale, const char *mname, const char *what)
{
	const cgltf_image	*im;
	const char			*reason = NULL;
	char				name[MAX_QPATH], msg[256];
	byte				*px;
	double				sum[3] = { 0, 0, 0 };
	int					w, h, i, k, cap;
	ovl_rmap_t			*rm;

	for (i = 0; i < ovl.nrmaps; i++)
		if (ovl.rmaps[i].img == img && ovl.rmaps[i].scale == scale)
			return i;
	if (img < 0)
	{
		// the flat map (4 x 4 of (128, 128, 255)) of a material in the pass for its detail only: n = n_bar, D = 0 exactly
		w = h = 4;
		px = (byte *)R_Malloc (w * h * 4, "OVL_RMap");
		for (i = 0; i < w * h; i++)
		{
			px[i * 4] = px[i * 4 + 1] = 128;
			px[i * 4 + 2] = px[i * 4 + 3] = 255;
		}
		Com_sprintf (name, sizeof(name), "%s#flat", ovl.file);
		goto upload;
	}
	im = &ovl.data->images[img];
	if (im->buffer_view)
	{
		px = GL_DecodeImage ((const byte *)im->buffer_view->buffer->data + im->buffer_view->offset, (int)im->buffer_view->size, &w, &h, &reason);
		Com_sprintf (name, sizeof(name), "%s#r%d.%d", ovl.file, img, ovl.nrmaps);
	}
	else if (im->uri && OVL_SafePath (im->uri) && !strstr (im->uri, "data:"))
	{
		Com_sprintf (name, sizeof(name), "maps/%s", im->uri);
		px = GL_DecodePath (name, &w, &h, &reason);
		Com_sprintf (name, sizeof(name), "maps/%s#r%d", im->uri, ovl.nrmaps);
	}
	else
	{
		OVL_Refuse ("material '%s': the %s's image is neither embedded nor a file beside the overlay", mname, what);
		return -1;
	}
	if (!px)
	{
		OVL_Refuse ("material '%s': its %s does not decode (%s)", mname, what, reason ? reason : "PNG or JPEG");
		return -1;
	}
	if (RM_NormalMapCheck (px, w, h, msg, sizeof(msg)) || RM_NormalMapGreen (px, w, h, msg, sizeof(msg)))
	{
		free (px);
		OVL_Refuse ("material '%s': %s: %s", mname, what, msg);
		return -1;
	}
	// the scale, per texel, in place (a scale of 1 leaves the bytes as they are: the texels are unit vectors already, and a flat map stays
	// exactly flat); no float copy of the image (a 4096 x 2560 map would need 126 MB of the 32-bit engine's address space for one)
	if (scale != 1.0f)
		for (i = 0; i < w * h; i++)
		{
			float	x = (px[i * 4] / 255.0f * 2 - 1) * scale, y = (px[i * 4 + 1] / 255.0f * 2 - 1) * scale, z = px[i * 4 + 2] / 255.0f * 2 - 1;
			float	l = (float)sqrt (x * x + y * y + z * z), v[3];

			if (l < 1e-6f)
				x = y = 0, z = l = 1;
			v[0] = x / l;
			v[1] = y / l;
			v[2] = z / l;
			for (k = 0; k < 3; k++)
			{
				int		b = (int)((v[k] * 0.5f + 0.5f) * 255.0f + 0.5f);

				px[i * 4 + k] = (byte)(b < 0 ? 0 : b > 255 ? 255 : b);
			}
		}
	cap = r_overlay_reliefmax ? (int)r_overlay_reliefmax->value : 2048;
	cap = cap < 16 ? 16 : cap > 4096 ? 4096 : cap;
	while (w > cap || h > cap)
	{
		// halve in place: the plain mean of 2 x 2 (as the mips: not renormalised, rounded with the unbiased 2 x 2 dither); an odd side repeats its last
		int		nw = w > 1 ? w >> 1 : 1, nh = h > 1 ? h >> 1 : 1, x, y;

		for (y = 0; y < nh; y++)
			for (x = 0; x < nw; x++)
			{
				int		x0 = x * 2, y0 = y * 2, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0, d = ((y & 1) << 1) | (x & 1);

				for (k = 0; k < 3; k++)
					px[(y * nw + x) * 4 + k] = (byte)((px[(y0 * w + x0) * 4 + k] + px[(y0 * w + x1) * 4 + k] + px[(y1 * w + x0) * 4 + k] + px[(y1 * w + x1) * 4 + k] + d) >> 2);
			}
		w = nw;
		h = nh;
	}
upload:
	// n_bar: the mean of the level-0 vectors as the shader decodes them (float (b / 255) x 2 - 1)
	for (i = 0; i < w * h; i++)
	{
		for (k = 0; k < 3; k++)
			sum[k] += (double)((float)(px[i * 4 + k] / 255.0f) * 2.0f - 1.0f);
		px[i * 4 + 3] = 255;
	}
	ovl.rmaps = (ovl_rmap_t *)R_Realloc (ovl.rmaps, (ovl.nrmaps + 1) * sizeof(ovl_rmap_t), "OVL_RMap");
	rm = &ovl.rmaps[ovl.nrmaps];
	memset (rm, 0, sizeof(*rm));
	rm->img = img;
	rm->scale = scale;
	rm->w = w;
	rm->h = h;
	for (k = 0; k < 3; k++)
		rm->mean[k] = (float)(sum[k] / ((double)w * h));
	rm->image = GL_LoadPbr (name, px, w, h, PBR_IMG_RELIEF, NULL);
	free (px);
	if (!rm->image)
	{
		OVL_Refuse ("material '%s': the %s could not be uploaded (%s)", mname, what, name);
		return -1;
	}
	return ovl.nrmaps++;
}

/*
A detail colour tile, uploaded once per image. It modulates the lit frame by texel / mean (per channel, the bytes as they are: display
space), so its mean is the neutral value and the average brightness of a wall is unchanged. Refused when it is not a modulation map: a channel's mean
outside 0.35..0.65 (a base colour, a normal map, a mask). Halved as plain 2 x 2 means (unbiased dither) to r_overlay_reliefmax, uploaded with the same
linear mips as the relief maps (PBR_IMG_RELIEF: box means, the mean kept at every level, so a minified tile converges to neutral, never to shimmer).
*/
static int OVL_DetailColour (int img, const char *mname)
{
	const cgltf_image	*im = &ovl.data->images[img];
	const char			*reason = NULL;
	char				name[MAX_QPATH];
	byte				*px;
	double				sum[3] = { 0, 0, 0 };
	int					w, h, i, k, cap;
	ovl_dcol_t			*dc;

	for (i = 0; i < ovl.ndcols; i++)
		if (ovl.dcols[i].img == img)
			return i;
	if (im->buffer_view)
	{
		px = GL_DecodeImage ((const byte *)im->buffer_view->buffer->data + im->buffer_view->offset, (int)im->buffer_view->size, &w, &h, &reason);
		Com_sprintf (name, sizeof(name), "%s#d%d", ovl.file, img);
	}
	else if (im->uri && OVL_SafePath (im->uri) && !strstr (im->uri, "data:"))
	{
		Com_sprintf (name, sizeof(name), "maps/%s", im->uri);
		px = GL_DecodePath (name, &w, &h, &reason);
		Com_sprintf (name, sizeof(name), "maps/%s#d", im->uri);
	}
	else
	{
		OVL_Refuse ("material '%s': the detail texture's image is neither embedded nor a file beside the overlay", mname);
		return -1;
	}
	if (!px)
	{
		OVL_Refuse ("material '%s': its detail texture does not decode (%s)", mname, reason ? reason : "PNG or JPEG");
		return -1;
	}
	cap = r_overlay_reliefmax ? (int)r_overlay_reliefmax->value : 2048;
	cap = cap < 16 ? 16 : cap > 4096 ? 4096 : cap;
	while (w > cap || h > cap)
	{
		int		nw = w > 1 ? w >> 1 : 1, nh = h > 1 ? h >> 1 : 1, x, y;

		for (y = 0; y < nh; y++)
			for (x = 0; x < nw; x++)
			{
				int		x0 = x * 2, y0 = y * 2, x1 = x0 + 1 < w ? x0 + 1 : x0, y1 = y0 + 1 < h ? y0 + 1 : y0, d = ((y & 1) << 1) | (x & 1);

				for (k = 0; k < 3; k++)
					px[(y * nw + x) * 4 + k] = (byte)((px[(y0 * w + x0) * 4 + k] + px[(y0 * w + x1) * 4 + k] + px[(y1 * w + x0) * 4 + k] + px[(y1 * w + x1) * 4 + k] + d) >> 2);
			}
		w = nw;
		h = nh;
	}
	for (i = 0; i < w * h; i++)
	{
		for (k = 0; k < 3; k++)
			sum[k] += px[i * 4 + k];
		px[i * 4 + 3] = 255;
	}
	for (k = 0; k < 3; k++)
	{
		double	m = sum[k] / ((double)w * h) / 255.0;

		if (!(m >= 0.35 && m <= 0.65))
		{
			free (px);
			OVL_Refuse ("material '%s': detail texture: the mean of its %s channel is %.2f; a detail texture modulates the surface and must be centred on "
				"mid-grey (every channel's mean 0.35..0.65, 0.5 ideal): a base colour or a normal map?", mname, k == 0 ? "red" : k == 1 ? "green" : "blue", m);
			return -1;
		}
	}
	ovl.dcols = (ovl_dcol_t *)R_Realloc (ovl.dcols, (ovl.ndcols + 1) * sizeof(ovl_dcol_t), "OVL_DetailColour");
	dc = &ovl.dcols[ovl.ndcols];
	memset (dc, 0, sizeof(*dc));
	dc->img = img;
	dc->w = w;
	dc->h = h;
	for (k = 0; k < 3; k++)
		dc->mean[k] = (float)(sum[k] / ((double)w * h) / 255.0);
	dc->image = GL_LoadPbr (name, px, w, h, PBR_IMG_DETAIL, NULL);
	free (px);
	if (!dc->image)
	{
		OVL_Refuse ("material '%s': the detail texture could not be uploaded (%s)", mname, name);
		return -1;
	}
	return ovl.ndcols++;
}

// the image and world material of (piece, material); the BSP texinfo of a hidden face of the piece with the same image wins, then any
// opaque texinfo of the map with that image (an assumed rule: an overlay surface takes the flags the map gives that texture)
static ovl_matref_t *OVL_MatRef (model_t *mod, int piece, int mat)
{
	ovl_matref_t	*r;
	ovl_mat_t		*om = &ovl.mats[mat];
	const ovl_piece_t	*pc = &ovl.pieces[piece];
	int				i;

	for (i = 0; i < ovl.nrefs; i++)
		if (ovl.refs[i].piece == piece && ovl.refs[i].mat == mat)
			return &ovl.refs[i];
	if (ovl.nrefs == ovl.refcap)
	{
		ovl.refcap = ovl.refcap ? ovl.refcap * 2 : 64;
		ovl.refs = (ovl_matref_t *)R_Realloc (ovl.refs, ovl.refcap * sizeof(ovl_matref_t), "OVL_MatRef");
	}
	r = &ovl.refs[ovl.nrefs];
	memset (r, 0, sizeof(*r));
	r->piece = piece;
	r->mat = mat;
	if (om->texture[0])
	{
		char	name[MAX_QPATH];

		Com_sprintf (name, sizeof(name), "textures/%s.tga", om->texture);
		kp_strlwr (name);
		for (i = 0; i < pc->numhide && !r->base; i++)
		{
			mtexinfo_t	*ti = mod->surfaces[ovl.hide[pc->firsthide + i]].texinfo;

			if (!(ti->flags & (SURF_SKY | SURF_WARP | SURF_TRANS33 | SURF_TRANS66)) && !Q_stricmp (ti->image->name, name))
				r->base = ti;
		}
		for (i = 0; i < mod->numtexinfo && !r->base; i++)
		{
			mtexinfo_t	*ti = &mod->texinfo[i];

			if (!(ti->flags & (SURF_SKY | SURF_WARP | SURF_TRANS33 | SURF_TRANS66)) && !Q_stricmp (ti->image->name, name))
				r->base = ti;
		}
		if (r->base)
			r->image = r->base->image;
		else
		{
			tex_spec_alpha = 1;			// the world's upload rule for a texinfo without the alpha / specular flags (Mod_LoadTexinfo)
			r->image = GL_FindImage (name, it_wall);
			tex_spec_alpha = 0;
			if (!r->image || r->image == r_notexture)
			{
				OVL_Refuse ("material '%s': texture %s not found", ovl.data->materials[mat].name ? ovl.data->materials[mat].name : "", name);
				return NULL;
			}
		}
	}
	else
	{
		const cgltf_image	*im = om->image >= 0 ? &ovl.data->images[om->image] : NULL;
		const char			*mname = ovl.data->materials[mat].name ? ovl.data->materials[mat].name : "";
		int					mul = om->mul[0] != 1 || om->mul[1] != 1 || om->mul[2] != 1 || om->mul[3] != 1;
		char				name[MAX_QPATH];

		if (!im || im->buffer_view || mul || om->emissive)
		{
			// decoded here: an embedded image, or the factor to multiply in, or the factor alone (a 4 x 4 image of the colour)
			int			w, h, i, k;
			const char	*reason = NULL;
			byte		*px;

			if (!im)
			{
				w = h = 4;
				px = (byte *)R_Malloc (w * h * 4, "OVL_MatRef");
				memset (px, 255, w * h * 4);
				Com_sprintf (name, sizeof(name), "%s#c%d", ovl.file, mat);
			}
			else if (im->buffer_view)
			{
				px = GL_DecodeImage ((const byte *)im->buffer_view->buffer->data + im->buffer_view->offset, (int)im->buffer_view->size, &w, &h, &reason);
				if (mul)
					Com_sprintf (name, sizeof(name), "%s#%d.m%d", ovl.file, om->image, mat);
				else
					Com_sprintf (name, sizeof(name), "%s#%d", ovl.file, om->image);
			}
			else if (im->uri && OVL_SafePath (im->uri) && !strstr (im->uri, "data:"))
			{
				Com_sprintf (name, sizeof(name), "maps/%s", im->uri);
				px = GL_DecodePath (name, &w, &h, &reason);
				Com_sprintf (name, sizeof(name), "maps/%s#m%d", im->uri, mat);
			}
			else
			{
				OVL_Refuse ("material '%s': the image is neither embedded nor a file beside the overlay", mname);
				return NULL;
			}
			if (!px)
			{
				OVL_Refuse ("material '%s': its image does not decode (%s)", mname, reason ? reason : "PNG or JPEG");
				return NULL;
			}
			if (mul)
				for (i = 0; i < w * h; i++)
					for (k = 0; k < 4; k++)
					{
						int		v = (int)(px[i * 4 + k] * om->mul[k] + 0.5f);

						px[i * 4 + k] = (byte)(v > 255 ? 255 : v);
					}
			tex_spec_alpha = 1;
			r->image = om->emissive ? GL_LoadDecodedEmissive (name, px, w, h) : GL_LoadDecodedWall (name, px, w, h);
			tex_spec_alpha = 0;
			free (px);
		}
		else if (im->uri && OVL_SafePath (im->uri) && !strstr (im->uri, "data:"))
		{
			Com_sprintf (name, sizeof(name), "maps/%s", im->uri);
			tex_spec_alpha = 1;
			r->image = GL_FindImage (name, it_wall);
			tex_spec_alpha = 0;
			if (!r->image || r->image == r_notexture)
			{
				OVL_Refuse ("material '%s': image %s not found", ovl.data->materials[mat].name ? ovl.data->materials[mat].name : "", name);
				return NULL;
			}
		}
		else
		{
			OVL_Refuse ("material '%s': the base colour image is neither embedded nor a file beside the overlay", ovl.data->materials[mat].name ? ovl.data->materials[mat].name : "");
			return NULL;
		}
	}
	if (r->base)
	{
		r->flags = r->base->flags;
		r->wmat = r->base->wmat;
	}
	else
	{
		// a texture the map does not use: the world material derived from no flags, then the texture's own .props (as Mod_LoadTexinfo)
		r->flags = 0;
		r->wmat = &ovl.wmats[ovl.nwmats++];
		RM_WorldMat (r->wmat, 0, (const rm_propset_t *)r->image->props);
		if (r->wmat->env == 2)
		{
			r->wmat->env_image = GL_FindImage (r->wmat->env_path, it_skin);
			if (!r->wmat->env_image || r->wmat->env_image == r_notexture)
			{
				r->wmat->env_image = NULL;
				r->wmat->env = 1;
			}
		}
	}
	if (om->relief)
	{
		// the relief normal map (the flat map for a material in the pass for its detail only), the detail tiles
		const char	*mname = ovl.data->materials[mat].name ? ovl.data->materials[mat].name : "";

		om->rmap = OVL_RMap (om->rnorm ? om->rimg : -1, om->rnorm ? om->rscale : 1.0f, mname, "normal texture");
		if (om->rmap < 0)
			return NULL;
		if (!om->rnorm)
			ovl.flatmap = om->rmap;
		if (om->dimg >= 0 && om->dcol < 0 && (om->dcol = OVL_DetailColour (om->dimg, mname)) < 0)
			return NULL;
		if (om->dnimg >= 0 && om->dnrm < 0 && (om->dnrm = OVL_RMap (om->dnimg, om->dnscale, mname, "detail normal texture")) < 0)
			return NULL;
	}
	if (om->alpha == RMW_ALPHA_MASK)
	{
		rm_wmat_t	*w = &ovl.wmats[ovl.nwmats++];

		*w = *r->wmat;
		w->alpha = RMW_ALPHA_MASK;
		w->alpha_value = om->cutoff;
		w->differs |= RMW_D_ALPHA;
		r->wmat = w;
	}
	else if (om->water)
	{
		// water: the translucent chain (R_DrawOverlaySurface), its opacity, its flow (the key, else the texture's flow speed)
		rm_wmat_t	*w = &ovl.wmats[ovl.nwmats++];

		if (om->ripple && !OVL_NormalImage (om, ovl.data->materials[mat].name ? ovl.data->materials[mat].name : ""))
			return NULL;

		*w = *r->wmat;
		w->alpha = RMW_ALPHA_BLEND;
		w->alpha_value = om->opacity;
		w->differs |= RMW_D_ALPHA;
		if (om->has_flow)
		{
			w->flow = om->flow;
			w->differs |= RMW_D_FLOW;
		}
		r->wmat = w;
	}
	ovl.nrefs++;
	return r;
}

// u, v gradient of an attribute over a triangle (in-plane), solving g.e1 = du1, g.e2 = du2, g.n = 0
static void OVL_Gradient (const double e1[3], const double e2[3], const double n[3], double du1, double du2, double g[3])
{
	double	a[3], b[3], D;
	int		i;

	// a = e2 x n, b = n x e1, D = n . (e1 x e2)
	a[0] = e2[1] * n[2] - e2[2] * n[1];
	a[1] = e2[2] * n[0] - e2[0] * n[2];
	a[2] = e2[0] * n[1] - e2[1] * n[0];
	b[0] = n[1] * e1[2] - n[2] * e1[1];
	b[1] = n[2] * e1[0] - n[0] * e1[2];
	b[2] = n[0] * e1[1] - n[1] * e1[0];
	D = n[0] * (e1[1] * e2[2] - e1[2] * e2[1]) + n[1] * (e1[2] * e2[0] - e1[0] * e2[2]) + n[2] * (e1[0] * e2[1] - e1[1] * e2[0]);
	for (i = 0; i < 3; i++)
		g[i] = (du1 * a[i] + du2 * b[i]) / D;
}

// the triangle (its centroid and front normal) lies on the given face:the face's plane within 1 unit of the centroid (the placement rule's "up to 1 unit
// behind"), the normals within about 8 degrees, the centroid inside the face's polygon (a face without area holds nothing)
static double OVL_TriArea (const float *a, const float *b, const float *c);

static int OVL_PointOnFace (model_t *model, int faceIndex, const vec3_t centroid, const double triNormal[3])
{
	const msurface_t	*face = &model->surfaces[faceIndex];
	const glpoly_t		*poly = face->polys;
	float				faceNormal[3], faceDist, edge[3], toPoint[3], cross[3], side;
	int					vert, axis, winding = 0;

	if (!poly || poly->next || (face->flags & SURF_DRAWTURB))
		return 0;

	// the face's plane, oriented to its visible side
	faceDist = face->plane->dist;
	VectorCopy (face->plane->normal, faceNormal);
	if (face->flags & SURF_PLANEBACK)
	{
		VectorNegate (faceNormal, faceNormal);
		faceDist = -faceDist;
	}
	if (faceNormal[0] * triNormal[0] + faceNormal[1] * triNormal[1] + faceNormal[2] * triNormal[2] < 0.99)
		return 0;
	if (fabs (DotProduct (centroid, faceNormal) - faceDist) > 1.01f)
		return 0;

	// inside every edge (on an edge's line counts as inside); a polygon without area holds nothing
	for (vert = 0; vert < poly->numverts; vert++)
	{
		const float	*from = poly->verts[vert];
		const float	*to = poly->verts[(vert + 1) % poly->numverts];

		for (axis = 0; axis < 3; axis++)
		{
			edge[axis] = to[axis] - from[axis];
			toPoint[axis] = centroid[axis] - from[axis];
		}
		CrossProduct (edge, toPoint, cross);
		side = DotProduct (cross, faceNormal);
		if (fabs (side) < 1e-3f)
			continue;
		if (!winding)
			winding = side > 0 ? 1 : -1;
		else if ((side > 0 ? 1 : -1) != winding)
			return 0;
	}
	return winding != 0;
}

/*
OVL_TriHost: the hidden face of the triangle's piece that the triangle lies on, -1 none. A triangle whose three corners are corners of one hidden
face is a piece of that face (however thin); when several faces have those corners (faces meet there, or a face has no area), the one it
lies on. Else the face it lies on (OVL_PointOnFace).
*/
static int OVL_TriHost (model_t *mod, const ovl_tri_t *t, const double n[3])
{
	const ovl_piece_t	*pc = &ovl.pieces[t->piece];
	vec3_t				c;
	int					h, k, cand[8], ncand = 0;

	for (k = 0; k < 3; k++)
		c[k] = (t->xyz[0][k] + t->xyz[1][k] + t->xyz[2][k]) / 3;
	for (h = 0; h < pc->numhide; h++)
	{
		const glpoly_t	*p = mod->surfaces[ovl.hide[pc->firsthide + h]].polys;
		int				v, corners = 0;

		if (!p || p->next)
			continue;
		for (v = 0; v < 3; v++)
		{
			for (k = 0; k < p->numverts && !VectorCompare ((float *)t->xyz[v], (float *)p->verts[k]); k++)
				;
			corners += k < p->numverts;
		}
		if (corners == 3 && ncand < 8)
		{
			double	ar = 0;

			for (v = 1; v < p->numverts - 1; v++)
				ar += OVL_TriArea (p->verts[0], p->verts[v], p->verts[v + 1]);
			if (ar > 1e-3)		// a face without area holds no triangle
				cand[ncand++] = ovl.hide[pc->firsthide + h];
		}
	}
	if (ncand == 1)
		return cand[0];
	if (ncand > 1)
	{
		// coplanar faces can share corners (overlapping faces, a face folded onto itself): the one whose texture mapping the triangle has
		int		bestf = -1;
		double	beste = 1e-3;

		for (k = 0; k < ncand; k++)
		{
			const mtexinfo_t	*ti = mod->surfaces[cand[k]].texinfo;
			double				err = 0;
			int					v, a;

			for (v = 0; v < 3; v++)
				for (a = 0; a < 2; a++)
				{
					double	st = (t->xyz[v][0] * ti->vecs[a][0] + t->xyz[v][1] * ti->vecs[a][1] + t->xyz[v][2] * ti->vecs[a][2] + ti->vecs[a][3])
						/ (a ? ti->image->height : ti->image->width);

					err = max (err, fabs (st - t->st[v][a]));
				}
			if (err < beste)
			{
				beste = err;
				bestf = cand[k];
			}
		}
		if (bestf >= 0)
			return bestf;
	}
	for (k = 0; k < ncand; k++)
		if (OVL_PointOnFace (mod, cand[k], c, n))
			return cand[k];
	if (ncand)
	{
		// a BSP face is not always planar (a fold of up to a few degrees): the candidate with the largest polygon
		int		bestf = -1;
		double	besta = 0;

		for (k = 0; k < ncand; k++)
		{
			const glpoly_t	*p = mod->surfaces[cand[k]].polys;
			double			ar = 0;
			int				v;

			for (v = 1; v < p->numverts - 1; v++)
				ar += OVL_TriArea (p->verts[0], p->verts[v], p->verts[v + 1]);
			if (ar > besta)
			{
				besta = ar;
				bestf = cand[k];
			}
		}
		if (bestf >= 0)
			return bestf;
	}
	for (h = 0; h < pc->numhide; h++)
		if (OVL_PointOnFace (mod, ovl.hide[pc->firsthide + h], c, n))
			return ovl.hide[pc->firsthide + h];
	return -1;
}

static int OVL_TriCmp (const void *a, const void *b)
{
	const ovl_tri_t	*x = &ovl.tris[*(const int *)a], *y = &ovl.tris[*(const int *)b];

	if (x->host != y->host)
		return x->host - y->host;
	if (x->piece != y->piece)
		return x->piece - y->piece;
	if (x->mat != y->mat)
		return x->mat - y->mat;
	return *(const int *)a - *(const int *)b;
}

static double OVL_TriArea (const float *a, const float *b, const float *c)
{
	double	e1[3], e2[3], x[3];
	int		k;

	for (k = 0; k < 3; k++)
	{
		e1[k] = (double)b[k] - a[k];
		e2[k] = (double)c[k] - a[k];
	}
	x[0] = e1[1] * e2[2] - e1[2] * e2[1];
	x[1] = e1[2] * e2[0] - e1[0] * e2[2];
	x[2] = e1[0] * e2[1] - e1[1] * e2[0];
	return 0.5 * sqrt (x[0] * x[0] + x[1] * x[1] + x[2] * x[2]);
}

// the attributes (s, t, lightmap s, t) of a vertex at exactly this position, from triangles t0 .. t1 of the sorted list (or the piece's degenerate
// triangles whose three vertices are all corners of the host); 0 none, -1 two different values (a seam: not a copy)
static int OVL_VertexAttribs (const int *idx, int t0, int t1, const float *pos, const glpoly_t *hp, int piece, int mat, float out[4])
{
	int		i, v, found = 0;

	for (i = t0; i < t1; i++)
	{
		const ovl_tri_t	*t = &ovl.tris[idx[i]];

		for (v = 0; v < 3; v++)
			if (VectorCompare ((float *)t->xyz[v], (float *)pos))
			{
				float	a[4] = { t->st[v][0], t->st[v][1], t->lm[v][0], t->lm[v][1] };

				if (found && memcmp (a, out, sizeof(a)))
					return -1;
				memcpy (out, a, sizeof(a));
				found = 1;
			}
	}
	if (found)
		return 1;
	for (i = 0; i < ovl.ntris; i++)
	{
		const ovl_tri_t	*t = &ovl.tris[i];
		int				k, corners = 0, at = -1;

		if (!t->degenerate || t->piece != piece || t->mat != mat)
			continue;
		for (v = 0; v < 3; v++)
		{
			for (k = 0; k < hp->numverts && !VectorCompare ((float *)t->xyz[v], (float *)hp->verts[k]); k++)
				;
			corners += k < hp->numverts;
			if (VectorCompare ((float *)t->xyz[v], (float *)pos))
				at = v;
		}
		if (corners == 3 && at >= 0)
		{
			out[0] = t->st[at][0];
			out[1] = t->st[at][1];
			out[2] = t->lm[at][0];
			out[3] = t->lm[at][1];
			return 1;
		}
	}
	return 0;
}

// the frame (normal, tangent, w) of a copy's vertex: the first corner at exactly this position among its triangles; 0 none
static int OVL_VertexFrame (const int *idx, int t0, int t1, const float *pos, float out[7])
{
	int		i, v;

	for (i = t0; i < t1; i++)
	{
		const ovl_tri_t	*t = &ovl.tris[idx[i]];

		for (v = 0; v < 3; v++)
			if (VectorCompare ((float *)t->xyz[v], (float *)pos))
			{
				memcpy (out, t->fr[v], 7 * sizeof(float));
				return 1;
			}
	}
	memset (out, 0, 7 * sizeof(float));
	return 0;
}

// the triangles idx[t0 .. t1) (one host, piece, material) are the host's polygon, cut into triangles: its vertices in the face's order, else 0
static int	ovl_mergefail[4];		// development counts: not corners, area, a seam, a corner without attributes

static int OVL_MergeCopy (model_t *mod, const int *idx, int t0, int t1, float *dv)
{
	int					j;
	const ovl_tri_t		*t = &ovl.tris[idx[t0]];
	const msurface_t	*h = &mod->surfaces[t->host];
	const glpoly_t		*hp = h->polys;
	double				area = 0, harea = 0;
	int					i, v, k;

	if (!hp || hp->numverts < 3 || hp->numverts > 64)
		return 0;
	for (i = t0; i < t1; i++)
	{
		const ovl_tri_t	*u = &ovl.tris[idx[i]];

		for (v = 0; v < 3; v++)
		{
			for (k = 0; k < hp->numverts && !VectorCompare ((float *)u->xyz[v], (float *)hp->verts[k]); k++)
				;
			if (k == hp->numverts)
			{
				ovl_mergefail[0]++;
				return 0;		// a vertex that is not a corner of the face: other geometry
			}
		}
		area += OVL_TriArea (u->xyz[0], u->xyz[1], u->xyz[2]);
	}
	for (k = 1; k < hp->numverts - 1; k++)
		harea += OVL_TriArea (hp->verts[0], hp->verts[k], hp->verts[k + 1]);
	if (fabs (area - harea) > 0.1 * harea + 1e-3)		// (BSP faces are not always planar: two fans of a folded face differ in area by a few %)
	{
		ovl_mergefail[1]++;
		if (r_overlay_diag && r_overlay_diag->value == 2)
		{
			int		q;

			R_Printf (PRINT_ALL, "ovldiag face %d: %d tris, area %.3f of %.3f:", t->host, t1 - t0, area, harea);
			for (q = t0; q < t1; q++)
				R_Printf (PRINT_ALL, " %d", idx[q]);
			R_Printf (PRINT_ALL, "%c", 10);
		}
		return 0;				// part of the face, or overlapping triangles
	}
	for (k = 0; k < hp->numverts; k++)
	{
		float	a[4];

		if ((j = OVL_VertexAttribs (idx, t0, t1, hp->verts[k], hp, t->piece, t->mat, a)) != 1)
		{
			ovl_mergefail[j < 0 ? 2 : 3]++;
			return 0;
		}
		VectorCopy (hp->verts[k], (dv + k * 7));
		memcpy (dv + k * 7 + 3, a, sizeof(a));
	}
	return hp->numverts;
}

/*
OVL_BuildSurfaces: Mod_LoadFaces, after the BSP faces (texinfo, faces and their polygons are loaded). The surfaces are complete except the page
number. Polygons: the triangles of a piece that lie on one hidden face and are that face's whole polygon, vertex for vertex, are drawn as the
face's own fan (its vertex order): the same pixels as the face (a planar polygon's attributes are affine, so only the triangulation's rounding
could differ). Every other triangle is a surface of its own.
*/
void OVL_BuildSurfaces (model_t *mod, int count)
{
	int			i, j, v, k, nsamp = 0, wcap, npolys = 0, ndv = 0, *idx, polybytes = 0, pofs = 0;
	ovl_poly_t	*polys;
	float		*dv, *dfr = NULL;		// dfr: the frame of each vertex of dv (7 floats) when a material has relief

	if (!ovl.model || ovl.model != mod || mod->surfaces != ovl.surfarray)
		return;
	if (!r_overlay_diag)
		r_overlay_diag = ri.Cvar_Get ("r_overlay_diag", "0", 0);
	if (!r_overlay_relief)
	{
		r_overlay_relief = ri.Cvar_Get ("r_overlay_relief", "1", 0);
		r_overlay_reliefmax = ri.Cvar_Get ("r_overlay_reliefmax", "2048", 0);
		r_overlay_detail = ri.Cvar_Get ("r_overlay_detail", "1", 0);
	}

	// hosts
	for (i = 0; i < ovl.ntris; i++)
	{
		ovl_tri_t	*t = &ovl.tris[i];
		double		e1[3], e2[3], n[3], len;

		if (t->degenerate)
			continue;
		for (k = 0; k < 3; k++)
		{
			e1[k] = (double)t->xyz[1][k] - t->xyz[0][k];
			e2[k] = (double)t->xyz[2][k] - t->xyz[0][k];
		}
		n[0] = e1[1] * e2[2] - e1[2] * e2[1];
		n[1] = e1[2] * e2[0] - e1[0] * e2[2];
		n[2] = e1[0] * e2[1] - e1[1] * e2[0];
		len = sqrt (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		for (k = 0; k < 3; k++)
			n[k] /= len;
		t->host = OVL_TriHost (mod, t, n);
	}

	// polygons: copies of hidden faces, else single triangles
	idx = (int *)R_Malloc (ovl.ntris * sizeof(int), "OVL_BuildSurfaces");
	for (i = j = 0; i < ovl.ntris; i++)
		if (!ovl.tris[i].degenerate)
			idx[j++] = i;
	qsort (idx, j, sizeof(int), OVL_TriCmp);
	polys = (ovl_poly_t *)R_Calloc (j, sizeof(ovl_poly_t), "OVL_BuildSurfaces");
	dv = (float *)R_Malloc ((size_t)j * 3 * 7 * sizeof(float) + 64 * 7 * sizeof(float), "OVL_BuildSurfaces");
	for (i = 0; i < ovl.nmats; i++)
		if (ovl.mats[i].relief)
		{
			dfr = (float *)R_Calloc ((size_t)j * 3 * 7 + 64 * 7, sizeof(float), "OVL_BuildSurfaces");
			break;
		}
	for (i = 0; i < j; )
	{
		const ovl_tri_t	*t = &ovl.tris[idx[i]];
		int				e = i + 1, n = 0;

		while (e < j && ovl.tris[idx[e]].host == t->host && ovl.tris[idx[e]].piece == t->piece && ovl.tris[idx[e]].mat == t->mat)
			e++;
		if (t->host >= 0 && ndv + 64 <= j * 3)
			n = OVL_MergeCopy (mod, idx, i, e, dv + ndv * 7);
		if (n)
		{
			ovl_poly_t	*p = &polys[npolys++];

			if (dfr && ovl.mats[t->mat].relief)
				for (k = 0; k < n; k++)
					OVL_VertexFrame (idx, i, e, dv + (ndv + k) * 7, dfr + (ndv + k) * 7);
			p->piece = t->piece;
			p->mat = t->mat;
			p->host = t->host;
			p->nv = n;
			p->firstv = ndv;
			p->copy = 1;
			p->tri = idx[i];
			ndv += n;
			ovl.ncopies++;
		}
		else
		{
			for (; i < e; i++)
			{
				static const int	order[3] = { 0, 2, 1 };		// the engine's polygons run clockwise around the front, glTF's counter-clockwise
				const ovl_tri_t		*u = &ovl.tris[idx[i]];
				ovl_poly_t			*p = &polys[npolys++];

				p->piece = u->piece;
				p->mat = u->mat;
				p->host = u->host;
				p->nv = 3;
				p->firstv = ndv;
				p->tri = idx[i];
				for (v = 0; v < 3; v++, ndv++)
				{
					int		w = order[v];

					VectorCopy (u->xyz[w], (dv + ndv * 7));
					dv[ndv * 7 + 3] = u->st[w][0];
					dv[ndv * 7 + 4] = u->st[w][1];
					dv[ndv * 7 + 5] = u->lm[w][0];
					dv[ndv * 7 + 6] = u->lm[w][1];
					if (dfr)
						memcpy (dfr + ndv * 7, u->fr[w], 7 * sizeof(float));
				}
			}
		}
		i = e;
	}
	free (idx);

	ovl.surfs = mod->surfaces + count;
	ovl.nsurfs = npolys;
	wcap = ovl.nmats * ovl.npieces * 2 + 2;
	if (wcap > 2 * ovl.ntris + 2)
		wcap = 2 * ovl.ntris + 2;
	ovl.wmats = (rm_wmat_t *)R_Calloc (wcap, sizeof(rm_wmat_t), "OVL_BuildSurfaces");
	ovl.texinfos = (mtexinfo_t *)R_Calloc (npolys, sizeof(mtexinfo_t), "OVL_BuildSurfaces");
	ovl.planes = (cplane_t *)R_Calloc (npolys, sizeof(cplane_t), "OVL_BuildSurfaces");
	ovl.info = (ovl_sinfo_t *)R_Calloc (npolys, sizeof(ovl_sinfo_t), "OVL_BuildSurfaces");
	for (i = 0; i < npolys; i++)
		polybytes += (int)sizeof(glpoly_t) + (polys[i].nv > 4 ? (polys[i].nv - 4) * VERTEXSIZE * (int)sizeof(float) : 0);
	ovl.polys = (byte *)R_Calloc (polybytes, 1, "OVL_BuildSurfaces");
	ovl.facehost = (int *)R_Malloc (mod->numsurfaces * sizeof(int), "OVL_BuildSurfaces");
	ovl.hostnext = (int *)R_Malloc (npolys * sizeof(int), "OVL_BuildSurfaces");
	if (dfr)
	{
		// the relief surfaces' vertices (their light indices come in OVL_Finish)
		int		nrv = 0;

		for (i = 0; i < npolys; i++)
			if (ovl.mats[polys[i].mat].relief && (polys[i].copy || ovl.tris[polys[i].tri].fr[0][6] != 0))
				nrv += polys[i].nv;
		ovl.rvert = (byte *)R_Malloc ((size_t)nrv * OVL_RSTRIDE + 1, "OVL_BuildSurfaces");
		ovl.rfirst = (int *)R_Malloc ((size_t)npolys * sizeof(int), "OVL_BuildSurfaces");
		memset (ovl.rfirst, 255, (size_t)npolys * sizeof(int));
	}
	memset (ovl.facehost, 255, mod->numsurfaces * sizeof(int));
	for (i = 0; i < ovl.nmats; i++)
		if (ovl.mats[i].ripple)
		{
			// the tangent frames and light lists of rippled water
			ovl.wframe = (float *)R_Calloc ((size_t)npolys * 9, sizeof(float), "OVL_BuildSurfaces");
			ovl.wlist = (short *)R_Malloc ((size_t)npolys * OVL_WLIGHTS * sizeof(short), "OVL_BuildSurfaces");
			memset (ovl.wlist, 255, (size_t)npolys * OVL_WLIGHTS * sizeof(short));
			break;
		}

	// pass 1: lightmap rectangles (the sample count is known before the samples are copied)
	for (i = 0; i < npolys; i++)
	{
		ovl_poly_t		*pp = &polys[i];
		ovl_piece_t		*pc = &ovl.pieces[pp->piece];
		ovl_page_t		*pg = &ovl.pages[pc->page];
		msurface_t		*s = &ovl.surfs[i];
		float			mn[2] = { 1e30f, 1e30f }, mx[2] = { -1e30f, -1e30f };
		int				smax, tmax;

		if (!pc->lit || ovl.mats[pp->mat].unlit)
		{
			s->light_s = s->light_t = 0;
			s->extents[0] = s->extents[1] = 0;
			continue;
		}
		for (v = 0; v < pp->nv; v++)
		{
			const float	*w = dv + (pp->firstv + v) * 7;
			float		tu = w[5] * pg->w, tv = w[6] * pg->h;

			mn[0] = min (mn[0], tu); mx[0] = max (mx[0], tu);
			mn[1] = min (mn[1], tv); mx[1] = max (mx[1], tv);
		}
		// the texels the bilinear filter reads between the vertices (centres at k + 0.5; a footprint weight below 1e-4 texel is none)
		s->light_s = (int)floor (mn[0] - 0.5f + 1e-4f);
		s->light_t = (int)floor (mn[1] - 0.5f + 1e-4f);
		smax = (int)ceil (mx[0] - 0.5f - 1e-4f);
		tmax = (int)ceil (mx[1] - 0.5f - 1e-4f);
		if (s->light_s < 0) s->light_s = 0;
		if (s->light_t < 0) s->light_t = 0;
		if (smax > pg->w - 1) smax = pg->w - 1;
		if (tmax > pg->h - 1) tmax = pg->h - 1;
		if (smax < s->light_s) smax = s->light_s;
		if (tmax < s->light_t) tmax = s->light_t;
		smax = smax - s->light_s + 1;
		tmax = tmax - s->light_t + 1;
		if (pp->copy)
		{
			// a copy keeps its face's rectangle when that holds its own: the face's extents can take a texel row the vertices miss by a
			// rounding (CalcSurfaceExtents), and a copy that reads the same texels as the face can draw from the face's page
			const msurface_t	*h = &mod->surfaces[pp->host];
			int					hs = (h->extents[0] >> 4) + 1, ht = (h->extents[1] >> 4) + 1;

			if (h->light_s <= s->light_s && h->light_t <= s->light_t && h->light_s + hs >= s->light_s + smax && h->light_t + ht >= s->light_t + tmax
				&& h->light_s + hs <= pg->w && h->light_t + ht <= pg->h)
			{
				s->light_s = h->light_s;
				s->light_t = h->light_t;
				smax = hs;
				tmax = ht;
			}
		}
		s->extents[0] = (short)((smax - 1) * 16);
		s->extents[1] = (short)((tmax - 1) * 16);
		nsamp += smax * tmax * 3 * pc->nstyles;
	}
	ovl.samples = (byte *)R_Malloc ((size_t)nsamp + 1, "OVL_BuildSurfaces");
	nsamp = 0;

	for (i = 0; i < npolys; i++)
	{
		ovl_poly_t		*pp = &polys[i];
		const float		*pv = dv + pp->firstv * 7;
		ovl_piece_t		*pc = &ovl.pieces[pp->piece];
		ovl_page_t		*pg = &ovl.pages[pc->page];
		msurface_t		*s = &ovl.surfs[i];
		mtexinfo_t		*ti = &ovl.texinfos[i];
		cplane_t		*pl = &ovl.planes[i];
		glpoly_t		*p = (glpoly_t *)(ovl.polys + pofs);
		ovl_matref_t	*r = OVL_MatRef (mod, pp->piece, pp->mat);
		ovl_sinfo_t		*in = &ovl.info[i];
		double			e1[3], e2[3], n[3], len, g[3], best = -1;
		int				smax = (s->extents[0] >> 4) + 1, tmax = (s->extents[1] >> 4) + 1, a0 = 0, a1 = 1, a2 = 2;
		int				lit = pc->lit && !ovl.mats[pp->mat].unlit;		// an unlit material draws from the white page, no samples

		if (!r)
		{
			free (polys);
			free (dv);
			free (dfr);
			OVL_Fail ();
			mod->numovlsurfaces = 0;
			return;
		}
		in->page = ovl.mats[pp->mat].unlit ? ovl.whitepage : pc->page;
		in->mat = pp->mat;
		if (ovl.mats[pp->mat].unlit)
			ovl.nunlit++;
		if (ovl.mats[pp->mat].water)
			ovl.nwater++;
		if (ovl.mats[pp->mat].ripple)
			ovl.nripple++;
		pofs += (int)sizeof(glpoly_t) + (pp->nv > 4 ? (pp->nv - 4) * VERTEXSIZE * (int)sizeof(float) : 0);
		if (!pc->numsurfs)
			pc->firstsurf = i;
		pc->numsurfs++;
		in->piece = pp->piece;
		in->host = pp->host;
		in->copy = pp->copy;
		if (pp->host >= 0)
		{
			ovl.nhosted++;
			ovl.hostnext[i] = ovl.facehost[pp->host];
			ovl.facehost[pp->host] = i;
		}

		// the polygon's widest fan triangle (the engine's order is clockwise around the front: the front normal is (v2 - v0) x (v1 - v0))
		for (k = 1; k < pp->nv - 1; k++)
		{
			double	ar = OVL_TriArea (pv, pv + k * 7, pv + (k + 1) * 7);

			if (ar > best)
			{
				best = ar;
				a1 = k;
				a2 = k + 1;
			}
		}
		for (k = 0; k < 3; k++)
		{
			e1[k] = (double)pv[a2 * 7 + k] - pv[a0 * 7 + k];
			e2[k] = (double)pv[a1 * 7 + k] - pv[a0 * 7 + k];
		}
		n[0] = e1[1] * e2[2] - e1[2] * e2[1];
		n[1] = e1[2] * e2[0] - e1[0] * e2[2];
		n[2] = e1[0] * e2[1] - e1[1] * e2[0];
		len = sqrt (n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
		for (k = 0; k < 3; k++)
			n[k] /= len;
		s->flags = SURF_OVERLAY;
		if (pp->copy)
		{
			// the face's own plane (a copy has the face's vertices)
			const msurface_t	*h = &mod->surfaces[pp->host];

			s->plane = h->plane;
			s->flags |= h->flags & SURF_PLANEBACK;
		}
		else
		{
			for (k = 0; k < 3; k++)
				pl->normal[k] = (float)n[k];
			pl->dist = (float)(n[0] * pv[0] + n[1] * pv[1] + n[2] * pv[2]);
			pl->type = fabs (n[0]) == 1 ? PLANE_X : fabs (n[1]) == 1 ? PLANE_Y : fabs (n[2]) == 1 ? PLANE_Z : PLANE_ANYZ;
			pl->signbits = (byte)((pl->normal[0] < 0) | ((pl->normal[1] < 0) << 1) | ((pl->normal[2] < 0) << 2));
			s->plane = pl;
		}

		// rippled water's tangent frame in world space: T along +s of TEXCOORD_0, B along -t (glTF's +Y of a normal map is up in
		// the image, t grows down), N the front normal. Each orthogonalised against N (the piece is flat; assumed enough for a water plane)
		if (ovl.mats[pp->mat].ripple)
		{
			float	*f = ovl.wframe + (size_t)i * 9;

			for (k = 0; k < 2; k++)
			{
				double	u0 = pv[a0 * 7 + 3 + k], du1 = pv[a2 * 7 + 3 + k] - u0, du2 = pv[a1 * 7 + 3 + k] - u0, dn, gl;
				int		c;

				OVL_Gradient (e1, e2, n, du1, du2, g);
				dn = g[0] * n[0] + g[1] * n[1] + g[2] * n[2];
				for (c = 0; c < 3; c++)
					g[c] -= dn * n[c];
				gl = sqrt (g[0] * g[0] + g[1] * g[1] + g[2] * g[2]);
				for (c = 0; c < 3; c++)
					f[k * 3 + c] = gl > 1e-12 ? (float)((k ? -g[c] : g[c]) / gl) : 0;
			}
			for (k = 0; k < 3; k++)
				f[6 + k] = (float)n[k];
		}

		// the relief vertices: the polygon's own position and TEXCOORD_0 floats (the pass must hit the same depth), the frame of the
		// file (a corner without one, e.g. of a degenerate triangle, takes the plane's normal and the TEXCOORD_0 gradient)
		if (ovl.rfirst && ovl.mats[pp->mat].relief && (pp->copy || ovl.tris[pp->tri].fr[0][6] != 0))
		{
			const float	*vf = dfr + pp->firstv * 7;
			float		gt[3] = { 0, 0, 0 }, gb[3] = { 0, 0, 0 };

			for (k = 0; k < 2; k++)
			{
				double	u0 = pv[a0 * 7 + 3 + k], du1 = pv[a2 * 7 + 3 + k] - u0, du2 = pv[a1 * 7 + 3 + k] - u0;
				int		c;

				OVL_Gradient (e1, e2, n, du1, du2, g);
				for (c = 0; c < 3; c++)
					(k ? gb : gt)[c] = (float)(k ? -g[c] : g[c]);		// +s, and up the image (-t)
			}
			ovl.rfirst[i] = ovl.nrvert;
			ovl.nrelief++;
			if (ovl.mats[pp->mat].detail)
				ovl.ndetail++;
			for (v = 0; v < pp->nv; v++, ovl.nrvert++)
			{
				byte	*o = ovl.rvert + (size_t)ovl.nrvert * OVL_RSTRIDE;
				float	f[12];

				memcpy (f, pv + v * 7, 5 * sizeof(float));
				if ((vf[v * 7] == 0 && vf[v * 7 + 1] == 0 && vf[v * 7 + 2] == 0) || vf[v * 7 + 6] == 0)
				{
					float	tl, bx[3];

					for (k = 0; k < 3; k++)
						f[5 + k] = (float)n[k];
					tl = (float)sqrt (DotProduct (gt, gt));
					for (k = 0; k < 3; k++)
						f[8 + k] = tl > 1e-12f ? gt[k] / tl : (k == 0);
					CrossProduct (f + 5, f + 8, bx);
					f[11] = DotProduct (bx, gb) < 0 ? -1.0f : 1.0f;
				}
				else
					memcpy (f + 5, vf + v * 7, 7 * sizeof(float));
				memset (o, 0, 28);
				memcpy (o + 28, f + 5, 7 * sizeof(float));
				memset (o + 56, 255, 8);
			}
		}

		// texinfo: the material, and the lightmap's texture-space vectors (R_AddDynamicLights, lightpaint, the world shader's in-plane distance):
		// 16 x the lightmap texel gradient, so local - 16 s is 16 x the distance to texel s's centre, as for a BSP face
		ti->flags = r->flags;
		ti->image = r->image;
		ti->wmat = r->wmat;
		ti->next = r->base ? r->base->next : NULL;
		ti->numframes = r->base ? r->base->numframes : 1;
		s->texturemins[0] = s->texturemins[1] = 0;
		if (lit)
		{
			for (k = 0; k < 2; k++)
			{
				double	sz = k ? pg->h : pg->w;
				double	u0 = pv[a0 * 7 + 5 + k] * sz, du1 = pv[a2 * 7 + 5 + k] * sz - u0, du2 = pv[a1 * 7 + 5 + k] * sz - u0;
				double	c;
				int		org = k ? s->light_t : s->light_s;

				OVL_Gradient (e1, e2, n, du1, du2, g);
				c = u0 - (g[0] * pv[a0 * 7] + g[1] * pv[a0 * 7 + 1] + g[2] * pv[a0 * 7 + 2]);
				ti->vecs[k][0] = (float)(16 * g[0]);
				ti->vecs[k][1] = (float)(16 * g[1]);
				ti->vecs[k][2] = (float)(16 * g[2]);
				ti->vecs[k][3] = (float)(16 * (c - org - 0.5));
			}
		}
		else
		{
			// no lightmap: an in-plane basis in world units (dynamic lights fall off as on a texture of scale 1)
			double	a[3] = { 0, 0, 0 }, b[3];

			a[fabs (n[2]) > 0.7 ? 0 : 2] = 1;
			b[0] = n[1] * a[2] - n[2] * a[1];
			b[1] = n[2] * a[0] - n[0] * a[2];
			b[2] = n[0] * a[1] - n[1] * a[0];
			len = sqrt (b[0] * b[0] + b[1] * b[1] + b[2] * b[2]);
			for (k = 0; k < 3; k++)
				b[k] /= len;
			a[0] = b[1] * n[2] - b[2] * n[1];
			a[1] = b[2] * n[0] - b[0] * n[2];
			a[2] = b[0] * n[1] - b[1] * n[0];
			for (k = 0; k < 3; k++)
			{
				ti->vecs[0][k] = (float)a[k];
				ti->vecs[1][k] = (float)b[k];
			}
		}
		s->texinfo = ti;
		if (pp->copy && lit && ovl.mats[pp->mat].alpha == RMW_ALPHA_OPAQUE)
		{
			// a copy that shows the face's image on the face's lightmap rectangle with the face's lightmap mapping (within 1/100 texel at the
			// corners): it takes the face's texinfo (flags, world material, animation, the exact vectors) and texture origin
			const msurface_t	*h = &mod->surfaces[pp->host];
			const mtexinfo_t	*ht = h->texinfo;
			int					same = ht->image == r->image && h->light_s == s->light_s && h->light_t == s->light_t
				&& h->extents[0] == s->extents[0] && h->extents[1] == s->extents[1] && !(ht->flags & (SURF_SKY | SURF_WARP | SURF_TRANS33 | SURF_TRANS66));

			for (v = 0; v < pp->nv && same; v++)
				for (k = 0; k < 2 && same; k++)
				{
					const float	*w = pv + v * 7;
					double		mine = w[0] * ti->vecs[k][0] + w[1] * ti->vecs[k][1] + w[2] * ti->vecs[k][2] + ti->vecs[k][3];
					double		face = w[0] * ht->vecs[k][0] + w[1] * ht->vecs[k][1] + w[2] * ht->vecs[k][2] + ht->vecs[k][3] - h->texturemins[k];

					if (fabs (mine - face) > 0.16)
						same = 0;
				}
			if (!same && r_overlay_diag->value == 2)
				R_Printf (PRINT_ALL, "ovldiag copy of %d: image %d rect %d,%d/%d,%d ext %d,%d/%d,%d flags %x%c", pp->host, ht->image == r->image,
					h->light_s, h->light_t, s->light_s, s->light_t, h->extents[0], h->extents[1], s->extents[0], s->extents[1], ht->flags, 10);
			if (same)
			{
				s->texinfo = (mtexinfo_t *)ht;
				s->texturemins[0] = h->texturemins[0];
				s->texturemins[1] = h->texturemins[1];
			}
		}

		// polygon: the 7 floats of the engine
		p->numverts = pp->nv;
		for (v = 0; v < pp->nv; v++)
			memcpy (p->verts[v], pv + v * 7, 7 * sizeof(float));
		s->polys = p;
		memcpy (s->styles, pc->styles, 4);
		if (lit)
		{
			byte	*dst = ovl.samples + nsamp;

			for (k = 0; k < pc->nstyles; k++)
			{
				const ovl_lmfile_t	*f = &ovl.lm[ovl.pages[pc->page].file[k]];
				int					y;

				for (y = 0; y < tmax; y++, dst += smax * 3)
					memcpy (dst, f->rgb + ((size_t)(s->light_t + y) * f->w + s->light_s) * 3, smax * 3);
			}
			s->samples = ovl.samples + nsamp;
			nsamp += smax * tmax * 3 * pc->nstyles;
			if (smax * tmax > OVL_CPU_TEXELS)
			{
				s->flags |= SURF_OVL_GPU;
				ovl.ngpu++;
			}
		}
		else
		{
			s->samples = NULL;
			s->styles[0] = 0;
			s->styles[1] = s->styles[2] = s->styles[3] = 255;
		}
		s->lightmaptexturenum = 0;		// OVL_BuildPages

		// A copy with the face's texinfo, lightmap rectangle, styles and samples (byte for byte) is the face: it draws from the face's own
		// lightmap page (the same texels; its own page would hold the same values), so it lands in the face's bucket and the draw order of
		// the original is kept where faces meet (MSAA samples at a T-junction go to the surface drawn last).
		if (pp->copy && r_overlay_diag->value == 2)
		{
			const msurface_t	*h = &mod->surfaces[pp->host];

			if (s->texinfo != h->texinfo)
				ovl.aliasfail[0]++;
			else if (!h->samples || !s->samples)
				ovl.aliasfail[1]++;
			else if (memcmp (h->styles, s->styles, 4))
				ovl.aliasfail[2]++;
			else if (h->light_s != s->light_s || h->light_t != s->light_t || h->extents[0] != s->extents[0] || h->extents[1] != s->extents[1])
				ovl.aliasfail[3]++;
			else if (memcmp (h->samples, s->samples, smax * tmax * 3 * pc->nstyles))
				ovl.aliasfail[4]++;
		}
		if (pp->copy && s->texinfo == mod->surfaces[pp->host].texinfo && !(r_overlay_diag->value == 5))
		{
			const msurface_t	*h = &mod->surfaces[pp->host];

			if (h->samples && s->samples && !memcmp (h->styles, s->styles, 4) && h->light_s == s->light_s && h->light_t == s->light_t
				&& h->extents[0] == s->extents[0] && h->extents[1] == s->extents[1] && !memcmp (h->samples, s->samples, smax * tmax * 3 * pc->nstyles)
				&& h->lightmaptexturenum > 0)
			{
				in->alias = 1;
				s->lightmaptexturenum = h->lightmaptexturenum;
				ovl.naliases++;
			}
		}

		// bounds
		for (k = 0; k < 3; k++)
		{
			in->mins[k] = 1e30f;
			in->maxs[k] = -1e30f;
			for (v = 0; v < pp->nv; v++)
			{
				in->mins[k] = min (in->mins[k], pv[v * 7 + k]);
				in->maxs[k] = max (in->maxs[k], pv[v * 7 + k]);
			}
		}
	}
	free (polys);
	free (dv);
	free (dfr);
	mod->numovlsurfaces = ovl.nsurfs;
	memcpy (ovl.mergefail, ovl_mergefail, sizeof(ovl_mergefail));
	memset (ovl_mergefail, 0, sizeof(ovl_mergefail));
}

// the combined static lightmap of a surface into its page (R_BuildLightMap, in tiles when the rectangle is larger than its buffer)
static void OVL_Combine (msurface_t *s, byte *page, int W)
{
	int		smax = (s->extents[0] >> 4) + 1, tmax = (s->extents[1] >> 4) + 1;
	int		x0, y0, k, y, nst;
	byte	tile[4 * 16 * 16 * 3];
	msurface_t	t;

	if (smax * tmax <= OVL_CPU_TEXELS)
	{
		R_BuildLightMap (s, page + ((size_t)s->light_t * W + s->light_s) * 4, W * 4);
		return;
	}
	for (nst = 0; nst < 4 && s->styles[nst] != 255; nst++)
		;
	for (y0 = 0; y0 < tmax; y0 += 16)
		for (x0 = 0; x0 < smax; x0 += 16)
		{
			int		tw = min (16, smax - x0), th = min (16, tmax - y0);

			t = *s;
			t.extents[0] = (short)((tw - 1) * 16);
			t.extents[1] = (short)((th - 1) * 16);
			for (k = 0; k < nst; k++)
				for (y = 0; y < th; y++)
					memcpy (tile + (k * tw * th + y * tw) * 3, s->samples + ((size_t)k * smax * tmax + (size_t)(y0 + y) * smax + x0) * 3, tw * 3);
			t.samples = tile;
			R_BuildLightMap (&t, page + ((size_t)(s->light_t + y0) * W + s->light_s + x0) * 4, W * 4);
		}
}

/*
OVL_BuildPages: GL_EndBuildingLightmaps, after the last BSP page was uploaded (r_newrefdef.lightstyles are still the base styles of
GL_BeginBuildingLightmaps, so the combined pages are made exactly as the BSP's).
*/
void OVL_BuildPages (model_t *mod)
{
	int		p, i, total;

	if (!ovl.model || ovl.model != mod || !mod->numovlsurfaces)
		return;
	ovl.firstpage = LM_NumPages ();
	total = ovl.firstpage + ovl.npages;
	if (!(kp_extlimits_world && kp_extlimits_world->value != 0) && total > 128)
	{
		OVL_Refuse ("the map has %d lightmap pages and the overlay %d: more than 128", ovl.firstpage - 1, ovl.npages);
		OVL_Fail ();
		mod->numovlsurfaces = 0;
		return;
	}
	for (i = 0; i < ovl.nsurfs; i++)
	{
		msurface_t	*s = &ovl.surfs[i];

		if (!ovl.info[i].alias)
			s->lightmaptexturenum = ovl.firstpage + ovl.info[i].page;
		R_SetCacheState (s);
	}
	for (p = 0; p < ovl.npages; p++)
	{
		ovl_page_t	*pg = &ovl.pages[p];
		byte		*buf = (byte *)R_Calloc ((size_t)pg->w * pg->h, 4, "OVL_BuildPages");

		for (i = 0; i < ovl.nsurfs; i++)
			if (ovl.surfs[i].lightmaptexturenum == ovl.firstpage + p)
				OVL_Combine (&ovl.surfs[i], buf, pg->w);
		LM_UploadOverlayPage (ovl.firstpage + p, pg->w, pg->h, buf);
		free (buf);
	}
}

int OVL_NumPages (model_t *mod)
{
	return ovl.model && ovl.model == mod && mod->numovlsurfaces ? ovl.npages : 0;
}

// the raw style-slot image of overlay page p, slot k, as RGBA8 (malloc'd; the caller frees), NULL: an empty slot
byte *OVL_SlotImage (int p, int k, int *w, int *h)
{
	ovl_page_t	*pg = &ovl.pages[p];
	byte		*out;
	int			i;

	*w = pg->w;
	*h = pg->h;
	if (pg->white)
	{
		if (k)
			return NULL;
		out = (byte *)R_Malloc (4, "OVL_SlotImage");
		out[0] = out[1] = out[2] = out[3] = 255;
		return out;
	}
	if (pg->file[k] < 0)
		return NULL;
	out = (byte *)R_Malloc ((size_t)pg->w * pg->h * 4, "OVL_SlotImage");
	for (i = 0; i < pg->w * pg->h; i++)
	{
		out[i * 4 + 0] = ovl.lm[pg->file[k]].rgb[i * 3 + 0];
		out[i * 4 + 1] = ovl.lm[pg->file[k]].rgb[i * 3 + 1];
		out[i * 4 + 2] = ovl.lm[pg->file[k]].rgb[i * 3 + 2];
		out[i * 4 + 3] = 255;
	}
	return out;
}

// the leaves of model 0 a box touches (solid leaves left out)
static void OVL_BoxLeafs (model_t *mod, mnode_t *node, const float *mins, const float *maxs, int *cap)
{
	while (node->contents == -1)
	{
		int		side = BoxOnPlaneSide ((float *)mins, (float *)maxs, node->plane);

		if (side == 1)
			node = node->children[0];
		else if (side == 2)
			node = node->children[1];
		else
		{
			OVL_BoxLeafs (mod, node->children[0], mins, maxs, cap);
			node = node->children[1];
		}
	}
	if (node->contents == CONTENTS_SOLID || ((mleaf_t *)node)->cluster < 0)
		return;
	if (ovl.nleafs == *cap)
	{
		*cap = *cap ? *cap * 2 : 8192;
		ovl.leafs = (int *)R_Realloc (ovl.leafs, *cap * sizeof(int), "OVL_BoxLeafs");
	}
	ovl.leafs[ovl.nleafs++] = (int)((mleaf_t *)node - mod->leafs);
}

// a leaf into the list of the surface being built (from ovl.leafs[first]), once
static void OVL_AddLeaf (int leaf, int first, int *cap)
{
	int		k;

	for (k = first; k < ovl.nleafs; k++)
		if (ovl.leafs[k] == leaf)
			return;
	if (ovl.nleafs == *cap)
	{
		*cap = *cap ? *cap * 2 : 8192;
		ovl.leafs = (int *)R_Realloc (ovl.leafs, *cap * sizeof(int), "OVL_AddLeaf");
	}
	ovl.leafs[ovl.nleafs++] = leaf;
}

// the distance between two boxes (0 when they touch or overlap)
static float OVL_BoxDist (const float *amn, const float *amx, const float *bmn, const float *bmx)
{
	double	d2 = 0;
	int		k;

	for (k = 0; k < 3; k++)
	{
		double	gap = max (bmn[k] - amx[k], amn[k] - bmx[k]);

		if (gap > 0)
			d2 += gap * gap;
	}
	return (float)sqrt (d2);
}

/*
OVL_SeenThrough: the leaves of the hidden faces a surface is seen through. The placement rule puts walls up to 8 units BEHIND the old plane and
lets out-of-reach geometry (vault crowns, shaft sleeves) sit anywhere behind the old surfaces: such a surface is inside solid, in no leaf of its
own, and is seen only through the hole a hidden face leaves. A hidden face is drawn from the leaves that list it (marksurfaces); the surfaces
behind it become visible exactly when those leaves are, so they take those leaves: the PVS and area bits still cull them, and no surface gets a
leaf of a room that does not see one of the faces it replaces. Candidates: the piece's own hidden faces (its surfaces stand in for them, wherever
the box lies), else, for a surface inside solid, all hidden faces of the overlay (a lamp or hose sunk into a replaced wall shows through that
wall's hole; with no hidden face it is covered by the 1999 surfaces and is never seen). Of the candidates the nearest one (box distance) and all
within OVL_HIDE_NEAR of it: a surface far behind its faces (a crown 28+ units above the old ceiling) takes the faces under it, and the faces
around them, through which it is seen at an angle. Assumed: "near the faces it replaces" stands for "seen through them" (no ray test).
*/
static int OVL_SeenThrough (model_t *mod, const ovl_sinfo_t *in, const int *cand, int ncand, const int *hidx, const int *fleaf, const float *fbox,
	int first, int *cap)
{
	float	dmin = 1e30f;
	int		c, k, n = 0;

	for (c = 0; c < ncand; c++)
	{
		int		h = hidx[cand[c]];
		float	d;

		if (h < 0 || fleaf[h] == fleaf[h + 1])
			continue;
		d = OVL_BoxDist (in->mins, in->maxs, fbox + h * 6, fbox + h * 6 + 3);
		if (d < dmin)
			dmin = d;
	}
	if (dmin >= 1e30f)
		return 0;
	for (c = 0; c < ncand; c++)
	{
		int		h = hidx[cand[c]];

		if (h < 0 || fleaf[h] == fleaf[h + 1] || OVL_BoxDist (in->mins, in->maxs, fbox + h * 6, fbox + h * 6 + 3) > dmin + OVL_HIDE_NEAR)
			continue;
		for (k = fleaf[h]; k < fleaf[h + 1]; k++)
			OVL_AddLeaf (fleaf[ovl.nhideset + 1 + k], first, cap);
		n++;
	}
	return n;
}

/* ====================================================================================================================
 * water: the lit translucent pass, and the overlay's fog
 * ==================================================================================================================== */

/*
The water program. The same terms as a lit world surface (texture x lightmap page, both in display space, as GL_RenderLightmappedPoly's
texenv REPLACE x MODULATE and the world shader give it), times the world material's lighting rgb, the alpha the material's opacity times the
texel's, then the fixed-function fog (the shared GL_EXP snippet). The lightmap is the surface's combined static page (R_BuildLightMap with the
lightstyles of the load, as the fixed-function path uses for a plain surface): animated styles and dynamic lights do not change the water
(assumed acceptable: the 1999 water takes neither). Flow scrolls s by u_flow.x tiles; warp is the 1999 water's turbulence (EmitWaterPolys:
8 texels amplitude, 0.125 radians per texel, r_newrefdef.time), per fragment in the texture's own texels (u_warp: 8 / w, 8 / h, 0.125 w, 0.125 h;
the 1999 code divides by 64 whatever the size, the same for its 64-texel water textures).
*/
static const char ovl_water_vs[] =
	"varying vec2 v_st, v_lm;\n"
	"void main ()\n"
	"{\n"
	"\tvec4 eye = gl_ModelViewMatrix * gl_Vertex;\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.st;\n"
	"\tv_lm = gl_MultiTexCoord1.st;\n"
	"\tfog_vertex (eye);\n"
	"}\n";
static const char ovl_water_fs[] =
	"varying vec2 v_st, v_lm;\n"
	"uniform sampler2D u_tex, u_lm;\n"
	"uniform vec4 u_color;\n"			// lighting rgb, opacity
	"uniform vec4 u_flow;\n"			// s offset (tiles), time (seconds), 0, 0
	"uniform vec4 u_warp;\n"			// amplitude s, t (tiles), frequency (radians per tile) for t, s; 0 = no warp
	"void main ()\n"
	"{\n"
	"\tvec2 st = v_st + u_warp.xy * sin (vec2 (v_st.t * u_warp.w, v_st.s * u_warp.z) + u_flow.y);\n"
	"\tst.s += u_flow.x;\n"
	"\tvec4 t = texture2D (u_tex, st);\n"
	"\tvec3 l = texture2D (u_lm, v_lm).rgb;\n"
	"\tgl_FragColor = fog_apply (vec4 (t.rgb * l * u_color.rgb, t.a * u_color.a));\n"
	"}\n";

static int OVL_WaterProgram (void)
{
	char	vs[2048], fs[2048];

	if (!ovl_wprog_built)
	{
		ovl_wprog_built = 1;
		Com_sprintf (vs, sizeof(vs), "%s%s", glp_snip_fog_vs, ovl_water_vs);
		Com_sprintf (fs, sizeof(fs), "%s%s", glp_snip_fog_fs, ovl_water_fs);
		ovl_wprog_ok = GLP_Build (&ovl_wprog, "overlay water", vs, fs, "", NULL, 0);
		if (ovl_wprog_ok)
		{
			ovl_wu_color = GLP_Uniform (&ovl_wprog, "u_color");
			ovl_wu_flow = GLP_Uniform (&ovl_wprog, "u_flow");
			ovl_wu_warp = GLP_Uniform (&ovl_wprog, "u_warp");
			ovl_wu_fogon = GLP_Uniform (&ovl_wprog, "u_fogon");
			GLP_Set1i (&ovl_wprog, GLP_Uniform (&ovl_wprog, "u_tex"), 0);
			GLP_Set1i (&ovl_wprog, GLP_Uniform (&ovl_wprog, "u_lm"), 1);
			GLP_Use (NULL);
		}
	}
	return ovl_wprog_ok;
}

/*
The ripple program, for water materials with a normalTexture. The water's colour is the program above (texture x lightmap x
lighting rgb, display space). On it:
- the ripple normal: two samples of the normal map (layer i at TEXCOORD_0 x tiling_i + offset_i, the offsets scrolling), their slopes averaged and
  scaled by normalTexture.scale, on the surface's tangent frame;
- the highlights: for each of up to 8 of the overlay's lights (OVL_WaterLights) the glTF 2.0 appendix B specular lobe (Schlick Fresnel with
  F0 = 0.02, water's n = 1.333; Trowbridge-Reitz D; height-correlated Smith V; the lobe of gl_rmgpu.c's addlight), times N.L and the light's
  irradiance (intensity / 683 / d^2, KHR_lights_punctual's range window and spot cone), times water.specular. No diffuse term: the lightmap holds
  the lamps' pools already;
- the roughness widened against sparkle: glTF's perceptual roughness squared is alpha; alpha^2 + the Toksvig variance of the normal map's mips
  (A = the length of the mean normal: (1 - A) / A per layer, x scale^2 / 4 for the averaged pair). No screen-space term (Tokuyoshi and Kaplanyan
  2019): from the derivatives of the normal-mapped normal it is itself aliased and gave per-quad grain (seen in a stress test);
- the sum in the bake's encode: the colour is taken back through sRGB and Reinhard (the lightmap page encode) to the
  encode's input, the highlights are added there, and the sum is encoded again: a highlight brightens toward white and never clips alone
  (assumed: a page encoded without the Reinhard curve sums a little differently);
- the opacity: mix (opacity x texel alpha, 1, F) with F the Schlick Fresnel of the flat surface for the view (water is a mirror at grazing angles,
  dull at the feet); the highlight increment is added on top (premultiplied: glBlendFunc ONE, ONE_MINUS_SRC_ALPHA), fog on both.
*/
static const char ovl_ripple_vs[] =
	"varying vec2 v_st, v_lm;\n"
	"varying vec3 v_pos;\n"
	"void main ()\n"
	"{\n"
	"\tvec4 eye = gl_ModelViewMatrix * gl_Vertex;\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.st;\n"
	"\tv_lm = gl_MultiTexCoord1.st;\n"
	"\tv_pos = gl_Vertex.xyz;\n"
	"\tfog_vertex (eye);\n"
	"}\n";
static const char ovl_ripple_fs[] =
	"varying vec2 v_st, v_lm;\n"
	"varying vec3 v_pos;\n"
	"uniform sampler2D u_tex, u_lm, u_nrm;\n"
	"uniform vec4 u_color;\n"			// lighting rgb, opacity
	"uniform vec4 u_flow;\n"			// s offset (tiles), time (seconds)
	"uniform vec4 u_warp;\n"
	"uniform vec4 u_ripple;\n"			// layer 1 offset (s, t), layer 2 offset (s, t)
	"uniform vec4 u_rtile;\n"			// layer 1 tiling, layer 2 tiling, normalTexture.scale, alpha^2
	"uniform vec3 u_spec, u_eye, u_tan, u_bit, u_nrmg;\n"
	"uniform vec4 u_lpos[8];\n"		// position, range (0 none)
	"uniform vec4 u_lcol[8];\n"		// intensity / 683 x colour, kind (0 none, 1 point, 2 spot, 3 directional)
	"uniform vec4 u_ldir[8];\n"		// the direction the light shines, spot scale
	"uniform float u_loff[8];\n"		// spot offset
	"const float F0 = 0.02;\n"
	"const float PI = 3.14159265;\n"
	"vec3 dec (vec3 c)\n"
	"{\n"
	"\treturn mix (c / 12.92, pow ((c + 0.055) / 1.055, vec3 (2.4)), step (vec3 (0.04045), c));\n"
	"}\n"
	"vec3 enc (vec3 x)\n"
	"{\n"
	"\tx = clamp (x, 0.0, 1.0);\n"
	"\treturn mix (x * 12.92, 1.055 * pow (x, vec3 (1.0 / 2.4)) - 0.055, step (vec3 (0.0031308), x));\n"
	"}\n"
	"void main ()\n"
	"{\n"
	"\tvec2 st = v_st + u_warp.xy * sin (vec2 (v_st.t * u_warp.w, v_st.s * u_warp.z) + u_flow.y);\n"
	"\tst.s += u_flow.x;\n"
	"\tvec4 t = texture2D (u_tex, st);\n"
	"\tvec3 base = t.rgb * texture2D (u_lm, v_lm).rgb * u_color.rgb;\n"
	// the ripple normal and its variance
	"\tvec4 n1 = texture2D (u_nrm, v_st * u_rtile.x + u_ripple.xy);\n"
	"\tvec4 n2 = texture2D (u_nrm, v_st * u_rtile.y + u_ripple.zw);\n"
	"\tvec3 d1 = n1.xyz * 2.0 - 1.0, d2 = n2.xyz * 2.0 - 1.0;\n"
	"\tvec2 sl = 0.5 * u_rtile.z * (d1.xy / max (d1.z, 0.05) + d2.xy / max (d2.z, 0.05));\n"
	"\tvec3 N = normalize (u_nrmg + sl.x * u_tan + sl.y * u_bit);\n"
	"\tfloat l1 = max (n1.a, 0.05), l2 = max (n2.a, 0.05);\n"
	"\tfloat vtex = 0.25 * u_rtile.z * u_rtile.z * ((1.0 - l1) / l1 + (1.0 - l2) / l2);\n"
	"\tfloat a2 = clamp (u_rtile.w + vtex, 1e-4, 1.0);\n"
	// the highlights
	"\tvec3 V = normalize (u_eye - v_pos);\n"
	"\tfloat NV = max (dot (N, V), 1e-4);\n"
	"\tvec3 x = vec3 (0.0);\n"
	"\tfor (int j = 0; j < 8; j++)\n"
	"\t{\n"
	"\t\tfloat kind = u_lcol[j].w;\n"
	"\t\tif (kind < 0.5)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 L = -u_ldir[j].xyz;\n"
	"\t\tfloat att = 1.0;\n"
	"\t\tif (kind < 2.5)\n"
	"\t\t{\n"
	"\t\t\tvec3 d = u_lpos[j].xyz - v_pos;\n"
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
	"\t\tfloat NL = dot (N, L);\n"
	"\t\tif (NL <= 0.0 || dot (u_nrmg, L) <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 H = normalize (L + V);\n"
	"\t\tfloat NH = clamp (dot (N, H), 0.0, 1.0);\n"
	"\t\tfloat F = F0 + (1.0 - F0) * pow (1.0 - clamp (dot (V, H), 0.0, 1.0), 5.0);\n"
	"\t\tfloat q = NH * NH * (a2 - 1.0) + 1.0;\n"
	"\t\tfloat D = a2 / (PI * q * q);\n"
	"\t\tfloat vv = NL * sqrt (NV * NV * (1.0 - a2) + a2) + NV * sqrt (NL * NL * (1.0 - a2) + a2);\n"
	"\t\tx += u_lcol[j].rgb * (F * D * (0.5 / vv) * NL * att);\n"
	"\t}\n"
	"\tx *= u_spec;\n"
	// the sum in the encode (Reinhard), the opacity, fog
	"\tvec3 b0 = min (base, vec3 (0.996));\n"
	"\tvec3 bl = dec (b0);\n"
	"\tvec3 xd = bl / (1.0 - bl) + x;\n"
	"\tvec3 w2 = enc (xd / (1.0 + xd));\n"
	"\tfloat Fg = F0 + (1.0 - F0) * pow (1.0 - clamp (dot (u_nrmg, V), 0.0, 1.0), 5.0);\n"
	"\tfloat a = mix (t.a * u_color.a, 1.0, Fg);\n"
	"\tvec3 wf = fog_apply (vec4 (base, 1.0)).rgb;\n"
	"\tvec3 add = fog_apply (vec4 (w2, 1.0)).rgb - fog_apply (vec4 (b0, 1.0)).rgb;\n"
	"\tgl_FragColor = vec4 (a * wf + max (add, 0.0), a);\n"
	"}\n";

static int OVL_RippleProgram (void)
{
	char	vs[2048], fs[8192];

	if (!ovl_rprog_built)
	{
		ovl_rprog_built = 1;
		Com_sprintf (vs, sizeof(vs), "%s%s", glp_snip_fog_vs, ovl_ripple_vs);
		Com_sprintf (fs, sizeof(fs), "%s%s", glp_snip_fog_fs, ovl_ripple_fs);
		ovl_rprog_ok = GLP_Build (&ovl_rprog, "overlay water ripples", vs, fs, "", NULL, 0);
		if (ovl_rprog_ok)
		{
			ovl_ru_color = GLP_Uniform (&ovl_rprog, "u_color");
			ovl_ru_flow = GLP_Uniform (&ovl_rprog, "u_flow");
			ovl_ru_warp = GLP_Uniform (&ovl_rprog, "u_warp");
			ovl_ru_fogon = GLP_Uniform (&ovl_rprog, "u_fogon");
			ovl_ru_ripple = GLP_Uniform (&ovl_rprog, "u_ripple");
			ovl_ru_rtile = GLP_Uniform (&ovl_rprog, "u_rtile");
			ovl_ru_spec = GLP_Uniform (&ovl_rprog, "u_spec");
			ovl_ru_eye = GLP_Uniform (&ovl_rprog, "u_eye");
			ovl_ru_tan = GLP_Uniform (&ovl_rprog, "u_tan");
			ovl_ru_bit = GLP_Uniform (&ovl_rprog, "u_bit");
			ovl_ru_nrmg = GLP_Uniform (&ovl_rprog, "u_nrmg");
			ovl_ru_lpos = GLP_Uniform (&ovl_rprog, "u_lpos");
			ovl_ru_lcol = GLP_Uniform (&ovl_rprog, "u_lcol");
			ovl_ru_ldir = GLP_Uniform (&ovl_rprog, "u_ldir");
			ovl_ru_loff = GLP_Uniform (&ovl_rprog, "u_loff");
			GLP_Set1i (&ovl_rprog, GLP_Uniform (&ovl_rprog, "u_tex"), 0);
			GLP_Set1i (&ovl_rprog, GLP_Uniform (&ovl_rprog, "u_lm"), 1);
			GLP_Set1i (&ovl_rprog, GLP_Uniform (&ovl_rprog, "u_nrm"), 2);
			GLP_Use (NULL);
		}
	}
	return ovl_rprog_ok;
}

// R_Shutdown: GLP_FreeAll deletes the programs; here they are only forgotten (a vid_restart builds them again with the map)
void OVL_Shutdown (void)
{
	OVL_SayNotice ();
	memset (&ovl_wprog, 0, sizeof(ovl_wprog));
	ovl_wprog_built = ovl_wprog_ok = 0;
	memset (&ovl_rprog, 0, sizeof(ovl_rprog));
	ovl_rprog_built = ovl_rprog_ok = 0;
	memset (&ovl_fprog, 0, sizeof(ovl_fprog));
	ovl_fprog_built = ovl_fprog_ok = 0;
	memset (&ovl_sprog, 0, sizeof(ovl_sprog));
	ovl_sprog_built = ovl_sprog_ok = 0;
	memset (&ovl_dprog, 0, sizeof(ovl_dprog));
	ovl_dprog_built = ovl_dprog_ok = 0;
	GLB_Free (&ovl.rvbo);		// made again at the first draw after the restart
	GLB_Free (&ovl.ribo);
}

// one surface of rippled water (the ripple program; uniforms per surface: its frame and its lights)
static int OVL_DrawRipple (msurface_t *s, int idx, const ovl_mat_t *om, const image_t *image, const float *color, const float *flow, const float *warp)
{
	const rm_wmat_t	*w = s->texinfo->wmat;
	const float		*fr = ovl.wframe + (size_t)idx * 9;
	const short		*ls = ovl.wlist + (size_t)idx * OVL_WLIGHTS;
	float			ripple[4], rtile[4], lpos[OVL_WLIGHTS * 4], lcol[OVL_WLIGHTS * 4], ldir[OVL_WLIGHTS * 4], loff[OVL_WLIGHTS], *v, a;
	double			sc[2][2];
	glpoly_t		*p;
	int				i, k;

	// the layers' scroll: the key, else along the colour's flow (layer 1 with it, layer 2 slower and a little across; estimated)
	if (om->has_scroll)
		for (k = 0; k < 2; k++)
		{
			sc[k][0] = om->scroll[k][0];
			sc[k][1] = om->scroll[k][1];
		}
	else
	{
		double	f = image->width > 0 ? w->flow / image->width : 0;

		sc[0][0] = f;
		sc[0][1] = 0;
		sc[1][0] = 0.55 * f;
		sc[1][1] = 0.12 * f;
	}
	for (k = 0; k < 4; k++)
	{
		double	c = sc[k >> 1][k & 1] * om->tiling[k >> 1] * r_newrefdef.time;

		ripple[k] = -(float)(c - floor (c));
	}
	rtile[0] = om->tiling[0];
	rtile[1] = om->tiling[1];
	rtile[2] = om->nscale;
	a = om->rough * om->rough;
	rtile[3] = a * a;
	memset (lpos, 0, sizeof(lpos));
	memset (lcol, 0, sizeof(lcol));
	memset (ldir, 0, sizeof(ldir));
	memset (loff, 0, sizeof(loff));
	for (i = 0; i < OVL_WLIGHTS && ls[i] >= 0; i++)
	{
		const ovl_wlight_t	*l = &ovl.wl[ls[i]];

		VectorCopy (l->pos, (lpos + i * 4));
		lpos[i * 4 + 3] = l->range;
		VectorCopy (l->rad, (lcol + i * 4));
		lcol[i * 4 + 3] = (float)l->kind;
		VectorCopy (l->dir, (ldir + i * 4));
		ldir[i * 4 + 3] = l->spot_scale;
		loff[i] = l->spot_offset;
	}
	GLP_Use (&ovl_rprog);
	GLP_Set4fv (&ovl_rprog, ovl_ru_color, color);
	GLP_Set4fv (&ovl_rprog, ovl_ru_flow, flow);
	GLP_Set4fv (&ovl_rprog, ovl_ru_warp, warp);
	GLP_Set1f (&ovl_rprog, ovl_ru_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GLP_Set4fv (&ovl_rprog, ovl_ru_ripple, ripple);
	GLP_Set4fv (&ovl_rprog, ovl_ru_rtile, rtile);
	GLP_Set3fv (&ovl_rprog, ovl_ru_spec, om->spec);
	GLP_Set3fv (&ovl_rprog, ovl_ru_eye, r_origin);
	GLP_Set3fv (&ovl_rprog, ovl_ru_tan, fr);
	GLP_Set3fv (&ovl_rprog, ovl_ru_bit, fr + 3);
	GLP_Set3fv (&ovl_rprog, ovl_ru_nrmg, fr + 6);
	GLP_Set4fvN (&ovl_rprog, ovl_ru_lpos, OVL_WLIGHTS, lpos);
	GLP_Set4fvN (&ovl_rprog, ovl_ru_lcol, OVL_WLIGHTS, lcol);
	GLP_Set4fvN (&ovl_rprog, ovl_ru_ldir, OVL_WLIGHTS, ldir);
	GLP_Set1fv (&ovl_rprog, ovl_ru_loff, OVL_WLIGHTS, loff);
	GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum(s->lightmaptexturenum));
	GL_MBind (GL_TEXTURE0_SGIS, image->texnum);
	// unit 2: outside the engine's two-unit cache (as gl_rmgpu.c's RMG_BindUnit)
	qglSelectTextureSGIS (GL_TEXTURE0_SGIS + 2);
	qglBindTexture (GL_TEXTURE_2D, om->nimage->texnum);
	qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
	// premultiplied: the colour times its opacity plus the highlights (R_DrawAlphaSurfaces' SRC_ALPHA function back after the surface)
	qglBlendFunc (GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
	for (p = s->polys; p; p = p->chain)
	{
		v = p->verts[0];
		qglBegin (GL_POLYGON);
		for (i = 0; i < p->numverts; i++, v += VERTEXSIZE)
		{
			qglMTexCoord2fSGIS (GL_TEXTURE0_SGIS, v[3], v[4]);
			qglMTexCoord2fSGIS (GL_TEXTURE1_SGIS, v[5], v[6]);
			qglVertex3fv (v);
		}
		qglEnd ();
	}
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	GLP_Use (NULL);
	return 1;
}

/*
OVL_QueueAlpha: R_DrawOverlaySurface, for a visible blended overlay surface (a water material; or a map texture whose texinfo is translucent):
it joins this frame's translucent group instead of the map's translucent chain. 0 = not one of the active overlay's (the chain takes it).
*/
int OVL_QueueAlpha (msurface_t *s)
{
	int		idx = (int)(s - ovl.surfs);

	if (!ovl.active || ovl.model != r_worldmodel || idx < 0 || idx >= ovl.nsurfs)
		return 0;
	if (!ovl.akey)
	{
		ovl.akey = (ovl_akey_t *)malloc (ovl.nsurfs * sizeof(ovl_akey_t));
		ovl.asorted = (msurface_t **)malloc (ovl.nsurfs * sizeof(msurface_t *));
		if (!ovl.akey || !ovl.asorted)
		{
			free (ovl.akey);
			free (ovl.asorted);
			ovl.akey = NULL;
			ovl.asorted = NULL;
			return 0;
		}
	}
	if (ovl.naq >= ovl.nsurfs)
		return 0;
	ovl.akey[ovl.naq].idx = idx;
	ovl.akey[ovl.naq].q = 0;
	ovl.naq++;
	return 1;
}

static int OVL_AlphaCmp (const void *a, const void *b)
{
	const ovl_akey_t	*x = (const ovl_akey_t *)a, *y = (const ovl_akey_t *)b;

	if (x->q != y->q)
		return x->q > y->q ? -1 : 1;		// farther plane first
	return x->idx - y->idx;					// coplanar: the file's order
}

/*
OVL_AlphaSorted: R_DrawAlphaSurfaces. This frame's translucent group in drawing order: back to front by the eye's distance to each
surface's plane (for stacked layers seen from above, the lower layer first; for horizontal surfaces below the eye this is the exact back-to-front
order), surfaces within 1/64 unit of the same distance in the overlay's surface order (the file's order: the earlier drawn first, underneath).
The group is handed over once (the queue is empty after this call; the array stays valid until the next frame's queue).
*/
msurface_t **OVL_AlphaSorted (int *n)
{
	int		i;

	*n = 0;
	if (!ovl.naq || !ovl.akey)
		return NULL;
	for (i = 0; i < ovl.naq; i++)
	{
		const msurface_t	*s = &ovl.surfs[ovl.akey[i].idx];
		float				d = (float)fabs (DotProduct (r_origin, s->plane->normal) - s->plane->dist);

		ovl.akey[i].q = d < 1.0e7f ? (int)(d * 64.0f + 0.5f) : 0x7fffffff;
	}
	qsort (ovl.akey, ovl.naq, sizeof(ovl_akey_t), OVL_AlphaCmp);
	for (i = 0; i < ovl.naq; i++)
		ovl.asorted[i] = &ovl.surfs[ovl.akey[i].idx];
	*n = ovl.naq;
	ovl.naq = 0;
	return ovl.asorted;
}

/*
OVL_DrawAlpha: R_DrawAlphaSurfaces, for an overlay surface of the translucent group (sorted by OVL_AlphaSorted, drawn before the
map's translucent faces of the view, without depth writes). 0 = not drawn here (the 1999 alpha draw takes it).
*/
int OVL_DrawAlpha (msurface_t *s)
{
	const rm_wmat_t	*w = s->texinfo->wmat;
	const ovl_mat_t	*om;
	image_t			*image;
	glpoly_t		*p;
	float			*v, color[4], flow[4] = { 0, 0, 0, 0 }, warp[4] = { 0, 0, 0, 0 }, cyc;
	int				i, idx = (int)(s - ovl.surfs);

	if (!ovl.active || ovl.model != r_worldmodel || idx < 0 || idx >= ovl.nsurfs || !ovl.mats[ovl.info[idx].mat].water || !OVL_WaterProgram ())
		return 0;
	om = &ovl.mats[ovl.info[idx].mat];
	image = R_TextureAnimation (s->texinfo);
	color[0] = color[1] = color[2] = 1;
	if (w->differs & RMW_D_RGB)
		VectorCopy (w->rgb, color);
	color[3] = w->alpha_value;
	// flow: texels per second along -s (the 1999 direction), wrapped at one tile so the offset stays small
	cyc = image->width > 0 ? r_newrefdef.time * w->flow / image->width : 0;
	flow[0] = -(cyc - (float)floor (cyc));
	flow[1] = r_newrefdef.time;
	if (om->warp && image->width > 0 && image->height > 0)
	{
		warp[0] = 8.0f / image->width;
		warp[1] = 8.0f / image->height;
		warp[2] = 0.125f * image->width;
		warp[3] = 0.125f * image->height;
	}
	if (om->ripple && om->nimage && ovl.wframe && ovl_rprog_ok)
		return OVL_DrawRipple (s, idx, om, image, color, flow, warp);
	GLP_Use (&ovl_wprog);
	GLP_Set4fv (&ovl_wprog, ovl_wu_color, color);
	GLP_Set4fv (&ovl_wprog, ovl_wu_flow, flow);
	GLP_Set4fv (&ovl_wprog, ovl_wu_warp, warp);
	GLP_Set1f (&ovl_wprog, ovl_wu_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum(s->lightmaptexturenum));
	GL_MBind (GL_TEXTURE0_SGIS, image->texnum);
	for (p = s->polys; p; p = p->chain)
	{
		v = p->verts[0];
		qglBegin (GL_POLYGON);
		for (i = 0; i < p->numverts; i++, v += VERTEXSIZE)
		{
			qglMTexCoord2fSGIS (GL_TEXTURE0_SGIS, v[3], v[4]);
			qglMTexCoord2fSGIS (GL_TEXTURE1_SGIS, v[5], v[6]);
			qglVertex3fv (v);
		}
		qglEnd ();
	}
	GLP_Use (NULL);
	return 1;
}

/*
OVL_Fog: R_SetupFog and R_DrawWorld's fog switch. The overlay's asset.extras.kingpin.fog while its map is the world and the overlay is drawn
(the fixed-function fallback draws the map as 1999, its fog included). OVL_FOG_MAP: the map's own fog; OVL_FOG_SET: color / density filled in;
OVL_FOG_OFF: no fog. Either pointer may be NULL.
*/
int OVL_Fog (float *color, float *density)
{
	if (ovl.fogmode == OVL_FOG_MAP || !ovl.model || ovl.model != r_worldmodel || !r_worldmodel->numovlsurfaces || !ovl.usable || !RW_OverlayPathOn ())
		return OVL_FOG_MAP;
	if (ovl.fogmode == OVL_FOG_SET)
	{
		if (color)
			VectorCopy (ovl.fogcolor, color);
		if (density)
			*density = ovl.fogdensity;
	}
	return ovl.fogmode;
}

/*
OVL_DrawEmissive (gl_post.c): this frame's visible surfaces of emissive materials, each polygon drawn with glBegin; color is called
with the material's glow (its display colour x the emission's magnitude) before its surfaces. Returns the number drawn. The caller has the view's
matrices and its program bound.
*/
int OVL_DrawEmissive (void (*color) (const float *rgb))
{
	int			i, k, last = -1;
	glpoly_t	*p;

	if (!ovl.active || ovl.model != r_worldmodel || !ovl.eq)
		return 0;
	for (i = 0; i < ovl.neq; i++)
	{
		const msurface_t	*s = &ovl.surfs[ovl.eq[i]];
		int					m = ovl.info[ovl.eq[i]].mat;

		if (m != last)
		{
			color (ovl.mats[m].glow);
			last = m;
		}
		for (p = s->polys; p; p = p->next)
		{
			qglBegin (GL_POLYGON);
			for (k = 0; k < p->numverts; k++)
				qglVertex3fv (p->verts[k]);
			qglEnd ();
		}
	}
	return ovl.neq;
}

/*
OVL_Bloom (gl_post.c, r_bloom 1): 1 when the map's overlay asks for bloom (asset.extras.kingpin.bloom) and is drawn; v holds the cvar values on entry
(strength, threshold, radius, emissive) and gets the overlay's members over them.
*/
int OVL_Bloom (float *v)
{
	int		k;

	if (!ovl.bloom || !ovl.model || ovl.model != r_worldmodel || !r_worldmodel->numovlsurfaces || !ovl.usable || !RW_OverlayPathOn ())
		return 0;
	for (k = 0; k < 4; k++)
		if (ovl.bloomv[k] >= 0)
			v[k] = ovl.bloomv[k];
	return 1;
}

/*
The lights of rippled water, per surface at load: up to OVL_WLIGHTS of the overlay's lights, nearest first, that are in front of the
surface and that the map does not block (a segment from a point of the surface, the centroid or a vertex, lifted 0.5 unit, to the light that
enters no solid leaf of the BSP, or enters it less than OVL_WSUNK units before the light: a lamp sunk into an old wall). Assumed: the BSP
stands in for the overlay's own walls (there is no ray test against the overlay), which is right where the overlay follows the old rooms.
*/
static float OVL_RayFrac (const mnode_t *node, const float *p1, const float *p2, float f1, float f2)
{
	float	d1, d2, frac, mid[3], fm, f;
	int		side, k;

	if (node->contents != -1)
		return (node->contents & CONTENTS_SOLID) ? f1 : 2.0f;	// a leaf: solid at f1, else nothing on this piece of the segment
	d1 = DotProduct (p1, node->plane->normal) - node->plane->dist;
	d2 = DotProduct (p2, node->plane->normal) - node->plane->dist;
	if (d1 >= 0 && d2 >= 0)
		return OVL_RayFrac (node->children[0], p1, p2, f1, f2);
	if (d1 < 0 && d2 < 0)
		return OVL_RayFrac (node->children[1], p1, p2, f1, f2);
	frac = d1 / (d1 - d2);
	for (k = 0; k < 3; k++)
		mid[k] = p1[k] + frac * (p2[k] - p1[k]);
	fm = f1 + frac * (f2 - f1);
	side = d1 < 0;
	f = OVL_RayFrac (node->children[side], p1, mid, f1, fm);
	if (f <= 1.0f)
		return f;
	return OVL_RayFrac (node->children[!side], mid, p2, fm, f2);
}

// the first solid fraction of the segment p1..p2 in the world BSP, > 1 when none
float OVL_SolidFrac (model_t *mod, const float *p1, const float *p2)
{
	return OVL_RayFrac (mod->nodes + mod->submodels[0].headnode, p1, p2, 0, 1);
}

// the highest overlay surface straight below p within maxdown units (its height, water or not, its piece's name)
int OVL_DownHit (const float *p, float maxdown, float *z, int *water, int *surf, char *what, int wsize)
{
	int		i, found = 0;

	for (i = 0; i < ovl.nsurfs; i++)
	{
		const msurface_t	*s = &ovl.surfs[i];
		const glpoly_t		*poly = s->polys;
		const float			*n = s->plane->normal;
		float				hz, sgn = 0;
		int					v, inside = 1;

		if (!poly || poly->numverts < 3 || fabs (n[2]) < 0.001f)
			continue;
		// inside the polygon seen from above (convex: a triangle or a face's fan)
		for (v = 0; v < poly->numverts && inside; v++)
		{
			const float	*a = poly->verts[v], *b = poly->verts[(v + 1) % poly->numverts];
			float		c = (b[0] - a[0]) * (p[1] - a[1]) - (b[1] - a[1]) * (p[0] - a[0]);

			if (fabs (c) < 1e-6f)
				continue;
			if (!sgn)
				sgn = c;
			else if ((c > 0) != (sgn > 0))
				inside = 0;
		}
		if (!inside || !sgn)
			continue;
		hz = (s->plane->dist - n[0] * p[0] - n[1] * p[1]) / n[2];
		if (hz > p[2] || hz < p[2] - maxdown || (found && hz <= *z))
			continue;
		*z = hz;
		*water = ovl.mats[ovl.info[i].mat].water != 0;
		*surf = i;
		Ovl_Copy (what, ovl.pieces[ovl.info[i].piece].name, wsize);
		found = 1;
	}
	return found;
}

// the light of overlay surface idx at p, as RecursiveLightPoint reads a BSP face (its samples x the light styles x
// gl_modulate); a surface without samples (unlit, the white page) gives 1
int OVL_SurfaceLight (int idx, const float *p, float *color)
{
	const msurface_t	*s;
	const mtexinfo_t	*tex;
	const byte			*lm;
	int					ds, dt, smax, tmax, maps, k;

	if (!ovl.model || ovl.model != r_worldmodel || idx < 0 || idx >= ovl.nsurfs)
		return 0;
	s = &ovl.surfs[idx];
	tex = s->texinfo;
	if (!s->samples)
	{
		color[0] = color[1] = color[2] = 1;
		return 1;
	}
	ds = (int)(DotProduct (p, tex->vecs[0]) + tex->vecs[0][3]) - s->texturemins[0];
	dt = (int)(DotProduct (p, tex->vecs[1]) + tex->vecs[1][3]) - s->texturemins[1];
	ds = ds < 0 ? 0 : ds > s->extents[0] ? s->extents[0] : ds;
	dt = dt < 0 ? 0 : dt > s->extents[1] ? s->extents[1] : dt;
	smax = (s->extents[0] >> 4) + 1;
	tmax = (s->extents[1] >> 4) + 1;
	lm = s->samples + 3 * ((dt >> 4) * smax + (ds >> 4));
	color[0] = color[1] = color[2] = 0;
	for (maps = 0; maps < MAXLIGHTMAPS && s->styles[maps] != 255; maps++)
	{
		for (k = 0; k < 3; k++)
			color[k] += lm[k] * gl_modulate->value * r_newrefdef.lightstyles[s->styles[maps]].rgb[k] * (1.0f / 255);
		lm += 3 * smax * tmax;
	}
	return 1;
}

// the emitters are drawn when the overlay's surfaces are (never half an overlay), or always when it has none
int OVL_DripsOn (void)
{
	if (ovl.model && ovl.model == r_worldmodel && r_worldmodel->numovlsurfaces)
		return ovl.active;
	return 1;
}

static void OVL_WaterLights (model_t *mod)
{
	int		i, j, k, v;
	float	dist[256];
	int		cand[256];

	if (!ovl.wlist || !ovl.nwl)
		return;
	for (i = 0; i < ovl.nsurfs; i++)
	{
		const msurface_t	*s = &ovl.surfs[i];
		const float			*nrm = ovl.wframe + (size_t)i * 9 + 6;
		const glpoly_t		*p = s->polys;
		float				c[3] = { 0, 0, 0 };
		int					nc = 0;

		if (!ovl.mats[ovl.info[i].mat].ripple || !p || p->numverts < 3)
			continue;
		for (v = 0; v < p->numverts; v++)
			for (k = 0; k < 3; k++)
				c[k] += p->verts[v][k] / p->numverts;
		for (j = 0; j < ovl.nwl && nc < 256; j++)
		{
			const ovl_wlight_t	*l = &ovl.wl[j];
			float				d[3], dd;
			int					seen = 0;

			if (l->kind == 3)
			{
				// directional: from above the surface only (no ray: assumed, it has no end point to test)
				if (-DotProduct (l->dir, nrm) <= 0)
					continue;
				dist[nc] = 0;
				cand[nc++] = j;
				continue;
			}
			VectorSubtract (l->pos, c, d);
			dd = (float)sqrt (DotProduct (d, d));
			if (DotProduct (d, nrm) <= 0 || (l->range > 0 && dd > l->range + 64))
				continue;
			for (v = -1; v < p->numverts && !seen; v++)
			{
				float	a[3], f, len;

				for (k = 0; k < 3; k++)
					a[k] = (v < 0 ? c[k] : p->verts[v][k]) + 0.5f * nrm[k];
				VectorSubtract (l->pos, a, d);
				len = (float)sqrt (DotProduct (d, d));
				f = OVL_RayFrac (mod->nodes, a, l->pos, 0, 1);
				if (f > 1.0f || (1.0f - f) * len < OVL_WSUNK)
					seen = 1;
			}
			if (!seen)
			{
				ovl.nwblocked++;
				continue;
			}
			dist[nc] = dd;
			cand[nc++] = j;
		}
		// the nearest OVL_WLIGHTS (a partial selection sort)
		for (j = 0; j < nc && j < OVL_WLIGHTS; j++)
		{
			int		best = j;

			for (k = j + 1; k < nc; k++)
				if (dist[k] < dist[best])
					best = k;
			if (best != j)
			{
				float	td = dist[j];
				int		tc = cand[j];

				dist[j] = dist[best];
				cand[j] = cand[best];
				dist[best] = td;
				cand[best] = tc;
			}
			ovl.wlist[(size_t)i * OVL_WLIGHTS + j] = (short)cand[j];
			ovl.nwpairs++;
		}
	}
}

static int OVL_RippleProgram (void);

/*
The lamps of each relief surface, at load: up to OVL_RPERSURF of the first OVL_RLIGHTS lights of the file, the strongest at the
surface's centre (luminance x intensity / d^2 x the cosine, at least 0.2, x KHR's range window and cone), that are in front of it (a vertex on the
front side; a directional light shining onto the front). No occlusion test. Two versions tested the segment
to the lamp against the old map's BSP (as the water does), with the solid allowed near the surface (a surface up to 8 units behind a hidden plane,
a vault crown above the old ceiling): both left whole bands of wall without their lamp, because the 1999 tube's solid (chamfers, a lower ceiling) is
not the overlay's room, and those bands showed as hard seams in the relief (pv_h v9, poison frame 2: 25409 of 60833 pairs left out). A lamp the
overlay's own walls would hide therefore still gives the relief its direction there; the lightmap is dark where it is hidden, so the change is
small in absolute terms (assumed acceptable; a ray test against the overlay's geometry is the proper fix).
*/
static void OVL_PickReliefLights (model_t *model)
{
	int		surfIndex, slot, other, vert, axis, numLights, numCands;
	int		candLight[OVL_RLIGHTS];
	float	candEnergy[OVL_RLIGHTS];

	if (!ovl.rfirst || !ovl.nwl)
		return;
	numLights = ovl.nwl < OVL_RLIGHTS ? ovl.nwl : OVL_RLIGHTS;

	for (surfIndex = 0; surfIndex < ovl.nsurfs; surfIndex++)
	{
		const msurface_t	*surf = &ovl.surfs[surfIndex];
		const glpoly_t		*poly = surf->polys;
		float				frontNormal[3], centre[3] = { 0, 0, 0 };

		if (ovl.rfirst[surfIndex] < 0 || !poly || poly->numverts < 3)
			continue;

		VectorCopy (surf->plane->normal, frontNormal);
		if (surf->flags & SURF_PLANEBACK)
			VectorNegate (frontNormal, frontNormal);
		for (vert = 0; vert < poly->numverts; vert++)
			for (axis = 0; axis < 3; axis++)
				centre[axis] += poly->verts[vert][axis];
		for (axis = 0; axis < 3; axis++)
			centre[axis] /= poly->numverts;

		// the candidates and their strength at the surface's centre
		numCands = 0;
		for (slot = 0; slot < numLights; slot++)
		{
			const ovl_wlight_t	*light = &ovl.wl[slot];
			float				luma, cosine, strength, toLight[3], distSq, dist;

			luma = 0.2126f * light->rad[0] + 0.7152f * light->rad[1] + 0.0722f * light->rad[2];
			if (luma <= 0)
				continue;

			if (light->kind == 3)
			{
				cosine = -DotProduct (light->dir, frontNormal);
				if (cosine <= 0)
					continue;
				strength = luma * max (cosine, 0.2f);
			}
			else
			{
				// some vertex must be on the front side seen from the light
				for (vert = 0; vert < poly->numverts; vert++)
				{
					float	vertToLight[3];

					VectorSubtract (light->pos, poly->verts[vert], vertToLight);
					if (DotProduct (vertToLight, frontNormal) > 0)
						break;
				}
				if (vert == poly->numverts)
					continue;

				VectorSubtract (light->pos, centre, toLight);
				distSq = DotProduct (toLight, toLight);
				dist = (float)sqrt (distSq);
				if (light->range > 0 && dist > light->range + 64)
					continue;
				cosine = dist > 0 ? DotProduct (toLight, frontNormal) / dist : 1.0f;
				strength = luma / max (distSq, 1.0f) * max (cosine, 0.2f);
				if (light->range > 0)
				{
					float	rangeFrac = distSq / (light->range * light->range);

					strength *= rangeFrac < 1 ? 1 - rangeFrac * rangeFrac : 0.01f;
				}
				if (light->kind == 2 && dist > 0)
				{
					float	cone = -DotProduct (light->dir, toLight) / dist * light->spot_scale + light->spot_offset;

					if (cone < 0)
						cone = 0;
					else if (cone > 1)
						cone = 1;
					strength *= max (cone * cone, 0.01f);
				}
			}
			candLight[numCands] = slot;
			candEnergy[numCands] = strength;
			numCands++;
		}

		// the strongest first (on a tie the lower light index)
		for (slot = 0; slot < numCands && slot < OVL_RPERSURF; slot++)
		{
			int		best = slot;
			float	swapEnergy;
			int		swapLight;

			for (other = slot + 1; other < numCands; other++)
				if (candEnergy[other] > candEnergy[best] || (candEnergy[other] == candEnergy[best] && candLight[other] < candLight[best]))
					best = other;
			swapEnergy = candEnergy[slot]; candEnergy[slot] = candEnergy[best]; candEnergy[best] = swapEnergy;
			swapLight = candLight[slot]; candLight[slot] = candLight[best]; candLight[best] = swapLight;

			for (vert = 0; vert < poly->numverts; vert++)
				ovl.rvert[(size_t)(ovl.rfirst[surfIndex] + vert) * OVL_RSTRIDE + 56 + slot] = (byte)candLight[slot];
			ovl.nrpairs++;
		}
	}
}

/*
The relief program. Drawn as a second pass over the relief surfaces of the frame, after RW_Flush, with depth GL_EQUAL, no depth or
alpha writes and the blend (GL_DST_COLOR, GL_SRC_ALPHA): the frame becomes dst x (rgb + a). The fragment gives a = min (f) and rgb = f - a, so the
frame is multiplied by f per channel (0..2); f = 1 is rgb 0 and a 1, exact in any blend precision: a flat normal map leaves the frame unchanged.
  D = T (n - n_bar).x + B (n - n_bar).y + N0 (n - n_bar).z         n: the map's texel (scale baked in), n_bar: its mean, linear mips
  f = 1 + k sum_j w_j E_j (D . l_j) / sum_j w_j E_j max (N0 . l_j, 0.25),  w_j = smoothstep (0, 0.1, N0 . l_j)
E_j: the light's intensity / 683 x colour / d^2, KHR's range window and cone (as the water's highlights). The mean of f - 1 over the map is 0 under
light that is constant across a tile: the lightmap's average is kept. Fog: f' = 1 + g (f - 1), g the fog snippet's factor (the frame holds the
fogged colour; assumed close, exact without fog).
The specular program (materials with relief.specular): the glTF appendix B lobe (GGX, height-correlated Smith, Schlick F0 0.04) of the same
lights on the mapped normal, roughness alpha^2 + the Toksvig variance of the linear mips ((1 - |n|) / |n|), times relief.specular, added in the
page encode (the colour = texture x the combined static page, back through sRGB and Reinhard, as the water's) times g, with (ONE, ONE).
*/
static const char ovl_relief_vs[] =
	"attribute vec3 a_nrm;\n"
	"attribute vec4 a_tan;\n"
	"attribute vec4 a_l0, a_l1;\n"
	"varying vec2 v_st, v_lm;\n"
	"varying vec3 v_pos, v_nrm;\n"
	"varying vec4 v_tan, v_l0, v_l1;\n"
	"void main ()\n"
	"{\n"
	"\tvec4 eye = gl_ModelViewMatrix * gl_Vertex;\n"
	"\tgl_Position = ftransform ();\n"
	"\tv_st = gl_MultiTexCoord0.st;\n"
	"\tv_lm = gl_MultiTexCoord1.st;\n"
	"\tv_pos = gl_Vertex.xyz;\n"
	"\tv_nrm = a_nrm;\n"
	"\tv_tan = a_tan;\n"
	"\tv_l0 = a_l0;\n"
	"\tv_l1 = a_l1;\n"
	"\tfog_vertex (eye);\n"
	"}\n";
static const char ovl_relief_fs[] =
	"varying vec2 v_st, v_lm;\n"
	"varying vec3 v_pos, v_nrm;\n"
	"varying vec4 v_tan, v_l0, v_l1;\n"
	"uniform sampler2D u_nrm;\n"
	"uniform vec4 u_lpos[32];\n"		// position, range (0 none)
	"uniform vec4 u_lcol[32];\n"		// intensity / 683 x colour, kind (1 point, 2 spot, 3 directional)
	"uniform vec4 u_ldir[32];\n"		// the direction the light shines, spot scale
	"uniform float u_loff[32];\n"		// spot offset
	"uniform vec4 u_mean;\n"			// n_bar, k
	"uniform float u_dbg;\n"			// r_overlay_relief 2: the pass's surfaces at half brightness; 3: the lamps in its list (black 0 .. unchanged 8)
	"#ifdef DETAIL\n"					// the detail tiles
	"uniform sampler2D u_dcol, u_dnrm;\n"
	"uniform vec4 u_dmean;\n"			// the colour tile's mean (its neutral value), colour strength
	"uniform vec4 u_dnmean;\n"		// the detail normal map's mean vector, normal strength
	"uniform vec4 u_dtile;\n"			// repeats per TEXCOORD_0 unit (s, t), fade start, fade end (game units from the eye)
	"uniform vec3 u_eye;\n"
	"#endif\n"
	"#ifdef SPEC\n"
	"uniform sampler2D u_tex, u_lm;\n"
	"uniform vec3 u_spec, u_eye;\n"
	"uniform float u_rgh;\n"			// alpha^2 of the material's roughness
	"const float PI = 3.14159265;\n"
	"vec3 dec (vec3 c)\n"
	"{\n"
	"\treturn mix (c / 12.92, pow ((c + 0.055) / 1.055, vec3 (2.4)), step (vec3 (0.04045), c));\n"
	"}\n"
	"vec3 enc (vec3 x)\n"
	"{\n"
	"\tx = clamp (x, 0.0, 1.0);\n"
	"\treturn mix (x * 12.92, 1.055 * pow (x, vec3 (1.0 / 2.4)) - 0.055, step (vec3 (0.0031308), x));\n"
	"}\n"
	"#endif\n"
	"void main ()\n"
	"{\n"
	"\tvec3 n = texture2D (u_nrm, v_st).xyz * 2.0 - 1.0;\n"
	"\tvec3 N0 = normalize (v_nrm);\n"
	"\tvec3 T = normalize (v_tan.xyz - N0 * dot (N0, v_tan.xyz));\n"
	"\tvec3 B = cross (N0, T) * (v_tan.w < 0.0 ? -1.0 : 1.0);\n"
	"\tfloat g = mix (1.0, clamp (exp (-gl_Fog.density * v_fogz), 0.0, 1.0), u_fogon);\n"
	"#ifdef SPEC\n"
	"\tfloat A = length (n);\n"
	"\tvec3 N = normalize (T * n.x + B * n.y + N0 * n.z);\n"
	"\tfloat a2 = clamp (u_rgh + (1.0 - A) / max (A, 0.05), 1e-4, 1.0);\n"
	"\tvec3 V = normalize (u_eye - v_pos);\n"
	"\tfloat NV = max (dot (N, V), 1e-4);\n"
	"\tvec3 x = vec3 (0.0);\n"
	"#else\n"
	"\tvec3 dn = n - u_mean.xyz;\n"
	"#ifdef DETAIL\n"
	"\tvec2 dst = v_st * u_dtile.xy;\n"
	"\tfloat fd = 1.0 - smoothstep (u_dtile.z, u_dtile.w, length (v_pos - u_eye));\n"
	"\tdn += (texture2D (u_dnrm, dst).xyz * 2.0 - 1.0 - u_dnmean.xyz) * (u_dnmean.w * fd);\n"	// the deviations add (a linear blend)
	"\tvec3 dc = vec3 (1.0) + (texture2D (u_dcol, dst).rgb / u_dmean.rgb - vec3 (1.0)) * (u_dmean.w * fd);\n"
	"#endif\n"
	"\tvec3 D = T * dn.x + B * dn.y + N0 * dn.z;\n"
	"\tvec3 num = vec3 (0.0), den = vec3 (0.0);\n"
	"#endif\n"
	"\tfor (int i = 0; i < 8; i++)\n"
	"\t{\n"
	"\t\tfloat li = i < 4 ? v_l0[i] : v_l1[i - 4];\n"
	"\t\tif (li > 254.0)\n"
	"\t\t\tbreak;\n"
	"\t\tint j = int (li + 0.5);\n"
	"\t\tfloat kind = u_lcol[j].w;\n"
	"\t\tvec3 L = -u_ldir[j].xyz;\n"
	"\t\tfloat att = 1.0;\n"
	"\t\tif (kind < 2.5)\n"
	"\t\t{\n"
	"\t\t\tvec3 d = u_lpos[j].xyz - v_pos;\n"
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
	"\t\tfloat c0 = dot (N0, L);\n"
	"\t\tfloat w = smoothstep (0.0, 0.1, c0);\n"
	"\t\tif (w <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 E = u_lcol[j].rgb * (att * w);\n"
	"#ifdef SPEC\n"
	"\t\tfloat NL = dot (N, L);\n"
	"\t\tif (NL <= 0.0)\n"
	"\t\t\tcontinue;\n"
	"\t\tvec3 H = normalize (L + V);\n"
	"\t\tfloat NH = clamp (dot (N, H), 0.0, 1.0);\n"
	"\t\tfloat F = 0.04 + 0.96 * pow (1.0 - clamp (dot (V, H), 0.0, 1.0), 5.0);\n"
	"\t\tfloat q = NH * NH * (a2 - 1.0) + 1.0;\n"
	"\t\tfloat Dg = a2 / (PI * q * q);\n"
	"\t\tfloat vv = NL * sqrt (NV * NV * (1.0 - a2) + a2) + NV * sqrt (NL * NL * (1.0 - a2) + a2);\n"
	"\t\tx += E * (F * Dg * (0.5 / vv) * NL);\n"
	"#else\n"
	"\t\tnum += E * dot (D, L);\n"
	"\t\tden += E * max (c0, 0.25);\n"
	"#endif\n"
	"\t}\n"
	"#ifdef SPEC\n"
	"\tx *= u_spec;\n"
	"\tvec3 b0 = min (texture2D (u_tex, v_st).rgb * texture2D (u_lm, v_lm).rgb, vec3 (0.996));\n"
	"\tvec3 bl = dec (b0);\n"
	"\tvec3 xd = bl / (1.0 - bl) + x;\n"
	"\tvec3 w2 = enc (xd / (1.0 + xd));\n"
	"\tgl_FragColor = vec4 (max (w2 - b0, 0.0) * g, 0.0);\n"
	"#else\n"
	"\tvec3 f = clamp (vec3 (1.0) + u_mean.w * num / max (den, vec3 (1e-30)), 0.0, 2.0);\n"
	"#ifdef DETAIL\n"
	"\tf = clamp (f * dc, 0.0, 2.0);\n"
	"#endif\n"
	"\tif (u_dbg > 2.5)\n"
	"\t{\n"
	"\t\tfloat nl = 0.0;\n"
	"\t\tfor (int i = 0; i < 8; i++)\n"
	"\t\t\tnl += (i < 4 ? v_l0[i] : v_l1[i - 4]) < 254.0 ? 1.0 : 0.0;\n"
	"\t\tf = vec3 (nl / 8.0);\n"
	"\t}\n"
	"\telse if (u_dbg > 1.5)\n"
	"\t\tf = vec3 (0.5);\n"
	"\tf = vec3 (1.0) + g * (f - vec3 (1.0));\n"
	"\tfloat a = min (min (f.r, f.g), min (f.b, 1.0));\n"
	"\tgl_FragColor = vec4 (clamp (f - vec3 (a), 0.0, 1.0), a);\n"
	"#endif\n"
	"}\n";

static int OVL_ReliefProgram (void)
{
	char		vs[2048], fs[12288];
	const char	*attribs[14];

	if (ovl_fprog_built)
		return ovl_fprog_ok;
	ovl_fprog_built = 1;
	memset ((void *)attribs, 0, sizeof(attribs));
	attribs[10] = "a_nrm";			// generic locations clear of 0..9 (8 and up alias the fixed texcoords on some drivers), as gl_rworld.c
	attribs[11] = "a_tan";
	attribs[12] = "a_l0";
	attribs[13] = "a_l1";
	Com_sprintf (vs, sizeof(vs), "%s%s", glp_snip_fog_vs, ovl_relief_vs);
	Com_sprintf (fs, sizeof(fs), "%s%s", glp_snip_fog_fs, ovl_relief_fs);
	ovl_fprog_ok = GLP_Build (&ovl_fprog, "overlay relief", vs, fs, "", attribs, 14);
	if (ovl_fprog_ok)
	{
		ovl_fu_fogon = GLP_Uniform (&ovl_fprog, "u_fogon");
		ovl_fu_lpos = GLP_Uniform (&ovl_fprog, "u_lpos");
		ovl_fu_lcol = GLP_Uniform (&ovl_fprog, "u_lcol");
		ovl_fu_ldir = GLP_Uniform (&ovl_fprog, "u_ldir");
		ovl_fu_loff = GLP_Uniform (&ovl_fprog, "u_loff");
		ovl_fu_mean = GLP_Uniform (&ovl_fprog, "u_mean");
		ovl_fu_dbg = GLP_Uniform (&ovl_fprog, "u_dbg");
		GLP_Set1i (&ovl_fprog, GLP_Uniform (&ovl_fprog, "u_nrm"), 0);
		GLP_Use (NULL);
	}
	if (ovl_fprog_ok && ovl.ndetail && !ovl_dprog_built)
	{
		// the detail program (optional: without it detail materials draw their relief only, a developer line says so)
		ovl_dprog_built = 1;
		ovl_dprog_ok = GLP_Build (&ovl_dprog, "overlay relief detail", vs, fs, "#define DETAIL\n", attribs, 14);
		if (ovl_dprog_ok)
		{
			ovl_du_fogon = GLP_Uniform (&ovl_dprog, "u_fogon");
			ovl_du_lpos = GLP_Uniform (&ovl_dprog, "u_lpos");
			ovl_du_lcol = GLP_Uniform (&ovl_dprog, "u_lcol");
			ovl_du_ldir = GLP_Uniform (&ovl_dprog, "u_ldir");
			ovl_du_loff = GLP_Uniform (&ovl_dprog, "u_loff");
			ovl_du_mean = GLP_Uniform (&ovl_dprog, "u_mean");
			ovl_du_dbg = GLP_Uniform (&ovl_dprog, "u_dbg");
			ovl_du_dmean = GLP_Uniform (&ovl_dprog, "u_dmean");
			ovl_du_dnmean = GLP_Uniform (&ovl_dprog, "u_dnmean");
			ovl_du_dtile = GLP_Uniform (&ovl_dprog, "u_dtile");
			ovl_du_eye = GLP_Uniform (&ovl_dprog, "u_eye");
			GLP_Set1i (&ovl_dprog, GLP_Uniform (&ovl_dprog, "u_nrm"), 0);
			GLP_Set1i (&ovl_dprog, GLP_Uniform (&ovl_dprog, "u_dcol"), 1);
			GLP_Set1i (&ovl_dprog, GLP_Uniform (&ovl_dprog, "u_dnrm"), 2);
			GLP_Use (NULL);
		}
		else
			R_Printf (PRINT_DEVELOPER, "map overlay: the relief detail program did not build: detail materials draw without detail\n");
	}
	if (ovl_fprog_ok && ovl.nrspec && !ovl_sprog_built)
	{
		ovl_sprog_built = 1;
		ovl_sprog_ok = GLP_Build (&ovl_sprog, "overlay relief specular", vs, fs, "#define SPEC\n", attribs, 14);
		if (ovl_sprog_ok)
		{
			ovl_su_fogon = GLP_Uniform (&ovl_sprog, "u_fogon");
			ovl_su_lpos = GLP_Uniform (&ovl_sprog, "u_lpos");
			ovl_su_lcol = GLP_Uniform (&ovl_sprog, "u_lcol");
			ovl_su_ldir = GLP_Uniform (&ovl_sprog, "u_ldir");
			ovl_su_loff = GLP_Uniform (&ovl_sprog, "u_loff");
			ovl_su_spec = GLP_Uniform (&ovl_sprog, "u_spec");
			ovl_su_eye = GLP_Uniform (&ovl_sprog, "u_eye");
			ovl_su_rgh = GLP_Uniform (&ovl_sprog, "u_rgh");
			GLP_Set1i (&ovl_sprog, GLP_Uniform (&ovl_sprog, "u_tex"), 0);
			GLP_Set1i (&ovl_sprog, GLP_Uniform (&ovl_sprog, "u_lm"), 1);
			GLP_Set1i (&ovl_sprog, GLP_Uniform (&ovl_sprog, "u_nrm"), 2);
			GLP_Use (NULL);
		}
		else
			R_Printf (PRINT_DEVELOPER, "map overlay: the relief specular program did not build: relief draws without highlights\n");
	}
	return ovl_fprog_ok;
}

// the vertex buffer of the relief surfaces, at the first draw: the glpoly's 7 floats as they are now (positions bit for bit: the pass tests
// depth GL_EQUAL against the surface's own draw) and the frames and lights of rvert
static int OVL_ReliefBuffers (void)
{
	int		i, v;

	for (i = 0; i < ovl.nsurfs; i++)
	{
		const glpoly_t	*p = ovl.surfs[i].polys;

		if (ovl.rfirst[i] < 0 || !p)
			continue;
		for (v = 0; v < p->numverts; v++)
			memcpy (ovl.rvert + (size_t)(ovl.rfirst[i] + v) * OVL_RSTRIDE, p->verts[v], 7 * sizeof(float));
	}
	GLB_CreateStatic (&ovl.rvbo, GLC_ARRAY_BUFFER, ovl.rvert, ovl.nrvert * OVL_RSTRIDE);
	GLB_CreateStream (&ovl.ribo, GLC_ELEMENT_ARRAY_BUFFER, 4 << 20);
	GLV_Invalidate ();
	return ovl.rvbo.id && ovl.ribo.id;
}

static int OVL_RKeyCmp (const void *a, const void *b)
{
	const ovl_rkey_t	*x = (const ovl_rkey_t *)a, *y = (const ovl_rkey_t *)b;

	if (x->det != y->det)
		return x->det - y->det;
	if (x->rmap != y->rmap)
		return x->rmap - y->rmap;
	if (x->mat != y->mat)
		return x->mat - y->mat;
	if (x->tex != y->tex)
		return x->tex - y->tex;
	if (x->lm != y->lm)
		return x->lm - y->lm;
	return x->surf - y->surf;
}

// the lights' uniforms of one program (the first OVL_RLIGHTS lights of the file)
static void OVL_ReliefLightUniforms (glprog_t *pr, int upos, int ucol, int udir, int uoff)
{
	float	lpos[OVL_RLIGHTS * 4], lcol[OVL_RLIGHTS * 4], ldir[OVL_RLIGHTS * 4], loff[OVL_RLIGHTS];
	int		i, nl = ovl.nwl < OVL_RLIGHTS ? ovl.nwl : OVL_RLIGHTS;

	memset (lpos, 0, sizeof(lpos));
	memset (lcol, 0, sizeof(lcol));
	memset (ldir, 0, sizeof(ldir));
	memset (loff, 0, sizeof(loff));
	for (i = 0; i < nl; i++)
	{
		const ovl_wlight_t	*l = &ovl.wl[i];

		VectorCopy (l->pos, (lpos + i * 4));
		lpos[i * 4 + 3] = l->range;
		VectorCopy (l->rad, (lcol + i * 4));
		lcol[i * 4 + 3] = (float)l->kind;
		VectorCopy (l->dir, (ldir + i * 4));
		ldir[i * 4 + 3] = l->spot_scale;
		loff[i] = l->spot_offset;
	}
	GLP_Set4fvN (pr, upos, OVL_RLIGHTS, lpos);
	GLP_Set4fvN (pr, ucol, OVL_RLIGHTS, lcol);
	GLP_Set4fvN (pr, udir, OVL_RLIGHTS, ldir);
	GLP_Set1fv (pr, uoff, OVL_RLIGHTS, loff);
}

/*
OVL_DrawRelief: R_DrawWorld, after RW_Flush (every opaque world surface is in the frame). The frame's visible relief surfaces again,
multiplied by the relief factor (and, for materials with relief.specular, the highlights added), with depth GL_EQUAL.
*/
void OVL_DrawRelief (void)
{
	int			n = ovl.nrq, i, k, v, ni = 0, off, depthfunc = GL_LEQUAL, atest, blend, detail;
	unsigned	*idx;
	GLenum		bsrc, bdst;

	ovl.nrq = 0;
	if (!n || !ovl.active || ovl.model != r_worldmodel || !r_overlay_relief || !r_overlay_relief->value || !OVL_ReliefProgram ())
		return;
	detail = ovl_dprog_ok && r_overlay_detail && r_overlay_detail->value;
	if (!ovl.rvbo.id && !OVL_ReliefBuffers ())
		return;
	for (i = 0; i < n; i++)
	{
		const msurface_t	*s = &ovl.surfs[ovl.rq[i]];
		ovl_rkey_t			*rk = &ovl.rkeys[i];

		rk->surf = ovl.rq[i];
		rk->mat = ovl.info[rk->surf].mat;
		rk->det = detail && ovl.mats[rk->mat].detail;
		rk->rmap = ovl.mats[rk->mat].rmap;
		rk->tex = ovl.mats[rk->mat].has_rspec ? R_TextureAnimation (s->texinfo)->texnum : 0;
		rk->lm = ovl.mats[rk->mat].has_rspec ? s->lightmaptexturenum : 0;
	}
	qsort (ovl.rkeys, n, sizeof(ovl_rkey_t), OVL_RKeyCmp);
	for (i = 0; i < n; i++)
		ni += (ovl.surfs[ovl.rkeys[i].surf].polys->numverts - 2) * 3;
	if (ni * 4 > (4 << 20))
		ni = (4 << 20) / 4;
	idx = (unsigned *)GLB_StreamAlloc (&ovl.ribo, ni * 4, 4, &off);
	if (!idx)
		return;
	for (i = k = 0; i < n; i++)
	{
		int		base = ovl.rfirst[ovl.rkeys[i].surf], nv = ovl.surfs[ovl.rkeys[i].surf].polys->numverts;

		if (k + (nv - 2) * 3 > ni)
		{
			n = i;			// the stream is full (more than a million indices: not reached by pv_h)
			break;
		}
		for (v = 1; v < nv - 1; v++)
		{
			idx[k++] = base;
			idx[k++] = base + v;
			idx[k++] = base + v + 1;
		}
	}
	GLB_StreamCommit (&ovl.ribo);

	// state: the frame is multiplied (dst x (rgb + a)), depth equal, no depth or alpha writes, no alpha test
	qglGetIntegerv (GL_DEPTH_FUNC, &depthfunc);
	atest = qglIsEnabled (GL_ALPHA_TEST);
	blend = qglIsEnabled (GL_BLEND);
	GLS_BlendFunc (&bsrc, &bdst);
	qglDisable (GL_ALPHA_TEST);
	qglDepthFunc (GL_EQUAL);
	qglDepthMask (0);
	qglColorMask (1, 1, 1, 0);
	qglEnable (GL_BLEND);

	GLV_BindBuffer (GLC_ARRAY_BUFFER, ovl.rvbo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, OVL_RSTRIDE, (const void *)0);
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglTexCoordPointer (2, GL_FLOAT, OVL_RSTRIDE, (const void *)12);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglClientActiveTextureARB (GL_TEXTURE1_SGIS);
	qglTexCoordPointer (2, GL_FLOAT, OVL_RSTRIDE, (const void *)20);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglVertexAttribPointer (10, 3, GL_FLOAT, GL_FALSE, OVL_RSTRIDE, (const void *)28);
	qglEnableVertexAttribArray (10);
	qglVertexAttribPointer (11, 4, GL_FLOAT, GL_FALSE, OVL_RSTRIDE, (const void *)40);
	qglEnableVertexAttribArray (11);
	qglVertexAttribPointer (12, 4, GL_UNSIGNED_BYTE, GL_FALSE, OVL_RSTRIDE, (const void *)56);
	qglEnableVertexAttribArray (12);
	qglVertexAttribPointer (13, 4, GL_UNSIGNED_BYTE, GL_FALSE, OVL_RSTRIDE, (const void *)60);
	qglEnableVertexAttribArray (13);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, ovl.ribo.id);

	// pass 1: the relief, one draw per normal map
	qglBlendFunc (GL_DST_COLOR, GL_SRC_ALPHA);
	GLP_Use (&ovl_fprog);
	GLP_Set1f (&ovl_fprog, ovl_fu_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GLP_Set1f (&ovl_fprog, ovl_fu_dbg, r_overlay_relief->value);
	OVL_ReliefLightUniforms (&ovl_fprog, ovl_fu_lpos, ovl_fu_lcol, ovl_fu_ldir, ovl_fu_loff);
	for (i = 0, k = 0; i < n; )
	{
		int		e = i, cnt = 0;

		if (ovl.rkeys[i].det)
		{
			// the materials with detail, one draw per material with the detail program (the keys sort them last)
			const ovl_mat_t	*om = &ovl.mats[ovl.rkeys[i].mat];
			const ovl_rmap_t	*rm = &ovl.rmaps[ovl.rkeys[i].rmap];
			float			v4[4];

			while (e < n && ovl.rkeys[e].mat == ovl.rkeys[i].mat)
				cnt += (ovl.surfs[ovl.rkeys[e++].surf].polys->numverts - 2) * 3;
			if (i == 0 || !ovl.rkeys[i - 1].det)
			{
				GLP_Use (&ovl_dprog);
				GLP_Set1f (&ovl_dprog, ovl_du_fogon, GLS_FogOn () ? 1.0f : 0.0f);
				GLP_Set1f (&ovl_dprog, ovl_du_dbg, r_overlay_relief->value);
				GLP_Set3fv (&ovl_dprog, ovl_du_eye, r_origin);
				OVL_ReliefLightUniforms (&ovl_dprog, ovl_du_lpos, ovl_du_lcol, ovl_du_ldir, ovl_du_loff);
			}
			VectorCopy (rm->mean, v4);
			v4[3] = om->rk;
			GLP_Set4fv (&ovl_dprog, ovl_du_mean, v4);
			if (om->dcol >= 0)
				VectorCopy (ovl.dcols[om->dcol].mean, v4);
			else
				v4[0] = v4[1] = v4[2] = 1;
			v4[3] = om->dstr[0];
			GLP_Set4fv (&ovl_dprog, ovl_du_dmean, v4);
			VectorCopy (ovl.rmaps[om->dnrm >= 0 ? om->dnrm : ovl.rkeys[i].rmap].mean, v4);
			v4[3] = om->dstr[1];
			GLP_Set4fv (&ovl_dprog, ovl_du_dnmean, v4);
			v4[0] = om->dtile[0];
			v4[1] = om->dtile[1];
			v4[2] = om->dfade[0];
			v4[3] = om->dfade[1];
			GLP_Set4fv (&ovl_dprog, ovl_du_dtile, v4);
			GL_MBind (GL_TEXTURE0_SGIS, rm->image->texnum);
			GL_MBind (GL_TEXTURE1_SGIS, om->dcol >= 0 ? ovl.dcols[om->dcol].image->texnum : rm->image->texnum);
			qglSelectTextureSGIS (GL_TEXTURE0_SGIS + 2);
			qglBindTexture (GL_TEXTURE_2D, ovl.rmaps[om->dnrm >= 0 ? om->dnrm : ovl.rkeys[i].rmap].image->texnum);
			qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
			qglDrawElements (GL_TRIANGLES, cnt, GL_UNSIGNED_INT, (const void *)(size_t)(off + k * 4));
			PROF_COUNT (PROFC_WORLD_DRAWS, 1);
			k += cnt;
			i = e;
			continue;
		}
		while (e < n && !ovl.rkeys[e].det && ovl.rkeys[e].rmap == ovl.rkeys[i].rmap && ovl.mats[ovl.rkeys[e].mat].rk == ovl.mats[ovl.rkeys[i].mat].rk)
			cnt += (ovl.surfs[ovl.rkeys[e++].surf].polys->numverts - 2) * 3;
		if (ovl.rkeys[i].rmap == ovl.flatmap)
		{
			k += cnt;		// a material in the pass for its detail only, with r_overlay_detail 0: nothing to draw
			i = e;
			continue;
		}
		{
			const ovl_rmap_t	*rm = &ovl.rmaps[ovl.rkeys[i].rmap];
			float				mean[4];

			mean[0] = rm->mean[0];
			mean[1] = rm->mean[1];
			mean[2] = rm->mean[2];
			mean[3] = ovl.mats[ovl.rkeys[i].mat].rk;
			GLP_Set4fv (&ovl_fprog, ovl_fu_mean, mean);
			GL_MBind (GL_TEXTURE0_SGIS, rm->image->texnum);
			qglDrawElements (GL_TRIANGLES, cnt, GL_UNSIGNED_INT, (const void *)(size_t)(off + k * 4));
			PROF_COUNT (PROFC_WORLD_DRAWS, 1);
		}
		k += cnt;
		i = e;
	}

	// pass 2: the highlights of materials with relief.specular, one draw per (material, colour image, lightmap page)
	if (ovl.nrspec && ovl_sprog_ok)
	{
		qglBlendFunc (GL_ONE, GL_ONE);
		GLP_Use (&ovl_sprog);
		GLP_Set1f (&ovl_sprog, ovl_su_fogon, GLS_FogOn () ? 1.0f : 0.0f);
		GLP_Set3fv (&ovl_sprog, ovl_su_eye, r_origin);
		OVL_ReliefLightUniforms (&ovl_sprog, ovl_su_lpos, ovl_su_lcol, ovl_su_ldir, ovl_su_loff);
		for (i = 0, k = 0; i < n; )
		{
			const ovl_rkey_t	*r0 = &ovl.rkeys[i];
			const ovl_mat_t		*om = &ovl.mats[r0->mat];
			int					e = i, cnt = 0;

			while (e < n && ovl.rkeys[e].rmap == r0->rmap && ovl.rkeys[e].mat == r0->mat && ovl.rkeys[e].tex == r0->tex && ovl.rkeys[e].lm == r0->lm)
				cnt += (ovl.surfs[ovl.rkeys[e++].surf].polys->numverts - 2) * 3;
			if (om->has_rspec)
			{
				float	a = om->rrough * om->rrough;

				GLP_Set3fv (&ovl_sprog, ovl_su_spec, om->rspec);
				GLP_Set1f (&ovl_sprog, ovl_su_rgh, a * a);
				GL_MBind (GL_TEXTURE0_SGIS, r0->tex);
				GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum(r0->lm));
				qglSelectTextureSGIS (GL_TEXTURE0_SGIS + 2);
				qglBindTexture (GL_TEXTURE_2D, ovl.rmaps[r0->rmap].image->texnum);
				qglSelectTextureSGIS (gl_state.currenttmu ? GL_TEXTURE1_SGIS : GL_TEXTURE0_SGIS);
				qglDrawElements (GL_TRIANGLES, cnt, GL_UNSIGNED_INT, (const void *)(size_t)(off + k * 4));
				PROF_COUNT (PROFC_WORLD_DRAWS, 1);
			}
			k += cnt;
			i = e;
		}
	}

	// back to what the world draw left
	qglDisableVertexAttribArray (13);
	qglDisableVertexAttribArray (12);
	qglDisableVertexAttribArray (11);
	qglDisableVertexAttribArray (10);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);			// unit 1
	qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLP_Use (NULL);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	qglBlendFunc (bsrc, bdst);
	if (!blend)
		qglDisable (GL_BLEND);
	qglColorMask (1, 1, 1, 1);
	qglDepthMask (1);
	qglDepthFunc (depthfunc);
	if (atest)
		qglEnable (GL_ALPHA_TEST);
}

/*
OVL_Finish: end of Mod_LoadBrushModel (leaves and nodes are loaded).
*/
void OVL_Finish (model_t *mod)
{
	int		i, cap = 0, unseen = 0, *hidx, *fleaf, nfl = 0, prevfirst = -1, prevnum = 0;
	float	*fbox;

	if (!ovl.model || ovl.model != mod)
		return;
	{
		// what each drip emitter's drops land on (the map's solid or water, the overlay's surfaces); a problem refuses the overlay
		const char	*why = DRIP_Finish (mod, ovl.file);

		if (why)
		{
			OVL_Refuse ("%s", why);
			OVL_Fail ();
			return;
		}
		if (DRIP_Count ())
			r_logstats.map.overlay_drips = DRIP_Count ();
	}
	if (!mod->numovlsurfaces)
	{
		if (DRIP_Count ())
		{
			Com_sprintf (r_logstats.map.overlay_file, sizeof(r_logstats.map.overlay_file), "%s", ovl.file);
			r_logstats.map.overlay_used = 1;
			R_Printf (PRINT_DEVELOPER, "map overlay: %s: no pieces, %d drip emitters\n", ovl.file, DRIP_Count ());
		}
		OVL_Clear ();
		return;
	}
	OVL_FreeParse ();

	// the hidden faces: their leaves (the non-solid leaves of model 0 that list them) and their boxes. fleaf: nhideset + 1 offsets, then the leaves
	hidx = (int *)R_Malloc (mod->numsurfaces * sizeof(int), "OVL_Finish");
	memset (hidx, 255, mod->numsurfaces * sizeof(int));
	for (i = 0; i < ovl.nhideset; i++)
		hidx[ovl.hideset[i]] = i;
	for (i = 0; i < mod->numleafs; i++)
	{
		mleaf_t	*l = &mod->leafs[i];
		int		m;

		if (l->contents == CONTENTS_SOLID || l->cluster < 0)
			continue;
		for (m = 0; m < l->nummarksurfaces; m++)
		{
			int		f = (int)(l->firstmarksurface[m] - mod->surfaces);

			if (f >= 0 && f < mod->numsurfaces && hidx[f] >= 0)
				nfl++;
		}
	}
	fleaf = (int *)R_Calloc (ovl.nhideset + 1 + nfl + 1, sizeof(int), "OVL_Finish");
	for (i = 0; i < mod->numleafs; i++)
	{
		mleaf_t	*l = &mod->leafs[i];
		int		m;

		if (l->contents == CONTENTS_SOLID || l->cluster < 0)
			continue;
		for (m = 0; m < l->nummarksurfaces; m++)
		{
			int		f = (int)(l->firstmarksurface[m] - mod->surfaces);

			if (f >= 0 && f < mod->numsurfaces && hidx[f] >= 0)
				fleaf[hidx[f] + 1]++;
		}
	}
	for (i = 0; i < ovl.nhideset; i++)
		fleaf[i + 1] += fleaf[i];
	{
		int		*fill = (int *)R_Malloc ((ovl.nhideset + 1) * sizeof(int), "OVL_Finish");

		memcpy (fill, fleaf, (ovl.nhideset + 1) * sizeof(int));
		for (i = 0; i < mod->numleafs; i++)
		{
			mleaf_t	*l = &mod->leafs[i];
			int		m;

			if (l->contents == CONTENTS_SOLID || l->cluster < 0)
				continue;
			for (m = 0; m < l->nummarksurfaces; m++)
			{
				int		f = (int)(l->firstmarksurface[m] - mod->surfaces);

				if (f >= 0 && f < mod->numsurfaces && hidx[f] >= 0)
					fleaf[ovl.nhideset + 1 + fill[hidx[f]]++] = i;
			}
		}
		free (fill);
	}
	fbox = (float *)R_Malloc ((ovl.nhideset + 1) * 6 * sizeof(float), "OVL_Finish");
	for (i = 0; i < ovl.nhideset; i++)
	{
		const msurface_t	*f = &mod->surfaces[ovl.hideset[i]];
		float				*b = fbox + i * 6;
		int					e, k;

		b[0] = b[1] = b[2] = 1e30f;
		b[3] = b[4] = b[5] = -1e30f;
		for (e = 0; e < f->numedges; e++)
		{
			int			se = mod->surfedges[f->firstedge + e];
			const float	*v = mod->vertexes[se >= 0 ? mod->edges[se].v[0] : mod->edges[-se].v[1]].position;

			for (k = 0; k < 3; k++)
			{
				b[k] = min (b[k], v[k]);
				b[k + 3] = max (b[k + 3], v[k]);
			}
		}
	}

	for (i = 0; i < ovl.nsurfs; i++)
	{
		ovl_sinfo_t			*in = &ovl.info[i];
		const ovl_piece_t	*pc = &ovl.pieces[in->piece];
		float				mn[3], mx[3];
		int					k, nbox;

		for (k = 0; k < 3; k++)
		{
			mn[k] = in->mins[k] - OVL_LEAF_EPS;
			mx[k] = in->maxs[k] + OVL_LEAF_EPS;
		}
		in->firstleaf = ovl.nleafs;
		OVL_BoxLeafs (mod, mod->nodes + mod->submodels[0].headnode, mn, mx, &cap);
		nbox = ovl.nleafs - in->firstleaf;
		// surfaces on a hidden face are drawn in its place (OVL_DrawHosted); the others are seen through their piece's hidden faces, or
		// (inside solid, a piece without a hide list) through the overlay's
		if (in->host < 0 && (pc->numhide || !nbox)
			&& OVL_SeenThrough (mod, in, pc->numhide ? ovl.hide + pc->firsthide : ovl.hideset, pc->numhide ? pc->numhide : ovl.nhideset,
				hidx, fleaf, fbox, in->firstleaf, &cap))
		{
			ovl.nthrough++;
			if (!nbox)
				ovl.nthrough_solid++;
		}
		in->numleafs = ovl.nleafs - in->firstleaf;
		if (!in->numleafs)
		{
			unseen++;
			if (!pc->numhide)
				ovl.ncovered++;
		}
		// the same leaf list as the surface before (the surfaces of a piece near the same faces): shared, and OVL_Draw tests it once
		if (prevfirst >= 0 && in->numleafs == prevnum && !memcmp (ovl.leafs + in->firstleaf, ovl.leafs + prevfirst, prevnum * sizeof(int)))
		{
			ovl.nleafs = in->firstleaf;
			in->firstleaf = prevfirst;
		}
		prevfirst = in->firstleaf;
		prevnum = in->numleafs;
	}
	free (hidx);
	free (fleaf);
	free (fbox);
	ovl.leafframe = (int *)R_Calloc (mod->numleafs + 1, sizeof(int), "OVL_Finish");
	ovl.leafbits = (int *)R_Calloc (mod->numleafs + 1, sizeof(int), "OVL_Finish");
	ovl.usable = RW_WorldShaderReady ();
	if (ovl.usable && ovl.nwater && !OVL_WaterProgram ())
		ovl.usable = 0;		// the water's lit translucent pass cannot be drawn: the whole map draws as 1999 (never half an overlay)
	if (ovl.nripple)
		OVL_WaterLights (mod);
	for (i = 0, ovl.maxeq = 0; i < ovl.nsurfs; i++)
		if (ovl.mats[ovl.info[i].mat].emissive)
			ovl.maxeq++;
	if (ovl.maxeq)
		ovl.eq = (int *)R_Malloc ((size_t)ovl.maxeq * sizeof(int), "OVL_Finish");
	if (ovl.nrelief)
	{
		OVL_PickReliefLights (mod);
		ovl.rq = (int *)R_Malloc ((size_t)ovl.nsurfs * sizeof(int), "OVL_Finish");
		ovl.rkeys = (ovl_rkey_t *)R_Malloc ((size_t)ovl.nsurfs * sizeof(ovl_rkey_t), "OVL_Finish");
		for (i = 0; i < ovl.nsurfs; i++)
			if (ovl.rfirst[i] >= 0 && ovl.mats[ovl.info[i].mat].has_rspec)
				ovl.nrspec++;
	}
	// one line in normal play (it shows in the notify area for the first seconds); the details with developer 1
	{
		char	lights[64] = "";

		if (ovl.nlights && ovl.nrelief)
			Com_sprintf (lights, sizeof(lights), ", %d lights (relief%s)", ovl.nlights, ovl.nripple ? " and water highlights" : "");
		else if (ovl.nlights && ovl.nripple)
			Com_sprintf (lights, sizeof(lights), ", %d lights (water highlights only)", ovl.nlights);
		else if (ovl.nlights)
			Com_sprintf (lights, sizeof(lights), ", %d lights not applied", ovl.nlights);	// KHR_lights_punctual (said once, here)
		Com_sprintf (r_logstats.map.overlay_file, sizeof(r_logstats.map.overlay_file), "%s", ovl.file);	// gl_logstats.c
		r_logstats.map.overlay_pieces = ovl.npieces;
		r_logstats.map.overlay_surfs = ovl.nsurfs;
		r_logstats.map.overlay_hidden = ovl.nhideset;
		r_logstats.map.overlay_used = ovl.usable ? 1 : 0;
		r_logstats.map.overlay_lights_ignored = ovl.nlights;
		if (ovl.usable)	// a used overlay is fields of the map.load event (gl_logstats.c); this line is debug
			R_Printf (PRINT_DEVELOPER, "map overlay: %s: %d pieces, %d surfaces, %d faces hidden%s\n", ovl.file, ovl.npieces, ovl.nsurfs, ovl.nhideset, lights);
		else		// as a refusal: said at the first world frame
			OVL_Notice ("map overlay: %s: %d pieces, %d surfaces, %d faces hidden%s%s\n", ovl.file, ovl.npieces, ovl.nsurfs, ovl.nhideset, lights,
				RW_WorldShaderReady () ? "; NOT USED: the water program did not build, the map draws as 1999"
				: "; NOT USED: the world lighting shader path is not available, the map draws as 1999");
	}
	if (ovl.nwater || ovl.fogmode != OVL_FOG_MAP)
	{
		char	fog[96] = "the map's fog";

		if (ovl.fogmode == OVL_FOG_OFF)
			Ovl_Copy (fog, "fog off", sizeof(fog));
		else if (ovl.fogmode == OVL_FOG_SET)
			Com_sprintf (fog, sizeof(fog), "fog %g %g %g, density %g", ovl.fogcolor[0], ovl.fogcolor[1], ovl.fogcolor[2], ovl.fogdensity);
		R_Printf (PRINT_DEVELOPER, "map overlay: %s: %s; %d water surfaces (lit, translucent pass), %d water or translucent face ids hidden\n", ovl.file, fog,
			ovl.nwater, ovl.nwaterhide);
	}
	if (ovl.bloom)
		R_Printf (PRINT_DEVELOPER, "map overlay: %s: bloom asked for: strength %g, threshold %g, radius %g, emissive %g (-1: the cvar's value); used while r_bloom is 1\n",
			ovl.file, ovl.bloomv[0], ovl.bloomv[1], ovl.bloomv[2], ovl.bloomv[3]);
	if (ovl.nripple)
	{
		// the program is optional (GLSL 1.20 with derivatives); without it the water draws without ripples or highlights
		int		ok = ovl.usable && OVL_RippleProgram ();

		R_Printf (PRINT_DEVELOPER, "map overlay: %s: %d water surfaces with ripples, %d lights, %d light-surface pairs (%d left out: the map is in between)%s\n",
			ovl.file, ovl.nripple, ovl.nwl, ovl.nwpairs, ovl.nwblocked, ok || !ovl.usable ? "" : "; the ripple program did not build: the water draws without highlights");
	}
	if (ovl.nrelief)
	{
		// the relief pass is optional like the ripples: without its program the overlay draws without relief
		int		ok = ovl.usable && OVL_ReliefProgram ();
		int		k, px = 0;

		for (k = 0; k < ovl.nrmaps; k++)
			px += ovl.rmaps[k].w * ovl.rmaps[k].h;
		R_Printf (PRINT_DEVELOPER, "map overlay: %s: relief on %d surfaces, %d normal maps (%.1f MB with mips), %d of %d lights used, %d light-surface pairs "
			"(%d left out), tangents %d generated / %d from TANGENT, %d triangles without TEXCOORD_0 area drawn without relief, "
			"%d surfaces with specular%s\n", ovl.file, ovl.nrelief, ovl.nrmaps,
			px * 4.0 * 4.0 / 3.0 / 1048576.0, ovl.nwl < OVL_RLIGHTS ? ovl.nwl : OVL_RLIGHTS, ovl.nwl, ovl.nrpairs, ovl.nrblocked, ovl.nrgen, ovl.nrgiven, ovl.nrnoarea, ovl.nrspec,
			ok || !ovl.usable ? "" : "; the relief program did not build: the overlay draws without relief");
		if (ovl.ndetail)
		{
			// the detail tiles (GPU memory: RGBA8 with mips, 4/3 of level 0)
			int		nd = 0, dn = 0, dpx = 0;

			for (k = 0; k < ovl.ndcols; k++)
				dpx += ovl.dcols[k].w * ovl.dcols[k].h;
			for (k = 0; k < ovl.nmats; k++)
				if (ovl.mats[k].detail)
					nd++;
			for (k = 0; k < ovl.nrmaps; k++)
			{
				int		m;

				for (m = 0; m < ovl.nmats; m++)
					if (ovl.mats[m].detail && ovl.mats[m].dnrm == k)
						break;
				if (m < ovl.nmats)
				{
					dn++;
					dpx += ovl.rmaps[k].w * ovl.rmaps[k].h;
				}
			}
			R_Printf (PRINT_DEVELOPER, "map overlay: %s: detail on %d surfaces of %d materials, %d colour tiles and %d normal tiles (%.1f MB with mips)%s\n",
				ovl.file, ovl.ndetail, nd, ovl.ndcols, dn, dpx * 4.0 * 4.0 / 3.0 / 1048576.0,
				!ok || ovl_dprog_ok ? "" : "; the detail program did not build: detail materials draw without detail");
		}
	}
	R_Printf (PRINT_DEVELOPER, "map overlay: %s: %d surfaces: %d copies of a hidden face (%d of those with its lightmap), %d more on one, %d world-shader only, "
		"%d unlit; %d lightmap pages\n", ovl.file, ovl.nsurfs, ovl.ncopies, ovl.naliases, ovl.nhosted - ovl.ncopies, ovl.ngpu, ovl.nunlit, ovl.npages);
	R_Printf (PRINT_DEVELOPER, "map overlay: %s: visibility: %d surfaces seen through hidden faces (%d of them inside solid), %d in no leaf "
		"(%d inside solid with no hidden face near: covered by the map, never drawn)\n", ovl.file, ovl.nthrough, ovl.nthrough_solid, unseen, ovl.ncovered);
	if (ovl.ndegenerate || ovl.nhosted > ovl.ncopies)
		R_Printf (PRINT_DEVELOPER, "map overlay: %s: %d degenerate triangles (no area); "
			"triangles on a hidden face not merged into its polygon: %d groups with other vertices, %d not covering it, %d with a seam, %d missing a corner\n",
			ovl.file, ovl.ndegenerate, ovl.mergefail[0], ovl.mergefail[1], ovl.mergefail[2], ovl.mergefail[3]);
	if (r_overlay_diag->value == 2)
		R_Printf (PRINT_ALL, "ovldiag copies not on the face's page: texinfo %d, no samples %d, styles %d, rectangle %d, samples %d%c", ovl.aliasfail[0],
			ovl.aliasfail[1], ovl.aliasfail[2], ovl.aliasfail[3], ovl.aliasfail[4], 10);
	if ((ovl.nripple || ovl.nrelief) && ovl.ignored[0])
		R_Printf (PRINT_DEVELOPER, "map overlay: %s: not applied in this version: %s; the lights light %s only\n", ovl.file, ovl.ignored,
			ovl.nrelief ? (ovl.nripple ? "the relief and the water highlights" : "the relief") : "the water highlights");
	else if (!ovl.nripple && !ovl.nrelief && (ovl.ignored[0] || ovl.nlights))
		R_Printf (PRINT_DEVELOPER, "map overlay: %s: not applied in this version: %s%s%d lights (KHR_lights_punctual)\n", ovl.file, ovl.ignored,
			ovl.ignored[0] ? "; " : "", ovl.nlights);
	free (ovl.tris);
	ovl.tris = NULL;
	for (i = 0; i < ovl.nlm; i++)
	{
		free (ovl.lm[i].rgb);
		ovl.lm[i].rgb = NULL;
	}
	ovl.active = 0;
	ovl.off_said = 0;
}

// Mod_Free of a brush model: the overlay's memory (the surface array was malloc'd here)
void OVL_FreeModel (model_t *mod)
{
	msurface_t	*arr;

	if (!ovl.surfarray || mod->surfaces != ovl.surfarray)
		return;
	arr = ovl.surfarray;
	OVL_Clear ();
	ovl.surfarray = NULL;
	free (arr);
}

static void OVL_SetHidden (int on)
{
	int		i;

	for (i = 0; i < ovl.nhideset; i++)
		if (on)
			ovl.model->surfaces[ovl.hideset[i]].flags |= SURF_HIDDEN_OVL;
		else
			ovl.model->surfaces[ovl.hideset[i]].flags &= ~SURF_HIDDEN_OVL;
	ovl.active = on;
}

/*
OVL_Frame: R_DrawWorld, before the traversal. The overlay is drawn only while the world lighting shader path is selected; with the CPU
lightmap path (gl_dynamic 0, gl_lightmap, gl_saturatelighting, mono lightmaps) the hidden faces come back and the map draws as 1999.
*/
void OVL_Frame (void)
{
	int		want;

	OVL_SayNotice ();		// after the load's Con_ClearNotify, so the line shows on screen
	ovl.drawn = 0;
	ovl.naq = 0;
	ovl.nrq = 0;
	ovl.neq = 0;
	if (!ovl.model || ovl.model != r_worldmodel || !r_worldmodel->numovlsurfaces || !ovl.usable)
		return;
	want = RW_OverlayPathOn ();
	if (want == ovl.active)
		return;
	OVL_SetHidden (want);
	if (!want)
	{
		R_Printf (PRINT_ALL, "map overlay: off while the CPU lightmap path is selected (gl_dynamic 0, gl_lightmap, gl_saturatelighting or gl_monolightmap): the map draws as 1999\n");
		ovl.off_said = 1;
	}
	else if (ovl.off_said)
		R_Printf (PRINT_ALL, "map overlay: on again\n");
}

// R_MarkLights' walk (gl_light.c) for one light, recording the leaves it reaches instead of marking node surfaces
static void OVL_LightLeafs (dlight_t *dlight, int lightBit, mnode_t *node)
{
	int		leafIndex;

	while (node->contents == -1)
	{
		float	planeDist = DotProduct (dlight->origin, node->plane->normal) - node->plane->dist;

		if (planeDist > dlight->intensity)
			node = node->children[0];
		else if (planeDist < -dlight->intensity)
			node = node->children[1];
		else
		{
			OVL_LightLeafs (dlight, lightBit, node->children[0]);
			node = node->children[1];
		}
	}

	leafIndex = (int)((mleaf_t *)node - ovl.model->leafs);
	if (ovl.leafframe[leafIndex] != r_framecount)
	{
		ovl.leafframe[leafIndex] = r_framecount;
		ovl.leafbits[leafIndex] = 0;
	}
	ovl.leafbits[leafIndex] |= lightBit;
}

// the frame's dynamic lights of the hostless surfaces: the leaves each light reaches (one-surface lights are left out: they light the
// first BSP surface along their segment, and a hostless surface is not a BSP surface)
static int OVL_LightsReach (void)
{
	int			lightNum, numLights, anyWalked = 0;
	dlight_t	*dlight;

	numLights = r_newrefdef.num_dlights < 32 ? r_newrefdef.num_dlights : 32;
	for (lightNum = 0, dlight = r_newrefdef.dlights; lightNum < numLights; lightNum++, dlight++)
	{
		if (*(int *)&dlight->kp_ext[0])
			continue;		// a one-surface light
		OVL_LightLeafs (dlight, 1 << lightNum, ovl.model->nodes);
		anyWalked = 1;
	}
	return anyWalked;
}

/*
Dynamic lights of an overlay surface (the bits GL_RenderLightmappedPoly, WL_Lights and R_AddDynamicLights read):
- on a hidden face (OVL_TriHost): that face's bits of this frame, which R_MarkLights / R_MarkLineLight still set: a copy is lit as the face;
- else the lights whose R_MarkLights walk reaches one of the surface's leaves and whose plane distance is within their intensity (an assumed
  equivalent of the walk's test at the node that holds a BSP face).
*/
static void OVL_LightSurface (msurface_t *surf, const ovl_sinfo_t *info, int leavesReached)
{
	int		lightNum, leaf, numLights, lightBits = 0;

	if (info->host >= 0)
	{
		const msurface_t	*host = &ovl.model->surfaces[info->host];

		if (host->dlightframe == r_framecount)
		{
			surf->dlightframe = host->dlightframe;
			surf->dlightbits = host->dlightbits;
		}
		return;
	}
	if (!leavesReached)
		return;

	for (leaf = 0; leaf < info->numleafs; leaf++)
	{
		int		leafIndex = ovl.leafs[info->firstleaf + leaf];

		if (ovl.leafframe[leafIndex] == r_framecount)
			lightBits |= ovl.leafbits[leafIndex];
	}

	// lights farther from the surface's plane than their radius do not reach it
	numLights = r_newrefdef.num_dlights < 32 ? r_newrefdef.num_dlights : 32;
	for (lightNum = 0; lightNum < numLights; lightNum++)
	{
		const dlight_t	*dlight = &r_newrefdef.dlights[lightNum];

		if (!(lightBits & (1 << lightNum)))
			continue;
		if (fabs (DotProduct (dlight->origin, surf->plane->normal) - surf->plane->dist) > dlight->intensity)
			lightBits &= ~(1 << lightNum);
	}

	if (lightBits)
	{
		surf->dlightframe = r_framecount;
		surf->dlightbits = lightBits;
	}
}

/*
OVL_DrawHosted: R_RecursiveWorldNode reached hidden face f, visible and facing the eye: the overlay surfaces that lie on it are drawn in its
place (the traversal's order, so the buckets and the order of draws where faces meet are the original's).
*/
void OVL_DrawHosted (msurface_t *f)
{
	int		i;

	if (!ovl.active || ovl.model != r_worldmodel || !ovl.facehost || r_overlay_diag->value == 1)
		return;
	for (i = ovl.facehost[f - ovl.model->surfaces]; i >= 0; i = ovl.hostnext[i])
	{
		msurface_t	*s = &ovl.surfs[i];

		s->visframe = r_framecount;
		if (!gl_flashblend->value)
			OVL_LightSurface (s, &ovl.info[i], 0);
		if (s->texinfo->wmat->refl_strength > 0)
			R_AddReflSurface (s);
		R_DrawOverlaySurface (s);
		ovl.drawn++;
		if (ovl.rfirst && ovl.rfirst[i] >= 0 && ovl.rq && ovl.nrq < ovl.nsurfs)
			ovl.rq[ovl.nrq++] = i;		// its relief, after RW_Flush
		if (ovl.eq && ovl.neq < ovl.maxeq && ovl.mats[ovl.info[i].mat].emissive)
			ovl.eq[ovl.neq++] = i;		// a bloom source
	}
}

/*
OVL_Draw: R_DrawWorld, after the BSP traversal and before RW_Flush. A surface is drawn when one of its leaves is in the PVS (visframe) and its
area is open, its box is in the frustum and the eye is on its front side: then it goes the way of a BSP face (GL_RenderLightmappedPoly).
*/
void OVL_Draw (void)
{
	int			i, k, reach, lastfirst = -1, lastnum = 0, lastvis = 0;
	const byte	*areabits = r_newrefdef.areabits;
	const float	*org = R_ModelOrg ();
	mleaf_t		*leafs;

	if (!ovl.active || ovl.model != r_worldmodel)
		return;
	if (!r_overlay_diag)
		r_overlay_diag = ri.Cvar_Get ("r_overlay_diag", "0", 0);
	if (r_overlay_diag->value == 1)
		return;			// diagnostic: the hidden faces stay hidden and the overlay is not drawn (the holes show where it draws)
	leafs = ovl.model->leafs;
	reach = !gl_flashblend->value && ovl.nhosted < ovl.nsurfs && OVL_LightsReach ();
	for (i = 0; i < ovl.nsurfs; i++)
	{
		ovl_sinfo_t	*in = &ovl.info[i];
		msurface_t	*s = &ovl.surfs[i];

		if (in->host >= 0)
			continue;		// drawn in its face's place (OVL_DrawHosted)
		if (in->firstleaf != lastfirst || in->numleafs != lastnum)
		{
			// one test per leaf list (neighbouring surfaces share theirs: OVL_Finish)
			for (k = 0; k < in->numleafs; k++)
			{
				mleaf_t	*l = leafs + ovl.leafs[in->firstleaf + k];

				if (l->visframe == r_visframecount && (!areabits || (areabits[l->area >> 3] & (1 << (l->area & 7)))))
					break;
			}
			lastfirst = in->firstleaf;
			lastnum = in->numleafs;
			lastvis = k < in->numleafs;
		}
		if (!lastvis)
			continue;
		if (R_CullBox (in->mins, in->maxs))
			continue;
		// the plane side test of R_RecursiveWorldNode (side 0 when the eye is on or in front of the plane)
		if ((DotProduct (org, s->plane->normal) - s->plane->dist < 0) != ((s->flags & SURF_PLANEBACK) != 0))
			continue;
		s->visframe = r_framecount;
		if (!gl_flashblend->value)
			OVL_LightSurface (s, in, reach);
		if (s->texinfo->wmat->refl_strength > 0)
			R_AddReflSurface (s);
		R_DrawOverlaySurface (s);
		ovl.drawn++;
		if (ovl.rfirst && ovl.rfirst[i] >= 0 && ovl.rq && ovl.nrq < ovl.nsurfs)
			ovl.rq[ovl.nrq++] = i;		// its relief, after RW_Flush
		if (ovl.eq && ovl.neq < ovl.maxeq && ovl.mats[ovl.info[i].mat].emissive)
			ovl.eq[ovl.neq++] = i;		// a bloom source
	}
	ovl.drawn_frame = ovl.drawn;
	PROF_COUNT (PROFC_OVL_SURFS, ovl.drawn);
}

/*
OVL_LightPaint: LP_MarkSurfaces painted BSP face f (the map's .pnt at load, burn marks in play): the overlay surfaces lying on it take
the same paint into their own samples (LP_PaintSurface with their own plane and lightmap vectors), so a copy of a face shows the face's
marks. Surfaces on no hidden face get no lightpaint.
*/
void OVL_LightPaint (lightpaint_t *lp, msurface_t *f)
{
	int		i;

	if (!ovl.facehost || !ovl.model || f < ovl.model->surfaces || f >= ovl.model->surfaces + ovl.model->numsurfaces)
		return;
	for (i = ovl.facehost[f - ovl.model->surfaces]; i >= 0; i = ovl.hostnext[i])
	{
		msurface_t	*s = &ovl.surfs[i];

		if ((s->flags & SURF_OVL_GPU) || !s->samples)
			continue;
		LP_PaintSurface (lp, s, DotProduct (lp->origin, s->plane->normal) - s->plane->dist);
		ovl.npaints++;
		s->flags |= 0x100;
		WL_SurfaceChanged (s);
	}
}

// r_shot: the overlay's numbers at a shot frame, appended to <gamedir>/kpshotlights.log beside the shot's dynamic-light line (a console line
// would show in the notify area of the following shots)
void OVL_ShotLine (int frame)
{
	char	path[MAX_OSPATH];
	FILE	*f;

	if (!ovl.model || ovl.model != r_worldmodel || !r_worldmodel->numovlsurfaces)
		return;
	Com_sprintf (path, sizeof(path), "%s/kpshotlights.log", ri.FS_Gamedir ());
	f = fopen (path, "a");
	if (!f)
		return;
	fprintf (f, "map overlay: world frame %d: %s, %d of %d overlay surfaces drawn, %d faces hidden\n", frame,
		ovl.active ? "on" : "off", ovl.drawn_frame, ovl.nsurfs, ovl.active ? ovl.nhideset : 0);
	if (r_overlay_diag && r_overlay_diag->value == 2)
	{
		// development: every drawn surface against its host face (what the draw path reads)
		int		i, k, bad = 0, n = 0;

		for (i = 0; i < ovl.nsurfs; i++)
		{
			msurface_t			*s = &ovl.surfs[i];
			const msurface_t	*h;
			int					smax, tmax, hs, ht, x, y, nst, mis = 0;
			char				why[160] = "";

			if (s->visframe != r_framecount)
				continue;
			n++;
			if (ovl.info[i].host < 0)
			{
				fprintf (f, "  surf %d: no host\n", i);
				continue;
			}
			h = &ovl.model->surfaces[ovl.info[i].host];
			if (memcmp (s->styles, h->styles, 4))
				Ovl_Cat (why, " styles", sizeof(why));
			for (k = 0; k < 4 && s->styles[k] != 255; k++)
				if (s->cached_light[k] != h->cached_light[k])
					Ovl_Cat (why, " cached_light", sizeof(why));
			if ((s->dlightframe == r_framecount) != (h->dlightframe == r_framecount) || (s->dlightframe == r_framecount && s->dlightbits != h->dlightbits))
				Ovl_Cat (why, " dlights", sizeof(why));
			if (s->texinfo->wmat != h->texinfo->wmat)
				Ovl_Cat (why, " wmat", sizeof(why));
			if (s->texinfo->image != h->texinfo->image || s->texinfo->next != h->texinfo->next)
				Ovl_Cat (why, " image", sizeof(why));
			if (s->texinfo->flags != h->texinfo->flags)
				Ovl_Cat (why, " flags", sizeof(why));
			if (!s->samples != !h->samples)
				Ovl_Cat (why, " samples-null", sizeof(why));
			smax = (s->extents[0] >> 4) + 1;
			tmax = (s->extents[1] >> 4) + 1;
			hs = (h->extents[0] >> 4) + 1;
			ht = (h->extents[1] >> 4) + 1;
			for (nst = 0; nst < 4 && s->styles[nst] != 255; nst++)
				;
			if (s->samples && h->samples)
				for (k = 0; k < nst; k++)
					for (y = 0; y < tmax; y++)
						for (x = 0; x < smax; x++)
						{
							int		hx = s->light_s - h->light_s + x, hy = s->light_t - h->light_t + y;

							if (hx < 0 || hy < 0 || hx >= hs || hy >= ht)
							{
								mis++;
								continue;
							}
							if (memcmp (s->samples + ((k * tmax + y) * smax + x) * 3, h->samples + ((k * ht + hy) * hs + hx) * 3, 3))
							{
								const byte	*a = s->samples + ((k * tmax + y) * smax + x) * 3, *b = h->samples + ((k * ht + hy) * hs + hx) * 3;

								if (!mis)
									Com_sprintf (why + strlen (why), sizeof(why) - (int)strlen (why), " [%d %d %d vs %d %d %d]", a[0], a[1], a[2], b[0], b[1], b[2]);
								mis++;
							}
						}
			if (mis)
				Ovl_Cat (why, " sample-texels", sizeof(why));
			if (why[0])
			{
				bad++;
				fprintf (f, "  surf %d host %d %s:%s (rect %d,%d %dx%d host %d,%d %dx%d, lm %d host %d, %d texels, styles %d %d %d %d host %d %d %d %d)\n",
					i, ovl.info[i].host, s->texinfo->image->name, why, s->light_s, s->light_t, smax, tmax, h->light_s, h->light_t, hs, ht,
					s->lightmaptexturenum, h->lightmaptexturenum, mis, s->styles[0], s->styles[1], s->styles[2], s->styles[3],
					h->styles[0], h->styles[1], h->styles[2], h->styles[3]);
			}
		}
		fprintf (f, "  %d drawn, %d differ from their host face; %d lightpaints taken over\n", n, bad, ovl.npaints);
	}
	fclose (f);
}
