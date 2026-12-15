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
 * gl_core.h: model-independent shared OpenGL layer.
 * Include after gl_local.h.
 *
 *   gl_caps.c     capability detection, entry points (GL 2.1 core names via QGL_GetProcAddress)
 *   gl_buffer.c   static and streamed buffer objects
 *   gl_program.c  GLSL 1.20 program build, cached uniforms, fixed attribute locations
 *   gl_vstate.c   vertex set-up and bound-object cache, reset to fixed function
 *   gl_selftest.c development console command gl_selftest
 *
 * Nothing in the layer knows models, entities or surfaces. Texture bindings stay owned by GL_Bind / GL_MBind.
 */
#ifndef GL_CORE_H
#define GL_CORE_H

#include <stddef.h>

/* ---- types and enums missing from the Windows GL 1.1 header ------------------------------------------------ */

typedef ptrdiff_t	glc_sizeiptr;		/* GLsizeiptr */
typedef char		glc_char;			/* GLchar */

#define GLC_ARRAY_BUFFER				0x8892
#define GLC_ELEMENT_ARRAY_BUFFER		0x8893
#define GLC_PIXEL_UNPACK_BUFFER			0x88EC
#define GLC_ARRAY_BUFFER_BINDING		0x8894
#define GLC_ELEMENT_ARRAY_BUFFER_BINDING 0x8895
#define GLC_STREAM_DRAW					0x88E0
#define GLC_STATIC_DRAW					0x88E4
#define GLC_DYNAMIC_DRAW				0x88E8
#define GLC_FRAGMENT_SHADER				0x8B30
#define GLC_VERTEX_SHADER				0x8B31
#define GLC_COMPILE_STATUS				0x8B81
#define GLC_LINK_STATUS					0x8B82
#define GLC_INFO_LOG_LENGTH				0x8B84
#define GLC_CURRENT_PROGRAM				0x8B8D
#define GLC_SHADING_LANGUAGE_VERSION	0x8B8C
#define GLC_MAX_VERTEX_ATTRIBS			0x8869
#define GLC_MAX_VERTEX_UNIFORM_COMPONENTS 0x8B4A
#define GLC_MAX_FRAGMENT_UNIFORM_COMPONENTS 0x8B49
#define GLC_MAX_VARYING_FLOATS			0x8B4B
#define GLC_MAX_TEXTURE_UNITS			0x84E2
#define GLC_MAX_TEXTURE_IMAGE_UNITS		0x8872
#define GLC_MAX_ELEMENTS_VERTICES		0x80E8
#define GLC_MAX_ELEMENTS_INDICES		0x80E9
#define GLC_VERTEX_ATTRIB_ARRAY_ENABLED	0x8622
#define GLC_MAP_WRITE_BIT				0x0002
#define GLC_MAP_INVALIDATE_RANGE_BIT	0x0004
#define GLC_MAP_UNSYNCHRONIZED_BIT		0x0020
#define GLC_BGRA						0x80E1
#define GLC_UNSIGNED_INT_8_8_8_8_REV	0x8367

/* ---- capabilities --------------------------------------------------------------------------------------- */

typedef struct {
	int      version_major, version_minor;		// parsed from GL_VERSION (0.0 if unparsable)
	int      glsl_major, glsl_minor;			// parsed from GL_SHADING_LANGUAGE_VERSION (0.0 when GL < 2.0)
	qboolean gl21;								// GL >= 2.1: VBO, GLSL 1.20, PBO are core
	qboolean glsl120;							// GLSL >= 1.20
	qboolean entry_points;						// every required core entry point was found
	qboolean gpu_ok;							// gl21 && glsl120 && entry_points: what a GPU-path client needs
	int      max_vertex_attribs;				// >= 16 in 2.0
	int      max_vertex_uniform_components;		// >= 512
	int      max_fragment_uniform_components;
	int      max_varying_floats;
	int      max_texture_units;					// fixed-function units
	int      max_texture_image_units;			// fragment samplers
	int      max_texture_size;
	int      max_elements_vertices, max_elements_indices;
	// optional, run-time detected, each with a defined behaviour when absent
	qboolean map_buffer_range;					// GL 3.0 / ARB_map_buffer_range    -> else glBufferSubData
	qboolean vertex_array_object;				// GL 3.0 / ARB_vertex_array_object -> else attribute cache (reported only, not used: see gl_vstate.c)
	qboolean draw_elements_base_vertex;			// GL 3.2 / ARB_draw_elements_base_vertex -> else rebased indices
	qboolean instanced_arrays;					// GL 3.3 / ARB_instanced_arrays    -> else one draw per instance
	float    max_anisotropy;					// GL_EXT_texture_filter_anisotropic: GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, 0 = absent
	qboolean multi_draw_elements;				// GL 1.4 / EXT_multi_draw_arrays
	qboolean texture_2d_array;					// GL 3.0 / EXT_texture_array
	int      max_array_texture_layers;			// GL_MAX_ARRAY_TEXTURE_LAYERS, 0 when absent
	qboolean pbr_ok;							// the pbr program fits the driver (texture image units, fragment uniforms, varyings, attributes)
	char     pbr_reason[96];					// why not
} glcaps_t;

extern glcaps_t glcaps;

// what the pbr program needs (gl_caps.c checks them; the counts are of rmg_pbr_fs_body / vs_body, gl_rmgpu.c)
#define PBR_TEXTURE_UNITS			6
#define PBR_FS_UNIFORM_COMPONENTS	268
#define PBR_VARYING_FLOATS			14

void     GLC_Init (void);						// R_Init, after context creation and the extension block; repeats on vid_restart
void     GLC_Shutdown (void);					// R_Shutdown, context still current: frees buffers and programs, drops entry points
qboolean GLC_OkForGpuPath (void);				// glcaps.gpu_ok. The only place the "GL 2.1 required" decision is read.
void     GLC_Print (void);						// capabilities to the console
const char *GLC_RequirementText (void);			// "OpenGL 2.1 with GLSL 1.20 is required; driver reports OpenGL a.b, GLSL c.d" (static buffer)
#define  glc_ok_for_gpu_path()	GLC_OkForGpuPath ()
// what gates an optional feature (never "the entry point is not NULL": some drivers return a stub for any name; qgl.h)
qboolean GLC_Version (int major, int minor);		// the context is OpenGL major.minor or later (false before GLC_Init)
qboolean GLC_Extension (const char *name);			// the driver lists the extension (the string, or glGetStringi on GL 3.0+)
qboolean GLC_NameInList (const char *list, const char *name);	// name is a whole word of the space-separated list (an extension string)
void     GLC_SelfTest_Register (void);			// used by GLC_Init / GLC_Shutdown (gl_selftest.c)
void     GLC_SelfTest_Unregister (void);

/* ---- entry points (GL 2.1 core names, loaded by GLC_Init; NULL when absent) --------------------------------- */

extern void   (APIENTRY *qglGenBuffers) (GLsizei n, GLuint *buffers);
extern void   (APIENTRY *qglDeleteBuffers) (GLsizei n, const GLuint *buffers);
extern void   (APIENTRY *qglBindBuffer) (GLenum target, GLuint buffer);
extern void   (APIENTRY *qglBufferData) (GLenum target, glc_sizeiptr size, const void *data, GLenum usage);
extern void   (APIENTRY *qglBufferSubData) (GLenum target, glc_sizeiptr offset, glc_sizeiptr size, const void *data);
extern void   (APIENTRY *qglGetBufferSubData) (GLenum target, glc_sizeiptr offset, glc_sizeiptr size, void *data);
extern GLboolean (APIENTRY *qglUnmapBuffer) (GLenum target);
extern void * (APIENTRY *qglMapBufferRange) (GLenum target, glc_sizeiptr offset, glc_sizeiptr length, GLbitfield access);	// optional

extern GLuint (APIENTRY *qglCreateShader) (GLenum type);
extern void   (APIENTRY *qglShaderSource) (GLuint shader, GLsizei count, const glc_char **string, const GLint *length);
extern void   (APIENTRY *qglCompileShader) (GLuint shader);
extern void   (APIENTRY *qglGetShaderiv) (GLuint shader, GLenum pname, GLint *params);
extern void   (APIENTRY *qglGetShaderInfoLog) (GLuint shader, GLsizei bufsize, GLsizei *length, glc_char *infolog);
extern void   (APIENTRY *qglDeleteShader) (GLuint shader);
extern GLuint (APIENTRY *qglCreateProgram) (void);
extern void   (APIENTRY *qglAttachShader) (GLuint program, GLuint shader);
extern void   (APIENTRY *qglBindAttribLocation) (GLuint program, GLuint index, const glc_char *name);
extern void   (APIENTRY *qglLinkProgram) (GLuint program);
extern void   (APIENTRY *qglGetProgramiv) (GLuint program, GLenum pname, GLint *params);
extern void   (APIENTRY *qglGetProgramInfoLog) (GLuint program, GLsizei bufsize, GLsizei *length, glc_char *infolog);
extern void   (APIENTRY *qglDeleteProgram) (GLuint program);
extern void   (APIENTRY *qglUseProgram) (GLuint program);
extern GLint  (APIENTRY *qglGetUniformLocation) (GLuint program, const glc_char *name);
extern void   (APIENTRY *qglUniform1i) (GLint loc, GLint v);
extern void   (APIENTRY *qglUniform1f) (GLint loc, GLfloat v);
extern void   (APIENTRY *qglUniform1fv) (GLint loc, GLsizei count, const GLfloat *v);
extern void   (APIENTRY *qglUniform3fv) (GLint loc, GLsizei count, const GLfloat *v);
extern void   (APIENTRY *qglUniform4fv) (GLint loc, GLsizei count, const GLfloat *v);
extern void   (APIENTRY *qglUniformMatrix3x4fv) (GLint loc, GLsizei count, GLboolean transpose, const GLfloat *v);

extern void   (APIENTRY *qglEnableVertexAttribArray) (GLuint index);
extern void   (APIENTRY *qglDisableVertexAttribArray) (GLuint index);
extern void   (APIENTRY *qglVertexAttribPointer) (GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer);
extern void   (APIENTRY *qglGetVertexAttribiv) (GLuint index, GLenum pname, GLint *params);

extern void   (APIENTRY *qglMultiDrawElements) (GLenum mode, const GLsizei *count, GLenum type, const void *const *indices, GLsizei drawcount);
extern void   (APIENTRY *qglTexImage3D) (GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLsizei depth, GLint border, GLenum format, GLenum type, const void *pixels);
extern void   (APIENTRY *qglTexSubImage3D) (GLenum target, GLint level, GLint xoffset, GLint yoffset, GLint zoffset, GLsizei width, GLsizei height, GLsizei depth, GLenum format, GLenum type, const void *pixels);
extern void   (APIENTRY *qglGenerateMipmap) (GLenum target);

/* ---- buffers --------------------------------------------------------------------------------------------- */

/*
 * A glbuf_t is a plain value (it may be copied into a model's gpu block). The layer keeps its own registry of ids so
 * GLB_FreeAll can release everything on context loss; owners must reset their copies (memset 0) after GLB_FreeAll and
 * recreate through their reload paths.
 */
typedef struct {
	unsigned id;
	GLenum   target;
	GLenum   usage;
	int      size;
	int      head;			// stream: next free byte
	int      committed;		// stream: bytes below this are already in the GL buffer
	byte    *shadow;		// stream: CPU block that allocations hand out (owned by the registry)
} glbuf_t;

typedef struct {
	int static_bytes;		// currently allocated static bytes
	int stream_bytes;		// currently allocated stream capacity
	int buffers;			// live buffers
	int streamed_bytes;		// bytes committed since GLB_ResetFrameStats
	int orphans;			// stream buffer wraps since GLB_ResetFrameStats
} glbstats_t;

extern glbstats_t glb_stats;

void  GLB_CreateStatic (glbuf_t *b, GLenum target, const void *data, int size);	// GL_STATIC_DRAW, uploaded once
void  GLB_CreateStream (glbuf_t *b, GLenum target, int size);						// GL_STREAM_DRAW ring
void *GLB_StreamAlloc  (glbuf_t *b, int bytes, int align, int *offset);			// CPU pointer + offset in the buffer; NULL if bytes > size
void  GLB_StreamCommit (glbuf_t *b);												// upload what was allocated since the last commit
void  GLB_Free (glbuf_t *b);
void  GLB_FreeAll (void);															// vid_restart / shutdown
void  GLB_ResetFrameStats (void);													// clears streamed_bytes and orphans

/* ---- programs -------------------------------------------------------------------------------------------- */

#define GLP_MAX_UNIFORMS 48		/* was 32; the pbr program has more (GLP_Uniform silently returns -1 beyond it) */

/* one shared attribute enum: the location of an attribute is the same in every program */
typedef enum {
	GLA_POSITION, GLA_POSITION_OLD, GLA_NORMAL, GLA_NORMAL_OLD, GLA_TEXCOORD0, GLA_TEXCOORD1,
	GLA_COLOR, GLA_JOINTS, GLA_WEIGHTS, GLA_MISC,
	GLA_POSITION_3, GLA_NORMAL_3,		/* the third frame stream of a model that fades (BLEND3) */
	GLA_TANGENT, GLA_TANGENT_OLD, GLA_TANGENT_3,	/* tangents of the models with a pbr normal map (xyz, w), per frame for morph models with tangent deltas */
	GLA_COUNT
} glattrib_t;

extern const char *glp_attrib_names[GLA_COUNT];	// "a_position", "a_position_old", ... usable as the attribs argument of GLP_Build

typedef struct {
	unsigned id;
	int      num_uniforms;
	struct { int loc; int type; int count; int valid; float cache[16]; char name[32]; } u[GLP_MAX_UNIFORMS];
} glprog_t;

/*
 * Builds "#version 120\n" + defines + source for both stages. attribs[i] (NULL entries skipped) is bound to location i
 * before linking. Returns false and prints the compile / link log (prefixed with name) on failure, the caller decides
 * whether that is fatal (it is, for a client that has no other path).
 */
qboolean GLP_Build (glprog_t *p, const char *name, const char *vs, const char *fs,
                    const char *defines, const char **attribs, int num_attribs);
int   GLP_Uniform (glprog_t *p, const char *name);		// handle resolved once after link; -1 if optimised out
void  GLP_Set1i (glprog_t *p, int h, int v);			// the Set calls make p current if it is not; handle -1 is ignored
void  GLP_Set1f (glprog_t *p, int h, float v);
void  GLP_Set1fv (glprog_t *p, int h, int count, const float *v);
void  GLP_Set3fv (glprog_t *p, int h, const float *v);
void  GLP_Set4fv (glprog_t *p, int h, const float *v);
void  GLP_Set3fvN (glprog_t *p, int h, int count, const float *v);	// vec3 arrays
void  GLP_Set4fvN (glprog_t *p, int h, int count, const float *v);	// vec4 arrays
void  GLP_SetMatrix3x4fv (glprog_t *p, int h, int count, const float *v);	// bone palettes, uncached
void  GLP_Use (glprog_t *p);							// cached; GLP_Use (NULL) returns to fixed function
void  GLP_Free (glprog_t *p);
void  GLP_FreeAll (void);
void  GLP_UseId (unsigned id);						// restore an id from GLP_Current ((unsigned)-1 = 0)
unsigned GLP_Current (void);							// program id the cache believes is bound (0 = fixed function), (unsigned)-1 if unknown
void  GLP_InvalidateCache (void);						// after state was changed behind the layer's back

extern int glp_stats_uniform_sets, glp_stats_uniform_skipped;	// uniform calls issued / skipped by the cache

/* snippets shared by shader sources (GLSL 1.20, compatibility built-ins) */
extern const char glp_snip_fog_vs[];	// declares "varying float v_fogz;" and "void fog_vertex (vec4 eye)" (eye-space distance for the fragment stage)
extern const char glp_snip_fog_fs[];	// declares "varying float v_fogz;", "uniform float u_fogon" (0 / 1) and "vec4 fog_apply (vec4 c)": GL_EXP per fragment from gl_Fog.density, mixing gl_Fog.color (the legacy fog mode is not read)

/* ---- vertex set-up and state cache ---------------------------------------------------------------------- */

typedef struct { byte attrib; byte size; GLenum type; byte normalized; unsigned short offset; } glvattr_t;
typedef struct { const glvattr_t *attrs; int num_attrs; int stride; } glvformat_t;

void GLV_BindBuffer (GLenum target, unsigned id);							// cached per target
void GLV_SetStream  (const glvformat_t *fmt, const glbuf_t *vbo, int base_offset);	// several per draw (frame / oldframe / static)
void GLV_Draw       (GLenum mode, int count, GLenum index_type, const glbuf_t *ibo, int index_offset);
																			// applies the attribute diff, then glDrawElements (ibo NULL: glDrawArrays from index_offset)
void GLV_Reset      (void);													// no arrays, no buffers, no program: before legacy code runs
void GLV_Invalidate (void);													// forget what is bound (after code changed it behind our back)
unsigned GLV_BoundBuffer (GLenum target);									// cached id, (unsigned)-1 if unknown

#endif
