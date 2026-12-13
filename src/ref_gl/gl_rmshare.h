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
 * gl_rmshare.h (include after gl_rmodel.h): helpers of the glTF replacement loader (gl_rmgltf.c) that the MD3 loader (gl_rmmd3.c) shares.
 * They were static in gl_rmgltf.c; their behaviour is unchanged.
 */
#ifndef GL_RMSHARE_H
#define GL_RMSHARE_H

struct cgltf_data;
struct cgltf_node;

void		*Gltf_Alloc (rm_arena_t *a, size_t size);						// from the model's arena (hunk or malloc'd), zeroed; counts arena->total
rmodel_t	*Gltf_Fail (rm_error_t *err, const char *name, const char *fmt, ...);	// fills err (digest "GLTF REJECTED: ...", drop "name: ..."); returns NULL
int			Gltf_NormalIndex (const float *n);								// the nearest of the 162 table normals
int			Gltf_FitShadowZ (rmodel_t *rm, const rmodel_t *orig, int nv, int sizing);	// shadow_z of the first nv vertices from the original (needs fpos)
int			Gltf_NameSubobject (const char *name, int *obj);				// "x.sub<N>" (Blender's ".001" may follow): 1 and *obj, else 0
int			Gltf_EmitterNodeNumber (const char *name);						// "emitter_<n>..." (n not followed by another digit): n, else -1
// the original's sfx entries attached to the replacement's vertices: data == NULL (an MD3) uses the automatic rule only (nearest vertex)
void		Gltf_AttachEmitters (rm_arena_t *arena, rmodel_t *rm, const rmodel_t *orig, const struct cgltf_data *data, const struct cgltf_node *mesh_node, const char *name, int verbose);

// the frame mapping (X.frames, manual/modding.md "Frame mapping: `range`"): one `range FIRST COUNT CLIP START [END]` line
typedef struct
{
	int		first, count;
	char	clip[32];
	float	t0, t1;
}	skel_mapline_t;

#define SKEL_MAX_MAPLINES	1024
#define MORPH_MAX_TEXT		65536			// the largest mapping text (X.frames) read

// the range lines of a mapping text (other .frames keywords skipped): 1, else 0 and msg
int			Skel_ParseMapping (const char *text, skel_mapline_t *lines, int *nlines, char *msg, int msgsize);
// X.frames beside the model name (X.mdx -> X.frames), else extras.kingpin.frames of node (NULL: X.frames only): 1 found, 0 none, -1 error (msg)
int			Gltf_MappingText (const char *name, const struct cgltf_node *node, char *text, int size, char *msg, int msgsize);

#endif
