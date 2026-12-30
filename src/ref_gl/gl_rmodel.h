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
 * gl_rmodel.h (include after gl_local.h): the internal render-model representation.
 *
 * rmodel_t is parsed once at load time from the model file, through the same "hunk image" retail's loaders build
 * (ofs_end zero bytes overlaid with the sections the loader copies, at the same offsets; reads beyond
 * the image are zero), so a file retail loads and draws is loaded and drawn the same.
 */
#ifndef GL_RMODEL_H
#define GL_RMODEL_H

#define RM_MAX_FRAMES	1024			// sfxentry_t.framemask is 128 bytes; the largest model in the install has 930 frames
#define RM_MAX_RENDERVERTS	65535		// 16-bit indices
#define RM_MAX_POSEVERTS_EXT	(1 << 22)
#define RM_MAX_RENDERVERTS_EXT	(1 << 22)

extern int rm_ext_limits;

typedef enum { RM_SRC_MD2, RM_SRC_MDX } rm_source_t;

// loader notes (digest "notes=" column): cases where retail reads or writes memory it does not own, or uses a value the
// file does not declare. Bit values are the legacy digest's.
#define RM_NOTE_SHORTFILE	0x01	// a section copy reads beyond the end of the file (retail: heap bytes; here: zero)
#define RM_NOTE_OUTSIDE		0x02	// a section copy or offset lies beyond ofs_end (retail: writes past the hunk block)
#define RM_NOTE_BADSECTION	0x04	// negative offset or count
#define RM_NOTE_MAXOBJ		0x08	// glcmd object number >= num_subobjects
#define RM_NOTE_OBJ32		0x10	// glcmd object number >= 32 (hide test shifts by 32 or more)
#define RM_NOTE_DEFINDEX	0x20	// an sfx entry names a define outside 0..num_sfxdefines-1 (dropped)

// render vertex: unique (posevert, s, t) of the glcmds. Posing, lighting and reflection are per pose vertex.
typedef struct
{
	float			st[2];				// as in the file, unclamped (GL_REPEAT)
	unsigned int	posevert;			// index_xyz
	byte			shadow_z;			// posevert % 10, the MDX shadow z offset
	byte			pad;
} rm_vert_t;

// a run of consecutive strips/fans with the same object, as triangles in rmodel_t.indexes (file order kept)
typedef struct
{
	int		object;
	int		first_index, num_indexes;
	int		material;					// glTF replacements: 1 + index into rmodel_t.materials, 0 = none (always 0 for MD2 / MDX)
	int		palette;					// skeletal replacements: the joint palette (rm_skel_t.pal_*) the vertices of this mesh index; 0 otherwise
	int		mat;						// index into rmodel_t.mats (the resolved material properties, gl_rmprops.c); every mesh has one
} rm_mesh_t;

// ---- skeletal glTF replacements (gl_rmskel.c, gl_rmgltf.c) ----
#define RM_MAX_JOINTS		255			// a joint index is one byte per vertex influence
#define RM_MAX_PALETTES		256
#define RM_MAX_CLIPS		64
#define RM_MAX_INFLUENCE	4

// one animated channel of one joint in one clip: keyframe times (seconds) and values (T: 3, R: 4 quaternion xyzw, S: 3 floats per key;
// cubic spline: in-tangent, value, out-tangent per key)
typedef struct
{
	int		count;						// keys; 0 = the joint does not move in this clip (its rest value is used)
	int		interp;						// 0 linear, 1 step, 2 cubic spline
	float	*times, *vals;
} rm_track_t;

typedef struct
{
	char		name[32];
	float		duration;				// last key time of any channel
	rm_track_t	*tracks;				// [num_joints][3]: translation, rotation, scale
} rm_clip_t;

// frames [first, first + count) of the original play the clip from t0 to t1 (seconds), linearly
typedef struct
{
	int		first, count, clip;
	float	t0, t1;
} rm_range_t;

// one render (= pose) vertex of a skeletal replacement. Positions and normals are the bind pose in Quake axes, model space.
typedef struct
{
	float			pos[3], nrm[3];
	unsigned char	gj[RM_MAX_INFLUENCE];		// joint numbers of the skin
	unsigned char	lj[RM_MAX_INFLUENCE];		// the same as indexes into the vertex's palette (what the shader gets)
	unsigned char	w[RM_MAX_INFLUENCE];		// weights, 0..255, sum 255
	int				palette;
} rm_skinvert_t;

typedef struct rm_skel_s
{
	int				num_joints;
	int				*parent;				// [nj] nearest ancestor joint, -1: root
	int				*order;					// [nj] joint numbers, parents first
	float			*pre;					// [nj][16] fixed transform of the non-joint nodes between a joint and its parent joint (column-major)
	float			*rest;					// [nj][10] rest translation (3), rotation (4), scale (3)
	float			*k;						// [nj][16] inverse bind matrix times (Quake -> glTF axes): what the pose multiplies the bind vertex by
	int				num_clips;				rm_clip_t		*clips;
	int				num_ranges;				rm_range_t		*ranges;
	int				*frame_range;			// [num_frames] index into ranges, -1 = frame not covered (rest pose)
	float			*frame_t;				// [num_frames] clip time of the frame
	int				num_palettes;
	int				*pal_first, *pal_count;	// [num_palettes] into pal_joints
	unsigned char	*pal_joints;			// the skin joint numbers of every palette, one after the other
	int				max_palette;			// joints per palette the loader split for
	rm_skinvert_t	*verts;					// [num_poseverts]
} rm_skel_t;

// the palette size (joints per draw) the loader splits for and the shader is built with
int		RM_PaletteSize (void);
extern int	rm_palette_size_override;		// tests: forces the size (0 = the GPU's)
extern int	rm_palette_size_gpu;			// set by the GPU path from the uniform limit (0 = not set: 64)

// gl_rmskel.c: the pose of a game frame pair. out: num_joints * 12 floats, three rows of four per joint (row-major 3x4, Quake axes,
// ready to multiply a bind position (x, y, z, 1)). The pose is sampled at the continuous time between the clip times of oldframe and
// frame when they are neighbours of one range (time = frame time * (1 - backlerp) + old time * backlerp); otherwise (a jump, or a
// frame outside every range) the two poses are sampled and the matrices blended, which is the blend of the posed positions.
void	RM_SkelPose (const rm_skel_t *s, int frame, int oldframe, float backlerp, int same, float *out);
void	RM_SkelLocalClip (const rm_skel_t *s, int clip, float t, float *out);		// the local translation / rotation / scale of every joint (10 floats each)
void	RM_SkelConcat (const rm_skel_t *s, const float *local, float *out);		// local transforms -> joint matrices
void	RM_SkelPoseClip (const rm_skel_t *s, int clip, float t, float *out);		// clip -1: the rest pose
struct ranim_req_s;
// the pose of an animation request: every sample is a fractional position on the frame line, sampled at the continuous clip time
// and the samples blended by their weights (3x4 matrices, which is the blend of the posed positions)
void	RM_SkelPoseReq (const rm_skel_t *s, int nframes, const struct ranim_req_s *rq, float *out);
void	RM_Mat4Mul (const float *a, const float *b, float *out);	// column-major 4x4, out may alias an input
void	RM_SkelSkinVert (const rm_skinvert_t *v, const float *mats, float *pos, float *nrm);		// nrm may be NULL; unnormalised


// glTF material (gl_rmgltf.c): what the shader path uses of it. A material without an explicit metallic factor above zero (the
// unchanged mdx2gltf conversions write 0) adds nothing: the model looks exactly as the original's art.
typedef struct
{
	float			metallic, roughness;	// pbrMetallicRoughness factors
	float			base[4];				// baseColorFactor: multiplied into the material's own base colour image, not into an engine or PATH skin
	int				spec;					// metallic > 0: a specular term is added (gl_rmgpu.c)
	int				image_ofs, image_len;	// embedded baseColor image (PNG / JPEG) inside the .glb: byte offset and length, -1 / 0 when absent
	struct image_s	*image;					// registered by Mod_LoadAliasModel; used as the skin only when the original has none
	int				mr_ofs, mr_len;			// embedded metallicRoughness image (glTF: G = roughness, B = metallic), -1 / 0 when absent
	struct image_s	*mr_image;				// uploaded without light scaling (data, not colour); sampled per pixel by the specular term
	char			name[32];				// the material's name in the file ("" if none): `material NAME:` blocks of X.props address it
	int				alpha_mode;				// glTF alphaMode: 0 OPAQUE (also when absent), 1 MASK, 2 BLEND
	float			alpha_cutoff;			// glTF alphaCutoff (MASK)
	// glTF conformance: what the material asks for beyond the factors above
	int				double_sided;			// doubleSided: no back-face culling, back faces lit with the normal reversed
	int				uvset;					// the TEXCOORD_n set every texture of the material samples (0 or 1; one set per material)
	int				samp[5][4];				// per slot RM_TEX_*: sampler wrapS, wrapT, minFilter, magFilter (glTF enums, 0 = not given)
	float			xf[5][6];				// per slot: KHR_texture_transform as u' = x0 u + x1 v + x2, v' = x3 u + x4 v + x5 (identity without)
	int				has_xf;					// some slot has a transform that is not the identity
	float			emis[3];				// emissiveFactor * KHR_materials_emissive_strength (linear, may exceed 1); 0 0 0 = no emission
	int				emis_ofs, emis_len;		// embedded emissiveTexture (-1 / 0 when absent)
	struct image_s	*emis_image;			// uploaded with gamma only (emitted light, not a lit colour: no intensity)
	// an image that is not a byte range of the file (*_ofs -1): bytes in the arena (an external .bin, a data: URI), or a file beside the model
	const byte		*src_ptr[5];			// per slot RM_TEX_*, with the slot's *_len
	char			src_path[5][MAX_QPATH];	// per slot: a game path, read when the images are uploaded
	// normal maps and the metallic-roughness BRDF (shading = pbr)
	int				shading;				// extras.kingpin.shading: -1 not given, RMP_SHADING_RETAIL, RMP_SHADING_PBR
	int				nrm_ofs, nrm_len;		// normalTexture (-1 / 0 when absent)
	int				occ_ofs, occ_len;		// occlusionTexture (-1 / 0 when absent)
	int				has_nrm, has_occ;		// the material has a normalTexture / occlusionTexture
	float			nrm_scale;				// normalTexture.scale (1)
	float			occ_strength;			// occlusionTexture.strength (1)
	int				occ_same;				// the occlusion texture is the metallic-roughness texture (same image, sampler, set, transform): one unit
	int				emis_tex;				// the material has an emissiveTexture
	struct image_s	*pbr_base, *pbr_mr, *pbr_nrm, *pbr_occ, *pbr_emis;	// shading = pbr: the uploads of the pbr images (NULL: none)
} rm_material_t;

#define RM_TEX_BASE		0
#define RM_TEX_MR		1
#define RM_TEX_EMIS		2
#define RM_TEX_NORMAL	3
#define RM_TEX_OCCL		4
#define RM_TEX_SLOTS	5

enum { RMP_SHADING_RETAIL, RMP_SHADING_PBR };							// shading = retail | pbr

typedef struct
{
	float	scale[3], translate[3];		// Q8 decode: v*scale + translate
	float	mins[3], maxs[3];			// cull box: translate, translate + scale*255 (the expression the cull used)
	char	name[16];
} rm_frame_t;

typedef struct
{
	int				kind;				// 0 = vertex, 1 = triangle
	int				entry;				// the file's sfx entry number (glTF emitter nodes are named after it)
	int				src_vertex;			// the file's vertex (kind 0) or triangle (kind 1) number
	int				define;				// index into emitterdefs
	unsigned int	posevert[3];		// kind 0: [0]; kind 1: the three corners of the triangle
	unsigned		hidemask;			// MDX vertexinfo dword of the vertex (first corner for a triangle): hidden iff & invisible_objects
	byte			framemask[128];		// bit (0x80 >> (frame & 7)) of byte frame >> 3
	float			attach_dist;		// replacement (glTF) models: distance, frame 0, from the original attachment point to the chosen vertex (0 otherwise)
} rm_emitter_t;

// what the loader saw in the glcmd list (digest columns, diagnostics)
typedef struct
{
	int		groups, strips, fans;		// groups read (strips and fans, including those with fewer than 3 vertices)
	int		verts;						// vertices read
	int		maxobj;						// highest sub-object number, -1 if none
	int		oob_index;					// vertices with an index outside 0..num_xyz-1 (their groups are dropped)
	int		oob_s_lerped;				// vertices with an index outside 0..MAX_VERTS-1
	int		past_declared;				// the terminating 0 lies beyond num_glcmds (or none was found)
	int		past_image;					// a read left the image (zero-extended)
	int		runaway;					// a group or the list is absurdly long: stopped
	int		dropped_groups;				// groups dropped because a vertex index was out of range
	int		dropped_emitters;			// sfx entries dropped (bad define / vertex / triangle, or kind other than 0 and 1)
	int		notes;						// RM_NOTE_*
} rm_report_t;

// ---- the unified property model (gl_rmprops.c) ----
// Every model is resolved once at load into rm_props_t (per model) and rm_matprops_t (per material); the draw reads only these.
// Values come from, lowest first: 1 engine defaults (the literals of the 1999 code), 2 values derived from the legacy data (format,
// sub-objects, skin alpha, image type), 3 the glTF material, 4 a texture's .props (beside the image), 5 the model's X.props.
// With no .props file and no glTF the resolved values are exactly what the draw code used before the property model.

enum { RMP_LIGHT_TABLE, RMP_LIGHT_DIRECTIONAL, RMP_LIGHT_FLAT };			// lighting =
enum { RMP_DIR_LIGHTS, RMP_DIR_VERTEX3 };									// lighting directional = lights | vertex3 (U3: retail MD2)
enum { RMP_NORMALS_TABLE, RMP_NORMALS_FILE, RMP_NORMALS_SMOOTH };			// normals =
enum { RMP_SHADOW_NONE, RMP_SHADOW_MD2, RMP_SHADOW_MDX };					// shadow =
enum { RMP_SHELL_RETAIL, RMP_SHELL_OWN };									// shell normals = retail (U6) | own
enum { RMP_DLIGHT_ORIGIN, RMP_DLIGHT_VERTEX, RMP_DLIGHT_WORLD };			// dlight response =
enum { RMP_SKIN_ENGINE, RMP_SKIN_EMBEDDED, RMP_SKIN_PATH };				// skin =
enum { RMP_ALPHA_AUTO, RMP_ALPHA_OPAQUE, RMP_ALPHA_MASK, RMP_ALPHA_BLEND };	// alpha =
#define RMP_MASK_CUTOFF	0.5f												// alpha = mask: the cutoff when the line gives none
enum { RMP_REFL_AUTO, RMP_REFL_NONE, RMP_REFL_MAP };						// reflection =
enum { RMP_ENV_NONE, RMP_ENV_ENGINE, RMP_ENV_PATH };						// env =
enum { RMP_MR_NONE, RMP_MR_EMBEDDED, RMP_MR_PATH };							// mr texture =
enum { RMP_TEXSCALE_AUTO, RMP_TEXSCALE_INTENSITY, RMP_TEXSCALE_GAMMA, RMP_TEXSCALE_RAW };	// texture scale =

// rm_props_t.differs / rm_matprops_t.differs: which resolved values are not the engine default (the draw keeps the literal code
// for every value that is the default, so an unmodified model runs exactly the old arithmetic and the old shader variants)
#define RMP_D_RGB			0x0001
#define RMP_D_AMBIENT		0x0002
#define RMP_D_MINLIGHT		0x0004
#define RMP_D_POINTSCALE	0x0008
#define RMP_D_LIGHTS		0x0010
#define RMP_D_SHELLOFS		0x0020
#define RMP_D_REFLLOS		0x0040
#define RMP_D_FULLBRIGHT	0x0080
#define RMP_D_DIM			0x0100
#define RMP_D_GLOW			0x0200
#define RMP_D_DLIGHT		0x0400
#define RMP_D_LIGHTING		0x0800		// lighting is directional / flat, or a .props wrote it (even table): the entity's flag is ignored

#define RMP_MD_ENVGAIN		0x0001
#define RMP_MD_ENVSTR		0x0002
#define RMP_MD_SPECFLOOR	0x0004
#define RMP_MD_REFLSTR		0x0008
#define RMP_MD_ALPHA		0x0010
#define RMP_MD_REFL			0x0020
#define RMP_MD_SKIN			0x0040

#define RMP_MAX_PATH	64
#define RMP_MAX_SKINVARS	8		// skin N = PATH lines per material (N < MAX_MD2SKINS)

typedef struct
{
	int		lighting;				// RMP_LIGHT_*; table not written: the entity's RF2_DIR_LIGHTS still selects directional lighting (as 1999)
	int		lighting_set;			// a .props wrote `lighting = ...`: then it holds whatever the entity asks (table means table)
	int		directional;			// RMP_DIR_*: how directional lighting is evaluated
	float	rgb[3];					// lighting rgb (0..255 in the file, 0..1 here): scales the final light
	float	ambient;				// lighting ambient: directional ambient (0.05)
	float	minlight;				// lighting min: floor with RF_MINLIGHT (0.1)
	float	point_scale;			// lighting point scale: R_LightPoint scale under directional lighting (0.4)
	int		lights, static_lights;	// lighting lights: at most 12 lights, the 3 strongest static ones first
	float	fullbright, dim;		// lighting fullbright (1.0) / lighting dim (0.8): the RF_FULLBRIGHT / RF_DIMLIGHT levels
	float	glow[3];				// glow = amplitude, speed, floor (0.02, 7, 0.2): the RF_GLOW pulse
	int		dlight;					// RMP_DLIGHT_*: dlight response
	float	dlight_scale;			// origin linear N: (intensity - distance) / N (256)
	int		normals;				// RMP_NORMALS_*
	int		shadow;					// RMP_SHADOW_*
	int		shell_normals;			// RMP_SHELL_*
	float	shell_offset;			// shell offset: units along the normal (4)
	float	refl_los;				// reflection los: nearer than this the reflection uses a per-vertex line of sight (196)
	int		skin_scale;				// derived: how the model's own skins are uploaded (RMP_TEXSCALE_GAMMA: MDX, it_sprite; INTENSITY: MD2, it_skin)
	int		spec_any;				// summary: some material has specular = 1
	int		pbr_any;				// summary: some material has shading = pbr
	int		pbr_off;				// r_pbr 0 or no capability: the pbr materials were made retail (as the file without the key)
	int		dir_set;				// a .props wrote `lighting directional = vertex3` (under pbr, vertex3 is an error and the MD2 default becomes lights)
	int		differs;				// RMP_D_*
	int		from;					// layers that set something: 1 << layer (2 derived, 3 glTF, 4 texture .props, 5 model .props)
} rm_props_t;

typedef struct
{
	int				num;
	char			path[RMP_MAX_PATH];
	struct image_s	*image;
} rm_skinvar_t;

typedef struct
{
	char			name[32];			// glTF material name, or the sub-object number ("0", "1", ...) of an original
	int				number;				// material N: the glTF material index / the sub-object number; -1: meshes with no glTF material
	int				skin;				// RMP_SKIN_*
	char			skin_path[RMP_MAX_PATH];
	struct image_s	*image;				// embedded / PATH skin, NULL for engine
	int				num_skinvars;		rm_skinvar_t	skinvars[RMP_MAX_SKINVARS];		// skin N = PATH (per skinnum)
	int				alpha;				// RMP_ALPHA_*
	float			alpha_value;		// mask: the cutoff; blend: a factor on the alpha (1)
	int				reflection;			// RMP_REFL_*
	char			refl_path[RMP_MAX_PATH];
	struct image_s	*refl_image;
	float			refl_strength;		// reflection strength (1)
	int				spec;				// specular = 0 | 1
	float			metallic, roughness;
	float			spec_floor;			// specular floor: the highlight colour's strongest component at least this (0.35)
	int				env;				// RMP_ENV_*
	char			env_path[RMP_MAX_PATH];
	struct image_s	*env_image;
	float			env_strength;		// env strength: how much of the environment replaces the lit skin, times metallic (0.4)
	float			env_gain;			// env gain (1.4)
	int				mr;					// RMP_MR_*
	char			mr_path[RMP_MAX_PATH];
	struct image_s	*mr_image;
	int				texscale;			// RMP_TEXSCALE_* (texture .props: how the image's texels are scaled at upload)
	int				texmax;				// texture max size (0 = the default of the image type)
	int				differs;			// RMP_MD_*
	int				from;				// layers that set something (1 << layer)
	unsigned		set5[2];			// the keys the model's X.props set (bit per key): a texture's .props applied later leaves them alone
	unsigned		setany[2];			// the keys any .props wrote (layers 4 and 5): what "written explicitly" means for the pbr rules
	int				shading;			// RMP_SHADING_*
	int				pbr_off;			// shading = pbr turned to retail by r_pbr 0 / the capability check
	struct image_s	*pbr_env;			// shading = pbr, env = engine / PATH: the environment image as a pbr upload (linear mips, its mean linear luminance)
	struct image_s	*pbr_base, *pbr_mr;	// shading = pbr: the base colour (embedded or skin = PATH) and metallic-roughness uploads (skin N = PATH: skinvars[].image)
	int				pbr_done;			// the pbr uploads were made (gl_model.c, Mod_PbrImages)
} rm_matprops_t;

typedef struct rmodel_s
{
	rm_source_t		source;				// MD2 or MDX: a data fact (Q8 decode, file layout); the draw reads the properties below, not this
	int				has_objects;		// the triangles carry sub-object numbers (MDX): entity hide masks and part skins apply; emitters may exist

	// header values as the file declares them (digest, counters)
	int		hdr_ofs_end, hdr_num_skins, hdr_num_glcmds, hdr_num_st, hdr_num_tris, hdr_num_sfxdefines, hdr_num_sfxentries;

	int		num_skinnames;				// skin paths of the file, as the loaders registered them (0 for the MDX parts retail does not register)
	char	(*skinnames)[MAX_SKINNAME];

	int		num_frames;
	int		num_poseverts;				// num_xyz, <= MAX_VERTS
	int		num_tris;					// the header's triangle count (c_alias_polys)

	int					num_verts;		rm_vert_t		*verts;
	int					num_indexes;	unsigned int	*indexes;	// GL_TRIANGLES, in the order GL itself decomposes the file's strips and fans
	int					num_meshes;		rm_mesh_t		*meshes;

	rm_frame_t		*frames;			// [num_frames]
	dtrivertx_t		*vframes;			// [num_frames][num_poseverts]: byte xyz and normal index, as the file. A replacement model
										// (gltf) keeps only the normal index (nearest of the 162 anorms) here; v[] is zero
	float			*fpos;				// [num_frames][num_poseverts][3] float positions in frame units (model = fpos * scale + translate),
										// used instead of vframes[].v when set. Replacement (glTF / MD3) models: Quake axes, model space,
										// with the frame's scale 1 and translate 0. MD2 / MDX: the sub-unit positions of gl_rmhd.c (an HD
										// file's fractions or r_dewobble); NULL when the bytes are all there is.
	int				dewobbled;			// 1: fpos is r_dewobble's smoothing of the bytes, not data of the file. What a replacement is
										// matched and compared against is the file's data (bytes, an HD file's fractions): RM_FileVert
	byte			*file_normals;		// r_dewobble: [num_frames][num_poseverts] the file's normal indices (the seam pass changes those
										// in vframes); NULL otherwise. RM_FileNormal
	int				gltf;				// 1: geometry and frames come from a .glb (source is still the original's format, which decides
										// the draw rules: sub-object hiding, part skins, emitters, shadow z); 0: the original art
	int				md3;				// 1: the replacement is an X.md3 (gl_rmmd3.c); gltf is 1 as well (the same consumers); also 1 on RM_Md3Origin's synthetic original
	int				synth_origin;		// 1: a glTF-only or MD3-only model (its original is RM_GltfOrigin's / RM_Md3Origin's, with no skin): skin = embedded by default
	int				num_gltf_frames;	// frames the .glb carries (== num_frames; kept for the digest line)

	unsigned		*vertinfo;			// [num_poseverts], MDX ofs_vertexinfo verbatim (NULL for MD2)
	int				num_objects;		// as declared by the file (MDX num_subobjects), 0 for MD2
	dmdxbbox_t		*object_bounds;		// [num_objects][num_frames], r_showbbox only
	int				maxobj;				// highest sub-object number used by the cmds (-1 if none)
	byte			dismember_block_mask;	// sub-object bits refused for invisible_objects (protects player torsos / non-standard custom models)

	int				num_emitterdefs;	sfxdef_t		*emitterdefs;
	int				num_emitters;		rm_emitter_t	*emitters;

	rm_report_t		report;

	int				num_materials;	rm_material_t	*materials;		// glTF replacements: the materials the primitives use (rm_mesh_t.material - 1)
	float			*fnorm;			// glTF replacements: [num_frames][num_poseverts][3] the real normals, Quake axes, unit length
	int				smooth;			// glTF replacements: 1 when some normal is not a table normal: BASE lighting uses fnorm instead of the 162-entry table
	int				has_spec;		// a material with a specular term exists
	rm_skel_t		*skel;			// skeletal replacement (gl_rmskel.c): joints, clips, frame mapping, palettes; fpos / fnorm are NULL then and
									// vframes holds the table normal index of the few vertices the CPU reads (emitters, vertices 0 and 3)


	const ranim_def_t	*anim;			// the sidecar's animation declaration (gl_rmanim.c); NULL = none. malloc'd, RM_AnimFree releases it

	rm_props_t		props;			// the resolved model properties (gl_rmprops.c)
	float			*file_fnorm;	// normals = smooth: the loader's fnorm (NULL for MD2 / MDX), put back by RM_PropsFree
	float			*own_fnorm;		// normals = smooth: the normals computed at load from the triangles (malloc'd; fnorm points here)
	int				num_mats;		rm_matprops_t	*mats;		// the resolved materials (malloc'd; RM_PropsFree releases them); rm_mesh_t.mat indexes them

	struct rm_gpu_s	*gpu;				// gl_rmgpu.c: the GPU path's vertex buffers (malloc'd; Mod_Free releases them); NULL for models that were only parsed

	// what the glTF loader saw that the pbr rules need after the properties are resolved
	int				bad_normals;		// NORMAL values that are zero, not finite or not of unit length (1 +- 0.01): normalised silently for retail shading
	char			bad_normal_msg[96];	// the first of them
	int				zero_uv_tris;		// triangles with zero texture coordinate area under a normal map
	// tangents (glTF replacements whose materials have a normalTexture; NULL otherwise)
	float			*ftan;				// [tan_frames][num_poseverts][4]: unit tangent (Quake axes, model space; skeletal: bind pose) and w, the handedness
	int				tan_frames;			// 1: one static set (no morph target has TANGENT deltas); num_frames: per frame
	int				tan_generated;		// some tangent was generated with MikkTSpace (the file had no TANGENT for it)
	int				tan_split;			// render vertices added where the generated tangents of one vertex differ
	int				tan_nodelta;		// morph: some target moves the normals (NORMAL deltas) and no target has TANGENT deltas
#ifdef KP_OPTIONAL_RAGDOLL
	const byte		*raw_mdx;			// borrowed from the model's hunk for ragdoll capture / simulation
	unsigned int	raw_mdx_bytes;
#endif
	// kept last: with this field after 'md3' every r_modeltest record that followed an r_modeldigest in the same session changed
	// (not without the digest first), a pre-existing dependence on heap contents not found yet (estimated: an uninitialised read)
	int				num_markers;		// MD3 replacement: tag marker vertices, the last num_markers pose / render vertices; never indexed
} rmodel_t;

// allocation of everything one rmodel_t owns: the model's hunk (Mod_ForName) or malloc'd blocks (r_modeldigest)
typedef struct
{
	int		hunk;
	void	**blocks;
	int		nblocks, cap;
	size_t	total;						// bytes allocated (hunk sizing: load once into a malloc'd arena, then into the hunk)
	int		sizing;						// set for that first load: the glTF loader skips the expensive fills (normal indices, bounds)
	int		file_only;					// RM_Load: the file's data only, no r_dewobble (the original Mod_ForName loads to size the hunk
										// and to stand behind a replacement); what the smoothing would allocate is still counted in total
} rm_arena_t;

void	RM_ArenaInit (rm_arena_t *a, int hunk);
void	*RM_Alloc (rm_arena_t *a, size_t size);		// from the arena (hunk or malloc'd), zeroed; counts a->total; NULL for size 0
void	*RM_AllocArray (rm_arena_t *a, size_t count, size_t size);	// RM_Alloc (count * size), refused if the product wraps
void	RM_ArenaFree (rm_arena_t *a);		// malloc'd arenas only; the hunk is freed by Mod_Free

typedef struct
{
	char	digest_msg[260];			// text after "name | " in the digest when the file is rejected
	char	drop_msg[260];				// ri.Sys_Error (ERR_DROP) text, with the model name prepended by the caller
} rm_error_t;

// Parses an MD2 / MDX file. name: the path as the engine knows it (the MDX skin rule looks at it). On success returns the
// model (allocated from the arena); on failure NULL and err filled. verbose: developer-mode lines for dropped groups and entries.
rmodel_t	*RM_Load (rm_arena_t *arena, const char *name, const byte *file, int len, int verbose, rm_error_t *err);
// gl_rmhd.c: sub-unit MD2 / MDX positions into fpos (frame units). RM_HdFrames: an HD file's frames (40 + 7 * num_xyz bytes:
// the usual vertices, then a signed fraction / 256 per axis). RM_Dewobble: a standard file's positions smoothed in time inside
// each sequence (when RM_DewobbleWanted: r_dewobble and more than 20 frames). RM_SeamNormals: the normals of seam vertices of a
// player-sized model averaged (the caller checks r_dewobble; changes vframes[].lightnormalindex).
void		RM_HdFrames (const byte *file, int len, int ofs_frames, int framesize, int num_frames, int num_xyz, const dtrivertx_t *vframes, float *fpos);
int			RM_DewobbleWanted (int num_frames);
void		RM_Dewobble (const rm_frame_t *frames, const dtrivertx_t *vframes, float *fpos, int num_frames, int np);
void		RM_SeamNormals (const char *name, dtrivertx_t *vframes, int num_frames, int np);
// pose vertex pv of frame f of an MD2 / MDX model as its file has it (an HD file's fractions included, r_dewobble's smoothing
// not), in frame units: model space is this * scale + translate
float		RM_FileVert (const rmodel_t *rm, int f, int pv, int axis);
// the normal index of pose vertex pv of frame f as the file has it (r_dewobble's seam pass not applied)
int			RM_FileNormal (const rmodel_t *rm, int f, int pv);

// gl_rmgltf.c: replacement models. The original art (orig, loaded by RM_Load from the same name) supplies the
// frame count and numbering, the emitter definitions and entries, the sub-object structure, the skin names and the sub-object bounds;
// the .glb supplies the geometry, texcoords and per-frame positions. Returns NULL (err filled, a one-line reason in err->drop_msg) when
// the file is damaged, unsupported or does not fit the original (frame count); the caller then uses the original.
rmodel_t	*RM_LoadGltf (rm_arena_t *arena, const char *name, const rmodel_t *orig, const byte *glb, int len, int verbose, rm_error_t *err);
// after RM_PropsResolve, says how the replacement's glTF colours are drawn: a base colour factor the resolved skin does not show (warning),
// and the colour path of what is shown (note)
void		RM_GltfColourCheck (const rmodel_t *rm, const char *name);

// what RM_GltfCompare finds when a replacement is compared with its original (the identity proof for an unchanged conversion)
typedef struct
{
	uint64_t	layout_o, layout_g;		// FNV-1a 64 of the draw-order triangles: object, s and t bits (no vertex numbers)
	int					same_counts, same_layout, same_indexes;
	int					skeletal;				// the replacement is skeletal: only frames and emitters are compared
	long				norm_n, norm_same;		// normal index per vertex per frame
	long				shadowz_n, shadowz_same;
	double				max_pos;				// largest position difference (units, any vertex, any frame) against the original's Q8 decode
	int					emitters_o, emitters_g;
	double				max_emit;				// largest difference of an emitter's attachment position over all frames
	float				max_attach;				// largest frame-0 distance from the original attachment point to the chosen vertex
} rm_gltfcmp_t;

// returns the number of failed checks (0: the replacement carries the original's art within 1e-4 units)
int			RM_GltfCompare (const rmodel_t *o, const rmodel_t *g, rm_gltfcmp_t *c);

// the name of the replacement file for a model name ("models/x/y.mdx" -> "models/x/y.glb"); returns 0 for other names
int			RM_GltfName (const char *name, char *out, int outsize);

// finds, loads and checks the replacement for the model `name` (honours r_gltf and the game-directory rule); returns the glb buffer
// (ri.FS_FreeFile it) or NULL. Used by Mod_LoadAliasModel.
byte		*RM_FindGltf (const char *name, int *len);
// glTF-only models. RM_FindGltfOnly: X.glb / X.gltf for a missing X.mdx / X.md2 (r_gltf 1), or NULL. RM_GltfOrigin: the synthetic
// original of a glTF-only model (MDX rules, the frame count and sub-object count of the file, no skins, no emitters), or NULL with err
byte		*RM_FindGltfOnly (const char *name, int *len);
rmodel_t	*RM_GltfOrigin (rm_arena_t *arena, const char *name, const byte *glb, int len, rm_error_t *err);

// MD3 replacements (gl_rmmd3.c). RM_FindReplacement: the replacement of the model `name` among X.glb, X.gltf, X.md3 (r_gltf,
// r_md3, the game-directory rule; two in one directory: none), *kind RM_REP_*; RM_FindGltf is the same restricted to glTF.
// RM_LoadMd3: the contract of RM_LoadGltf. RM_Md3Name: "models/x/y.mdx" -> "models/x/y.md3" (0 for other names).
enum { RM_REP_GLB = 1, RM_REP_GLTF, RM_REP_MD3 };
#define IDMD3HEADER		(('3'<<24)+('P'<<16)+('D'<<8)+'I')		// "IDP3": a Quake III MD3 file
byte		*RM_FindReplacement (const char *name, int *len, int *kind);
rmodel_t	*RM_LoadMd3 (rm_arena_t *arena, const char *name, const rmodel_t *orig, const byte *buf, int len, int verbose, rm_error_t *err);
int			RM_Md3Name (const char *name, char *out, int outsize);
// RM_FindReplacementOnly: the model file for a missing X.mdx / X.md2 among X.glb, X.gltf, X.md3 (the rules of
// RM_FindReplacement without an original to rank against), *kind RM_REP_*. RM_Md3Origin: the synthetic original of an
// MD3-only model (as RM_GltfOrigin).
byte		*RM_FindReplacementOnly (const char *name, int *len, int *kind);
rmodel_t	*RM_Md3Origin (rm_arena_t *arena, const char *name, const byte *buf, int len, rm_error_t *err);
const char	*RM_RepFormat (int kind);
// an MD3 replacement against its original, per triangle corner in draw order (the round trip of a converted model).
// is_near = 1 when the layout (draw-order triangles: object, s, t) is the original's, every corner position of every frame is within
// MD3_NEAR_POS of the original's decode (one MD3 rounding, 1/128 unit per axis, plus float rounding), every corner's normal index is the
// original's, no normal is smooth, the emitters carry the original's entries, defines, kinds, hidemasks and frame masks, and every emitter
// point is within MD3_NEAR_POS (distance) of the original's in every frame
#define MD3_NEAR_POS	(1.0 / 128.0 + 1e-4)
typedef struct
{
	uint64_t	layout_o, layout_g;
	int					corners_o, corners_g;		// triangle corners drawn
	int					objects_same;				// 1: every triangle has the original's sub-object
	double				max_pos;					// largest per-axis position difference, all corners, all frames
	long				pos_over;					// corner-frames over MD3_NEAR_POS
	long				norm_same, norm_n;			// corner-frames with the original's normal index / all
	double				max_marker;					// largest emitter point distance, all frames
	int					emit_same;					// 1: the emitter fields agree
	int					is_near;
} rm_md3cmp_t;
int			RM_Md3Compare (const rmodel_t *o, const rmodel_t *g, rm_md3cmp_t *c);
extern cvar_t	*r_md3;
extern cvar_t	*r_gltf;			// gl_rmgltf.c
extern cvar_t	*r_dewobble;		// gl_rmhd.c
extern cvar_t	*r_pbr;				// gl_model.c

// the hide test of the MDX draw: object numbers 0..7 are maskable, 8..31 never hidden, 32 and up alias modulo 32 as the
// x86 shift does
#define RM_ObjectHidden(object, mask)	((((unsigned)1 << ((object) & 31)) & (unsigned)(mask)) != 0)

// gl_rmanim.c: the animation layer
// Parses the model's X.frames sidecar (state / blend / layer / blendmode / use lines; the skeletal loader reads the range lines) into rm->anim.
// Returns 1 when the model declares something, 0 when it declares nothing, -1 when the declaration is rejected (msg: one line; the model then loads as if the lines were absent).
int		RM_AnimAttach (rmodel_t *rm, const char *name, char *msg, int msgsize);
void	RM_AnimFree (rmodel_t *rm);
int		RM_AnimMaxSamples (const rmodel_t *rm);								// 3 for vertex models (three frame streams), 4 for skeletal ones
const ranim_def_t	*R_ModelAnimDef (struct model_s *model);				// refexport_t.ModelAnimDef
void	R_SetEntityAnims (const ranim_req_t *reqs, int count);			// refexport_t.SetEntityAnims
int		RM_AnimFrames (const rmodel_t *rm, const ranim_req_t *rq, int maxf, int *frames, float *weights);	// a request as 1..3 frame streams and their weights (vertex models)
int		RM_AnimTouched (const rmodel_t *rm, const ranim_req_t *rq, int *frames, int max);		// every distinct frame a request touches (the cull box)
int		RM_AnimFrameDrops (void);										// frames dropped for lack of streams (counter)
int		RM_AnimDebug (void);											// r_animdebug
const ranim_req_t	*RM_AnimRequest (const entity_t *e);				// the request of this frame an entity refers to (entity_t.anim), or NULL
// the parser behind it, without any file system: text -> a malloc'd definition (free () it). use: loads the text of a sidecar named by a use line (NULL: use lines are an error).
typedef int	(*rm_anim_use_t) (void *ctx, const char *path, char *buf, int bufsize);	// returns the length, or -1
ranim_def_t	*RM_AnimParse (const char *text, int num_frames, const char *frame_names, rm_anim_use_t use, void *ctx, char *msg, int msgsize);	// NULL + msg[0] = declares nothing; NULL + msg = error
int		RM_AnimResolveEvents (ranim_def_t *def, const rm_skel_t *s, char *msg, int msgsize);	// `event clip` -> frame-line positions
int		RM_AnimResolveEject (ranim_def_t *def, const char *frames_path, char *msg, int msgsize);	// def->eject = the X.eject beside the X.frames the eject events are written in; 0 + msg when it does not exist
// the fade a transition from state `from` to state `to` uses (the most specific blend line, default 0.1 s linear)
void	RM_AnimBlend (const ranim_def_t *def, int from, int to, float *seconds, int *curve);


// gl_rmprops.c: the property model
#define RMP_RESOLVE_IMAGES	1		// register the images the properties name (Mod_LoadAliasModel); r_modeldigest and the offline tests leave it out
#define RMP_RESOLVE_NOFILES	2		// no .props files (the offline tests feed the text themselves)

// one parsed `key = value` line of a .props file
#define RMP_MAX_LINES	256
#define RMP_MAX_ERRS	32
typedef struct
{
	int		key;					// RMK_* (gl_rmprops.c)
	int		block;					// 0: outside a material block (model keys; material keys then apply to every material); 1: inside one
	int		mat_num;				// the block's `material N:` (-1: by name)
	char	mat_name[32];			// the block's `material NAME:` ("*": every material)
	int		ival;					// enum value / integer (skin N: N)
	int		n;						// numbers given
	float	f[10];					// 10: the effect key `ramp`
	char	path[RMP_MAX_PATH];
	int		line;
} rm_propline_t;

typedef struct
{
	int				num;
	rm_propline_t	lines[RMP_MAX_LINES];
	int				errors;
	int				texture;		// RMP_FILE_*: how the file was parsed
	int				nerr;			// the first RMP_MAX_ERRS errors, for the validator (errors counts them all)
	struct { int line; char msg[120]; } err[RMP_MAX_ERRS];
} rm_propset_t;

// what kind of file a .props is (RM_PropsParse's texture argument)
#define RMP_FILE_MODEL		0		// X.props beside a model: model keys, material keys, material blocks
#define RMP_FILE_TEXTURE	1		// beside an image: material keys, the upload keys, world keys and the effect keys
#define RMP_FILE_EFFECTS	2		// sprites/effects.props: effect keys and `effect N:` blocks
#define RMP_FILE_SPRITE		3		// beside a sprite model (.sp2): effect keys, no blocks

typedef void	(*rmp_report_t) (const char *msg);
// text -> set. label: the file name for messages. texture: a texture-level file (beside an image): material keys only, no blocks.
// Returns the number of rejected lines (each reported once through report, which may be NULL); the good lines are kept.
int		RM_PropsParse (const char *text, const char *label, int texture, rm_propset_t *set, rmp_report_t report);
// applies a parsed set to a resolved model (layer `layer`: 4 texture, 5 model). Returns the number of lines that address nothing in this model.
int		RM_PropsCheckBlocks (const rmodel_t *rm, const rm_propset_t *set, rmp_report_t report, const char *label);	// blocks that select no material of this model: returns how many
int		RM_PropsApply (rmodel_t *rm, const rm_propset_t *set, int layer, int only_mat, rmp_report_t report, const char *label);
int		RM_PropsCheckPath (const char *s);			// 1: a game-relative file name (no "..", no drive, no leading slash, < 64 characters, printable)
// layer 4: an image's own X.props beside it (gl_image.c loads it with the image; image_t.props keeps it)
rm_propset_t	*RM_ImagePropsLoad (const char *imagename);			// malloc'd, NULL when there is none (or it holds nothing)
int		RM_ImagePropsClarity (const rm_propset_t *set, float *clarity, float *radius, float *sharpen);	// mask 1 clarity, 2 radius, 4 sharpen
void	RM_ImagePropsUpload (const rm_propset_t *set, int *scale, int *maxsize);	// texture scale (0 auto, 1 intensity, 2 gamma, 3 raw), texture max size
int		RM_PropsApplyTexture (rmodel_t *rm, int mat, const rm_propset_t *set);	// the image's material keys onto material mat, under what X.props set
// world surfaces: the material of a texinfo from its surface flags (layer 2) and its texture's .props (layer 4, set may be NULL); returns the lines that apply
void	RM_WorldMatDerive (rm_wmat_t *w, int flags);
int		RM_WorldMat (rm_wmat_t *w, int flags, const rm_propset_t *set);
// diagnostics of the file parsers (props, frames, glTF): the engine prints them on the console; kpvalidate installs rm_diag to collect them
#define RMD_ERROR		0
#define RMD_WARN		1
#define RMD_DEPRECATED	2		// a spelling that is read for one more release
#define RMD_IGNORED		3		// a glTF feature the loader ignores (a warning; an error under kpvalidate --strict)
#define RMD_NOTE		4		// information for the author (how a value is drawn): the engine prints it in developer mode, kpvalidate as a note (no exit code)
typedef void	(*rm_diag_t) (int severity, const char *file, int line, const char *msg);
extern rm_diag_t	rm_diag;
void	RM_Diag (int severity, const char *file, int line, const char *fmt, ...) KP_PRINTF (4, 5);	// file may be "" ; line 0: not a line of a text file

extern rmp_report_t	rmp_report;						// where RM_PropsResolve reports (the console in the game)
void	RM_PropsDefaults (rm_props_t *p);			// layer 1: the engine defaults
void	RM_MatPropsDefaults (rm_matprops_t *m);
// resolves rm->props and rm->mats from the layers (returns the number of rejected .props lines; messages go to the console). name: the model's path.
int		RM_PropsResolve (rmodel_t *rm, const char *name, int flags);
void	RM_PropsFree (rmodel_t *rm);
void	RM_PropsUpdate (rmodel_t *rm);		// the summaries (differs, spec_any) again after the loader changed a resolved value
void	RM_PropsFinish (rmodel_t *rm);		// after the layers: smooth normals, checks, summaries (RM_PropsResolve calls it; the offline tests too)
int		RM_PropsFormat (const rmodel_t *rm, char *out, int size);		// one line: every resolved value (r_modeldigest)

//=============================================================================
// effects on the property model: one resolved record per effect

// effect ids: 0..255 the SFX sprite types (also the textured particle types 1..49 and the muzzle flash types 99..109, which index the
// same images), then the particles, the weather triangles and the beams
enum { FXE_PARTICLE = 256, FXE_PARTICLE50, FXE_PARTICLE51, FXE_PARTICLE52, FXE_WEATHER, FXE_BEAM, FXE_COUNT };
enum { FXB_AUTO, FXB_ALPHA, FXB_ADD, FXB_MODULATE };		// blend
enum { FXA_AUTO, FXA_BLEND, FXA_MASK };						// alpha
enum { FXN_AUTO, FXN_OFF, FXN_RANGE };						// fade near / fade far (far: auto = off)
enum { FXG_AUTO, FXG_OFF, FXG_FADE };						// fog
enum { FXW_REPEAT, FXW_CLAMP };								// texture wrap (texture level)

// fx_props_t.differs: the value is not the derived default (the draw takes the property instead of the 1999 code)
#define FXD_BLEND		0x0001
#define FXD_COLOR		0x0002
#define FXD_INTENSITY	0x0004
#define FXD_ALPHA		0x0008
#define FXD_SIZE		0x0010
#define FXD_LIFETIME	0x0020
#define FXD_FADENEAR	0x0040
#define FXD_FADEFAR		0x0080
#define FXD_FOG			0x0100
#define FXD_SOFT		0x0200
		// 0x0400 was `trim` (removed in format version 1; the bit stays unused so the digests keep their numbers)
#define FXD_TEXTURE		0x0800
#define FXD_FRAMES		0x1000
#define FXD_FLIP		0x2000
#define FXD_RAMP		0x4000
#define FXD_WIDTH		0x8000
		// 0x10000 was `trim vertices` (removed)
#define FXD_COLOR_HI	0x20000		// a colour channel above 255 (needs the PROPS program)

typedef struct
{
	int		differs;				// FXD_*
	int		blend;					// FXB_*
	int		blend_auto;				// derived: what auto gives for a sprite without flags (FXB_ALPHA / FXB_ADD; information)
	float	color[3];				// 0..1024, 255 = unchanged
	float	intensity;				// 0..8
	int		alpha;					// FXA_*
	float	alpha_value;			// blend: factor 0..1; mask: cutoff 0..1
	float	size[2];				// 0..8
	float	lifetime;				// 0..4 (SFX types only)
	int		fade_near;				// FXN_*: auto = the close-cull flag's hard cut
	float	near_d[2];
	int		fade_far;				// FXN_AUTO (= off) / FXN_RANGE
	float	far_d[2];
	int		fog;					// FXG_*
	float	soft;					// 0 = off, else the fade distance in units
	char	texture[RMP_MAX_PATH];	// derived: the type's image ("" = none of its own)
	int		frames[2];				// columns, rows
	int		flip;					// 0 auto (the random S flip), 1 off
	float	ramp[10];				// particle types 50 / 51 / 52: the colour ramp (derived: part_fire_ramps)
	float	width;					// beams: 0..8
	int		lines;					// .props lines that applied (layers 4 and 5)
} fx_props_t;

void	FX_PropsDefaults (fx_props_t *p);								// layer 1
void	FX_PropsDerive (fx_props_t *p, int id, const char *image, const float *ramp);	// layer 2 (image: the type's image path or NULL)
int		FX_PropsApply (fx_props_t *p, int id, const rm_propset_t *set, int layer, rmp_report_t report, const char *label);	// layers 4 / 5; lines that applied
void	FX_PropsDiffers (fx_props_t *p, const fx_props_t *derived);		// the differs bits against the derived record
int		FX_PropsFormat (const fx_props_t *p, int id, char *out, int size);	// one line (r_fxdigest)
rm_propset_t	*FX_PropsLoad (const char *name, int kind);			// a .props text by name (RMP_FILE_EFFECTS / RMP_FILE_SPRITE), parsed; NULL when absent or empty
int		RM_ImagePropsWrap (const rm_propset_t *set);				// texture wrap: 1 = clamp
qboolean	RM_ImagePropsAlpha (const rm_propset_t *set);				// whether it sets the alpha (world textures)
int		RM_ImagePropsNormal (const rm_propset_t *set, char *path, int pathsize, int *out_line, int *out_has_ripple);	// world normal texture info
const char *FX_EffectName (int id, char *buf, int size);				// "9", "particle 50", "weather", "beam"

// gl_rmdraw.c
void	RM_EnsurePoseScratch (int num_poseverts);
void	RM_FreePoseScratch (void);
void	R_DrawMeshModel (entity_t *e, int pass);
void	RM_DrawShutdown (void);						// R_Shutdown: frees the scratch memory of the draws
int		RM_ModelReflects (const struct model_s *mod);	// the two-pass reflection of an entity's model (RF_REFL_MAP, set by R_DrawEntitiesOnList)
int		RM_ModelBlends (const struct model_s *mod);		// alpha = blend: drawn in the translucent pass
const rm_matprops_t	*RM_FirstMat (const rmodel_t *rm);	// the material of the model's first triangles (decides reflection and alpha mode per model)

// normal maps and the metallic-roughness BRDF (gl_rmprops.c)
// the pbr rules of a resolved glTF model (key conflicts, maps without the key, NORMAL values): one RMD_ERROR per problem through RM_Diag; returns the count
int		RM_PbrCheck (const rmodel_t *rm, const char *name);
// a normal map's texels (RGBA): 0 ok, else 1 and msg (every texel grey, blue below one half, vectors far from unit length)
int		RM_NormalMapCheck (const byte *rgba, int w, int h, char *msg, int size);
int		RM_NormalMapGreen (const byte *rgba, int w, int h, char *msg, int size);	// DirectX green (relief maps only)
// a metallic-roughness image whose G and B are equal in every texel (a single-channel map?)
int		RM_MrSingleChannel (const byte *rgba, int w, int h);
// the mean linear luminance of an sRGB image (environment maps)
float	RM_MeanLinearLuminance (const byte *rgba, int w, int h);
// the content checks of a decoded image of a pbr material (normalTexture: errors; metallicRoughnessTexture: the single-channel warning); returns the errors
int		RM_PbrImageCheck (const char *label, const char *matname, int slot, const byte *rgba, int w, int h);
// a used material of the model is pbr and has a normalTexture (the model gets a tangent stream)
int		RM_PbrNeedsTangents (const rmodel_t *rm);
// set by the engine before a model's properties are resolved: r_pbr 0 or the pbr program does not fit the driver; a pbr material
// is then resolved and drawn as the same file without the key (its maps not drawn, no pbr rule applies)
extern int	rm_pbr_disabled;
// an image .props set that says shading = pbr
int		RM_PropsHasPbr (const rm_propset_t *set);
float	RM_SrgbToLinear (float c);
float	RM_LinearToSrgb (float x);

// gl_model.c: the images and the pbr rules of a glTF model, run by the model loader (and by r_modeltest on a model of its own)
struct model_s;
void	Mod_PropsImages (struct model_s *mod, rmodel_t *rm, const byte *glb);
int		Mod_PbrErrors (rmodel_t *rm, const char *name);
int		Mod_PbrDisabled (void);

#endif
