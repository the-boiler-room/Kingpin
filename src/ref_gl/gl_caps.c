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
 * gl_caps.c: capability detection and entry points of the shared GL layer (gl_core.h).
 *
 * Lands with no client: GLC_Init only detects and prints. It never refuses to run; a later client asks
 * GLC_OkForGpuPath () and decides (the hard GL 2.1 requirement is applied there, not here).
 */
#define R_LOG_AREA	LA_VIDEO		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_core.h"
#include "gl_rmodel.h"

glcaps_t glcaps;

void   (APIENTRY *qglGenBuffers) (GLsizei, GLuint *);
void   (APIENTRY *qglDeleteBuffers) (GLsizei, const GLuint *);
void   (APIENTRY *qglBindBuffer) (GLenum, GLuint);
void   (APIENTRY *qglBufferData) (GLenum, glc_sizeiptr, const void *, GLenum);
void   (APIENTRY *qglBufferSubData) (GLenum, glc_sizeiptr, glc_sizeiptr, const void *);
void   (APIENTRY *qglGetBufferSubData) (GLenum, glc_sizeiptr, glc_sizeiptr, void *);
GLboolean (APIENTRY *qglUnmapBuffer) (GLenum);
void * (APIENTRY *qglMapBufferRange) (GLenum, glc_sizeiptr, glc_sizeiptr, GLbitfield);

GLuint (APIENTRY *qglCreateShader) (GLenum);
void   (APIENTRY *qglShaderSource) (GLuint, GLsizei, const glc_char **, const GLint *);
void   (APIENTRY *qglCompileShader) (GLuint);
void   (APIENTRY *qglGetShaderiv) (GLuint, GLenum, GLint *);
void   (APIENTRY *qglGetShaderInfoLog) (GLuint, GLsizei, GLsizei *, glc_char *);
void   (APIENTRY *qglDeleteShader) (GLuint);
GLuint (APIENTRY *qglCreateProgram) (void);
void   (APIENTRY *qglAttachShader) (GLuint, GLuint);
void   (APIENTRY *qglBindAttribLocation) (GLuint, GLuint, const glc_char *);
void   (APIENTRY *qglLinkProgram) (GLuint);
void   (APIENTRY *qglGetProgramiv) (GLuint, GLenum, GLint *);
void   (APIENTRY *qglGetProgramInfoLog) (GLuint, GLsizei, GLsizei *, glc_char *);
void   (APIENTRY *qglDeleteProgram) (GLuint);
void   (APIENTRY *qglUseProgram) (GLuint);
GLint  (APIENTRY *qglGetUniformLocation) (GLuint, const glc_char *);
void   (APIENTRY *qglUniform1i) (GLint, GLint);
void   (APIENTRY *qglUniform1f) (GLint, GLfloat);
void   (APIENTRY *qglUniform1fv) (GLint, GLsizei, const GLfloat *);
void   (APIENTRY *qglUniform3fv) (GLint, GLsizei, const GLfloat *);
void   (APIENTRY *qglUniform4fv) (GLint, GLsizei, const GLfloat *);
void   (APIENTRY *qglUniformMatrix3x4fv) (GLint, GLsizei, GLboolean, const GLfloat *);

void   (APIENTRY *qglEnableVertexAttribArray) (GLuint);
void   (APIENTRY *qglDisableVertexAttribArray) (GLuint);
void   (APIENTRY *qglVertexAttribPointer) (GLuint, GLint, GLenum, GLboolean, GLsizei, const void *);
void   (APIENTRY *qglGetVertexAttribiv) (GLuint, GLenum, GLint *);

void   (APIENTRY *qglMultiDrawElements) (GLenum, const GLsizei *, GLenum, const void *const *, GLsizei);
void   (APIENTRY *qglTexImage3D) (GLenum, GLint, GLint, GLsizei, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *);
void   (APIENTRY *qglTexSubImage3D) (GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei, GLenum, GLenum, const void *);
void   (APIENTRY *qglGenerateMipmap) (GLenum);

/* optional entry points: only their presence is recorded for now, no client calls them yet */
static void *opt_bind_vertex_array, *opt_draw_elements_base_vertex, *opt_vertex_attrib_divisor, *opt_draw_elements_instanced;

/* glGetStringi (GL 3.0): the extension list one name at a time, loaded by GLC_Init when the version has it */
static const GLubyte * (APIENTRY *qglGetStringi) (GLenum, GLuint);
#define GLC_NUM_EXTENSIONS	0x821D

qboolean GLC_NameInList (const char *list, const char *name)
{
	const char *s = list;
	size_t n = strlen (name);

	if (!s)
		return false;
	while ((s = strstr (s, name)) != NULL)
	{
		if ((s == list || s[-1] == ' ') && (s[n] == ' ' || s[n] == 0))
			return true;
		s += n;
	}
	return false;
}

static int GLC_HaveExt (const char *name)
{
	return GLC_NameInList (gl_config.extensions_string, name);
}

/* GLC_Extension (gl_core.h): the extension string first, then on GL 3.0 and later the list that glGetStringi gives (a driver may
   cut the string short for an old game; the list is complete) */
qboolean GLC_Extension (const char *name)
{
	GLint	n = 0, i;

	if (GLC_HaveExt (name))
		return true;
	if (!qglGetStringi)
		return false;
	qglGetIntegerv (GLC_NUM_EXTENSIONS, &n);
	if (qglGetError () != GL_NO_ERROR)
		return false;
	for (i = 0; i < n; i++)
	{
		const char	*e = (const char *) qglGetStringi (GL_EXTENSIONS, (GLuint) i);

		if (e && !strcmp (e, name))
			return true;
	}
	return false;
}

/* GLC_Version (gl_core.h): the context's GL_VERSION is major.minor or later */
qboolean GLC_Version (int major, int minor)
{
	return glcaps.version_major > major || (glcaps.version_major == major && glcaps.version_minor >= minor);
}

static void GLC_ParseVersion (const char *s, int *major, int *minor)
{
	*major = *minor = 0;
	if (!s)
		return;
	while (*s && (*s < '0' || *s > '9'))	// "OpenGL ES 2.0 ..." style prefixes
		s++;
	if (*s)
	{
		*major = atoi (s);
		while (*s >= '0' && *s <= '9')
			s++;
		if (*s == '.')
			*minor = atoi (s + 1);
	}
}

static int GLC_GetInt (GLenum pname, int fallback)
{
	GLint v = 0;

	qglGetIntegerv (pname, &v);
	if (qglGetError () != GL_NO_ERROR || v <= 0)
		return fallback;
	return v;
}

#define LOAD(var, name)	do { *(void **) &(var) = QGL_GetProcAddress (name); if (!(var)) missing++; } while (0)

void GLC_Init (void)
{
	const char *ver, *glslver;
	int missing = 0;
	int ver_num;

	memset (&glcaps, 0, sizeof (glcaps));

	ver = (const char *) qglGetString (GL_VERSION);
	GLC_ParseVersion (ver, &glcaps.version_major, &glcaps.version_minor);
	ver_num = glcaps.version_major * 10 + glcaps.version_minor;
	glcaps.gl21 = ver_num >= 21;
	*(void **) &qglGetStringi = ver_num >= 30 ? QGL_GetProcAddress ("glGetStringi") : NULL;

	if (glcaps.version_major >= 2)
	{
		glslver = (const char *) qglGetString (GLC_SHADING_LANGUAGE_VERSION);
		if (qglGetError () != GL_NO_ERROR)
			glslver = NULL;
		GLC_ParseVersion (glslver, &glcaps.glsl_major, &glcaps.glsl_minor);
		glcaps.glsl120 = glcaps.glsl_major * 100 + glcaps.glsl_minor >= 120;
	}

	/* required entry points: core names only */
	if (glcaps.gl21)
	{
		LOAD (qglGenBuffers, "glGenBuffers");
		LOAD (qglDeleteBuffers, "glDeleteBuffers");
		LOAD (qglBindBuffer, "glBindBuffer");
		LOAD (qglBufferData, "glBufferData");
		LOAD (qglBufferSubData, "glBufferSubData");
		LOAD (qglGetBufferSubData, "glGetBufferSubData");
		LOAD (qglUnmapBuffer, "glUnmapBuffer");
		LOAD (qglCreateShader, "glCreateShader");
		LOAD (qglShaderSource, "glShaderSource");
		LOAD (qglCompileShader, "glCompileShader");
		LOAD (qglGetShaderiv, "glGetShaderiv");
		LOAD (qglGetShaderInfoLog, "glGetShaderInfoLog");
		LOAD (qglDeleteShader, "glDeleteShader");
		LOAD (qglCreateProgram, "glCreateProgram");
		LOAD (qglAttachShader, "glAttachShader");
		LOAD (qglBindAttribLocation, "glBindAttribLocation");
		LOAD (qglLinkProgram, "glLinkProgram");
		LOAD (qglGetProgramiv, "glGetProgramiv");
		LOAD (qglGetProgramInfoLog, "glGetProgramInfoLog");
		LOAD (qglDeleteProgram, "glDeleteProgram");
		LOAD (qglUseProgram, "glUseProgram");
		LOAD (qglGetUniformLocation, "glGetUniformLocation");
		LOAD (qglUniform1i, "glUniform1i");
		LOAD (qglUniform1f, "glUniform1f");
		LOAD (qglUniform1fv, "glUniform1fv");
		LOAD (qglUniform3fv, "glUniform3fv");
		LOAD (qglUniform4fv, "glUniform4fv");
		LOAD (qglUniformMatrix3x4fv, "glUniformMatrix3x4fv");
		LOAD (qglEnableVertexAttribArray, "glEnableVertexAttribArray");
		LOAD (qglDisableVertexAttribArray, "glDisableVertexAttribArray");
		LOAD (qglVertexAttribPointer, "glVertexAttribPointer");
		LOAD (qglGetVertexAttribiv, "glGetVertexAttribiv");
	}
	glcaps.entry_points = glcaps.gl21 && missing == 0;
	glcaps.gpu_ok = glcaps.gl21 && glcaps.glsl120 && glcaps.entry_points;

	if (glcaps.entry_points)
	{
		/* limits (only queried where the enum is valid) */
		glcaps.max_vertex_attribs = GLC_GetInt (GLC_MAX_VERTEX_ATTRIBS, 16);
		glcaps.max_vertex_uniform_components = GLC_GetInt (GLC_MAX_VERTEX_UNIFORM_COMPONENTS, 512);
		{
			// joints per draw of a skeletal model: 12 uniform components each, minus what the rest of the model program uses (<= 640)
			int			n = (glcaps.max_vertex_uniform_components - 640) / 12;

			rm_palette_size_gpu = n < 8 ? 8 : (n > 128 ? 128 : n);
		}
		glcaps.max_fragment_uniform_components = GLC_GetInt (GLC_MAX_FRAGMENT_UNIFORM_COMPONENTS, 64);
		glcaps.max_varying_floats = GLC_GetInt (GLC_MAX_VARYING_FLOATS, 32);
		glcaps.max_texture_image_units = GLC_GetInt (GLC_MAX_TEXTURE_IMAGE_UNITS, 2);
		glcaps.max_elements_vertices = GLC_GetInt (GLC_MAX_ELEMENTS_VERTICES, 0);
		glcaps.max_elements_indices = GLC_GetInt (GLC_MAX_ELEMENTS_INDICES, 0);
	}
	glcaps.max_texture_units = GLC_GetInt (GLC_MAX_TEXTURE_UNITS, 0);
	glcaps.max_texture_size = GLC_GetInt (GL_MAX_TEXTURE_SIZE, 0);

	/* optional features: core version or extension, loaded by their unsuffixed names (identical for ARB and core) */
	if (glcaps.entry_points)
	{
		if (ver_num >= 30 || GLC_HaveExt ("GL_ARB_map_buffer_range"))
		{
			*(void **) &qglMapBufferRange = QGL_GetProcAddress ("glMapBufferRange");
			glcaps.map_buffer_range = qglMapBufferRange != NULL;
		}
		if (ver_num >= 30 || GLC_HaveExt ("GL_ARB_vertex_array_object"))
		{
			opt_bind_vertex_array = QGL_GetProcAddress ("glBindVertexArray");
			glcaps.vertex_array_object = opt_bind_vertex_array != NULL && QGL_GetProcAddress ("glGenVertexArrays") != NULL;
		}
		if (ver_num >= 32 || GLC_HaveExt ("GL_ARB_draw_elements_base_vertex"))
		{
			opt_draw_elements_base_vertex = QGL_GetProcAddress ("glDrawElementsBaseVertex");
			glcaps.draw_elements_base_vertex = opt_draw_elements_base_vertex != NULL;
		}
		if (ver_num >= 33 || GLC_HaveExt ("GL_ARB_instanced_arrays"))
		{
			// ARB names carry a suffix here, the one place where a name other than the core one is looked up
			opt_vertex_attrib_divisor = QGL_GetProcAddress ("glVertexAttribDivisor");
			if (!opt_vertex_attrib_divisor)
				opt_vertex_attrib_divisor = QGL_GetProcAddress ("glVertexAttribDivisorARB");
			opt_draw_elements_instanced = QGL_GetProcAddress ("glDrawElementsInstanced");
			if (!opt_draw_elements_instanced)
				opt_draw_elements_instanced = QGL_GetProcAddress ("glDrawElementsInstancedARB");
			glcaps.instanced_arrays = opt_vertex_attrib_divisor != NULL && opt_draw_elements_instanced != NULL;
		}
	}

	if (GLC_HaveExt ("GL_EXT_texture_filter_anisotropic"))
	{
		GLfloat a = 0;

		qglGetFloatv (0x84FF /* GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT */, &a);
		if (qglGetError () == GL_NO_ERROR && a >= 1)
			glcaps.max_anisotropy = a;
	}

	*(void **) &qglMultiDrawElements = QGL_GetProcAddress ("glMultiDrawElements");
	if (!qglMultiDrawElements)
		*(void **) &qglMultiDrawElements = QGL_GetProcAddress ("glMultiDrawElementsEXT");
	glcaps.multi_draw_elements = qglMultiDrawElements != NULL;

	if (ver_num >= 30 || GLC_HaveExt ("GL_EXT_texture_array"))
	{
		*(void **) &qglTexImage3D = QGL_GetProcAddress ("glTexImage3D");
		if (!qglTexImage3D)
			*(void **) &qglTexImage3D = QGL_GetProcAddress ("glTexImage3DEXT");
		*(void **) &qglTexSubImage3D = QGL_GetProcAddress ("glTexSubImage3D");
		if (!qglTexSubImage3D)
			*(void **) &qglTexSubImage3D = QGL_GetProcAddress ("glTexSubImage3DEXT");
		*(void **) &qglGenerateMipmap = QGL_GetProcAddress ("glGenerateMipmap");
		if (!qglGenerateMipmap)
			*(void **) &qglGenerateMipmap = QGL_GetProcAddress ("glGenerateMipmapEXT");
		if (qglTexImage3D && qglTexSubImage3D)
		{
			GLint layers = 0;
			while (qglGetError () != GL_NO_ERROR) {}
			qglGetIntegerv (0x88FF /* GL_MAX_ARRAY_TEXTURE_LAYERS */, &layers);
			if (qglGetError () == GL_NO_ERROR && layers >= 64)
			{
				glcaps.max_array_texture_layers = layers;
				glcaps.texture_2d_array = true;
			}
		}
	}

	/* what the pbr program needs beyond the OpenGL 2.1 minimums (capability, not version): 6 texture image units (base colour,
	   environment, metallic-roughness, emissive, normal, occlusion), its fragment uniforms (PBR_FS_UNIFORM_COMPONENTS: 67 vec4 slots counted from
	   rmg_pbr_fs_body, the fog snippet's included), 14 varying floats, the attribute slots of every GLA_* name. sRGB textures are core in 2.1 */
	glcaps.pbr_ok = false;
	glcaps.pbr_reason[0] = 0;
	if (!glcaps.gpu_ok)
		Com_sprintf (glcaps.pbr_reason, sizeof (glcaps.pbr_reason), "no GPU path");
	else if (glcaps.max_texture_image_units < PBR_TEXTURE_UNITS)
		Com_sprintf (glcaps.pbr_reason, sizeof (glcaps.pbr_reason), "%d texture image units, %d needed", glcaps.max_texture_image_units, PBR_TEXTURE_UNITS);
	else if (glcaps.max_fragment_uniform_components < PBR_FS_UNIFORM_COMPONENTS)
		Com_sprintf (glcaps.pbr_reason, sizeof (glcaps.pbr_reason), "%d fragment uniform components, %d needed", glcaps.max_fragment_uniform_components, PBR_FS_UNIFORM_COMPONENTS);
	else if (glcaps.max_varying_floats < PBR_VARYING_FLOATS)
		Com_sprintf (glcaps.pbr_reason, sizeof (glcaps.pbr_reason), "%d varying floats, %d needed", glcaps.max_varying_floats, PBR_VARYING_FLOATS);
	else if (glcaps.max_vertex_attribs < GLA_COUNT)
		Com_sprintf (glcaps.pbr_reason, sizeof (glcaps.pbr_reason), "%d vertex attributes, %d needed", glcaps.max_vertex_attribs, GLA_COUNT);
	else
		glcaps.pbr_ok = true;
#ifdef RM_PBR_TEST_INCAPABLE
	glcaps.pbr_ok = false;
	Com_sprintf (glcaps.pbr_reason, sizeof (glcaps.pbr_reason), "forced by the test build");
#endif

	/* a buffer layer built on a previous context is gone with that context */
	memset (&glb_stats, 0, sizeof (glb_stats));
	GLV_Invalidate ();
	GLP_InvalidateCache ();

	GLC_Print ();
	GLC_SelfTest_Register ();
}

void GLC_Shutdown (void)
{
	GLC_SelfTest_Unregister ();
	if (glcaps.entry_points)
	{
		GLV_Reset ();		// leave the context without arrays, buffers or a program
		GLP_FreeAll ();
		GLB_FreeAll ();
	}
	memset (&glcaps, 0, sizeof (glcaps));
	qglGenBuffers = NULL;	// the rest is overwritten by the next GLC_Init; one NULL marks "no layer"
	qglMultiDrawElements = NULL;
	qglTexImage3D = NULL;
	qglTexSubImage3D = NULL;
	qglGenerateMipmap = NULL;
	qglGetStringi = NULL;
}

qboolean GLC_OkForGpuPath (void)
{
	return glcaps.gpu_ok;
}

const char *GLC_RequirementText (void)
{
	static char text[160];

	Com_sprintf (text, sizeof (text), "OpenGL 2.1 with GLSL 1.20 is required; driver reports OpenGL %d.%d, GLSL %d.%02d",
		glcaps.version_major, glcaps.version_minor, glcaps.glsl_major, glcaps.glsl_minor);
	return text;
}

void GLC_Print (void)
{
	R_Printf (PRINT_DEVELOPER, "GL_VERSION: %d.%d, GLSL %d.%02d\n", glcaps.version_major, glcaps.version_minor, glcaps.glsl_major, glcaps.glsl_minor);
	// the startup / video.init event carries gpu_path and pbr (gl_logstats.c); only a missing GPU path is
	// said on its own, as a warning
	if (glcaps.gpu_ok)
		R_Printf (PRINT_DEVELOPER, "GL layer: GPU path available\n");
	else
		R_Printf (PRINT_ALL, "WARNING: GL layer: GPU path NOT available (%s%s)\n", GLC_RequirementText (),
			glcaps.gl21 && !glcaps.entry_points ? ", entry points missing" : "");
	R_Printf (PRINT_ALL, "...limits: attribs %d, vs uniforms %d, fs uniforms %d, varyings %d, tex units %d, tex image units %d, tex size %d, elements %d/%d\n",
		glcaps.max_vertex_attribs, glcaps.max_vertex_uniform_components, glcaps.max_fragment_uniform_components, glcaps.max_varying_floats,
		glcaps.max_texture_units, glcaps.max_texture_image_units, glcaps.max_texture_size, glcaps.max_elements_vertices, glcaps.max_elements_indices);
	R_Printf (PRINT_ALL, "...anisotropic filtering: %s (max %.0f)\n", glcaps.max_anisotropy ? "yes" : "no", glcaps.max_anisotropy);
	R_Printf (PRINT_ALL, "...optional: map_buffer_range %s, vertex_array_object %s, draw_elements_base_vertex %s, instanced_arrays %s\n",
		glcaps.map_buffer_range ? "yes" : "no", glcaps.vertex_array_object ? "yes" : "no",
		glcaps.draw_elements_base_vertex ? "yes" : "no", glcaps.instanced_arrays ? "yes" : "no");
	if (glcaps.pbr_ok)
		R_Printf (PRINT_DEVELOPER, "pbr materials: available\n");
	else
		R_Printf (PRINT_DEVELOPER, "pbr materials: not available (%s): drawn with retail shading\n", glcaps.pbr_reason);
}
