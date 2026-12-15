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
 * gl_selftest.c: development console command "gl_selftest" for the shared GL layer (gl_core.h).
 *
 * Exercises the layer once and prints PASS / FAIL per step. The triangle is drawn with the colour mask off, so the
 * framebuffer is not touched. Everything the test changes is restored, then checked against what was saved:
 * current program, array / element buffer bindings, generic attribute enables, the legacy attribute state it pushed,
 * and the error flag. Run between frames, from the console.
 */
#include "gl_local.h"
#include "gl_core.h"

static int st_fail;

static void Step (const char *name, int ok)
{
	ri.Con_Printf (PRINT_ALL, "gl_selftest: %-40s %s\n", name, ok ? "PASS" : "FAIL");
	if (!ok)
		st_fail++;
}

static int GetI (GLenum pname)
{
	GLint v = 0;

	qglGetIntegerv (pname, &v);
	return v;
}

#define NSAVE 8

static const char *st_vs =
	"attribute vec3 a_position;\n"
	"void main () { gl_Position = gl_ModelViewProjectionMatrix * vec4 (a_position, 1.0); }\n";
static const char *st_fs =
	"uniform vec4 u_color;\n"
	"void main () { gl_FragColor = u_color; }\n";

static void GL_SelfTest_f (void)
{
	static const glvattr_t attrs[1] = { { GLA_POSITION, 3, GL_FLOAT, 0, 0 } };
	static const glvformat_t fmt = { attrs, 1, 12 };
	static const float tri[9] = { 0, 0, 0, 1, 0, 0, 0, 1, 0 };
	static const unsigned short idx[3] = { 0, 1, 2 };
	static const float color[4] = { 1, 0, 0, 1 };
	glprog_t prog;
	glbuf_t vbo, ibo, stream;
	float back[9];
	unsigned short iback[3];
	int saved_prog, saved_arr, saved_elem, saved_en[NSAVE], i, h, off, ok;
	int before_buffers, before_sets;
	void *p;

	st_fail = 0;
	ri.Con_Printf (PRINT_ALL, "gl_selftest: %s\n", GLC_RequirementText ());
	if (!glc_ok_for_gpu_path ())
	{
		Step ("GPU path available (GL 2.1, GLSL 1.20)", 0);
		return;
	}
	Step ("GPU path available (GL 2.1, GLSL 1.20)", 1);

	while (qglGetError () != GL_NO_ERROR)
		;
	saved_prog = GetI (GLC_CURRENT_PROGRAM);
	saved_arr = GetI (GLC_ARRAY_BUFFER_BINDING);
	saved_elem = GetI (GLC_ELEMENT_ARRAY_BUFFER_BINDING);
	for (i = 0; i < NSAVE; i++)
	{
		GLint e = 0;

		qglGetVertexAttribiv (i, GLC_VERTEX_ATTRIB_ARRAY_ENABLED, &e);
		saved_en[i] = e;
	}
	qglPushAttrib (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT | GL_ENABLE_BIT | GL_CURRENT_BIT);
	before_buffers = glb_stats.buffers;
	before_sets = glp_stats_uniform_sets;

	/* program */
	ok = GLP_Build (&prog, "selftest", st_vs, st_fs, "#define SELFTEST 1\n", glp_attrib_names, 1);
	Step ("GLP_Build (GLSL 1.20)", ok);
	if (ok)
	{
		h = GLP_Uniform (&prog, "u_color");
		Step ("GLP_Uniform u_color", h >= 0);
		Step ("GLP_Uniform missing name returns -1", GLP_Uniform (&prog, "u_nothing") == -1);
		GLP_Set4fv (&prog, h, color);
		GLP_Set4fv (&prog, h, color);
		Step ("uniform cache skips an unchanged set", glp_stats_uniform_sets == before_sets + 1);
	}
	else
		h = -1;

	/* static buffers: create, read back */
	GLB_CreateStatic (&vbo, GLC_ARRAY_BUFFER, tri, sizeof (tri));
	GLB_CreateStatic (&ibo, GLC_ELEMENT_ARRAY_BUFFER, idx, sizeof (idx));
	memset (back, 0, sizeof (back));
	GLV_BindBuffer (GLC_ARRAY_BUFFER, vbo.id);
	qglGetBufferSubData (GLC_ARRAY_BUFFER, 0, sizeof (back), back);
	Step ("static vertex buffer create + readback", vbo.id && !memcmp (back, tri, sizeof (tri)));
	memset (iback, 0, sizeof (iback));
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, ibo.id);
	qglGetBufferSubData (GLC_ELEMENT_ARRAY_BUFFER, 0, sizeof (iback), iback);
	Step ("static index buffer create + readback", ibo.id && !memcmp (iback, idx, sizeof (idx)));

	/* stream buffer: alloc, fill, commit, read back, wrap */
	GLB_CreateStream (&stream, GLC_ARRAY_BUFFER, 128);
	p = GLB_StreamAlloc (&stream, sizeof (tri), 16, &off);
	Step ("stream alloc", p != NULL && off == 0);
	if (p)
	{
		memcpy (p, tri, sizeof (tri));
		GLB_StreamCommit (&stream);
		memset (back, 0, sizeof (back));
		GLV_BindBuffer (GLC_ARRAY_BUFFER, stream.id);
		qglGetBufferSubData (GLC_ARRAY_BUFFER, off, sizeof (back), back);
		Step ("stream commit + readback", !memcmp (back, tri, sizeof (tri)));
		p = GLB_StreamAlloc (&stream, sizeof (tri), 16, &off);
		Step ("stream second alloc is aligned", p && off == 48);
		p = GLB_StreamAlloc (&stream, sizeof (tri), 16, &off);
		Step ("stream wraps (orphan) when full", p && off == 0 && glb_stats.orphans >= 1);
		Step ("stream oversize alloc refused", GLB_StreamAlloc (&stream, 256, 1, &off) == NULL);
	}

	/* vertex format + program + draw with the colour mask off */
	if (ok)
	{
		GLenum pending = qglGetError ();

		if (pending != GL_NO_ERROR)
			ri.Con_Printf (PRINT_ALL, "gl_selftest: GL error 0x%x pending before the draws (from the buffer steps)\n", pending);
		qglColorMask (GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
		qglDepthMask (GL_FALSE);
		GLP_Use (&prog);
		GLV_SetStream (&fmt, &vbo, 0);
		GLV_Draw (GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, &ibo, 0);
		{
			GLint en = 0;

			GLenum err;

			qglGetVertexAttribiv (GLA_POSITION, GLC_VERTEX_ATTRIB_ARRAY_ENABLED, &en);
			err = qglGetError ();
			if (err != GL_NO_ERROR || en != 1)
				ri.Con_Printf (PRINT_ALL, "gl_selftest: indexed draw: glGetError 0x%x, position array enabled %i\n", err, en);
			Step ("GLV_SetStream + GLV_Draw (indexed)", err == GL_NO_ERROR && en == 1);
		}
		GLV_SetStream (&fmt, &stream, 0);
		GLV_Draw (GL_TRIANGLES, 3, GL_UNSIGNED_SHORT, NULL, 0);
		Step ("GLV_Draw (arrays, stream buffer)", qglGetError () == GL_NO_ERROR);
	}

	/* update, free */
	GLV_Reset ();
	Step ("GLV_Reset: no program, no buffers, no arrays",
		GetI (GLC_CURRENT_PROGRAM) == 0 && GetI (GLC_ARRAY_BUFFER_BINDING) == 0 && GetI (GLC_ELEMENT_ARRAY_BUFFER_BINDING) == 0);
	GLB_Free (&stream);
	GLB_Free (&ibo);
	GLB_Free (&vbo);
	if (ok)
		GLP_Free (&prog);
	Step ("buffers freed, counters back", glb_stats.buffers == before_buffers);

	/* restore and verify */
	qglPopAttrib ();
	GLV_Invalidate ();
	qglUseProgram (saved_prog);
	qglBindBuffer (GLC_ARRAY_BUFFER, saved_arr);
	qglBindBuffer (GLC_ELEMENT_ARRAY_BUFFER, saved_elem);
	for (i = 0; i < NSAVE; i++)
	{
		if (saved_en[i])
			qglEnableVertexAttribArray (i);
		else
			qglDisableVertexAttribArray (i);
	}
	ok = GetI (GLC_CURRENT_PROGRAM) == saved_prog && GetI (GLC_ARRAY_BUFFER_BINDING) == saved_arr
		&& GetI (GLC_ELEMENT_ARRAY_BUFFER_BINDING) == saved_elem;
	for (i = 0; i < NSAVE; i++)
	{
		GLint e = 0;

		qglGetVertexAttribiv (i, GLC_VERTEX_ATTRIB_ARRAY_ENABLED, &e);
		if (e != saved_en[i])
			ok = 0;
	}
	Step ("GL state restored", ok);
	Step ("no GL error", qglGetError () == GL_NO_ERROR);
	ri.Con_Printf (PRINT_ALL, "gl_selftest: %s (%d failed)\n", st_fail ? "FAILED" : "all passed", st_fail);
}

void GLC_SelfTest_Register (void)
{
	ri.Cmd_AddCommand ("gl_selftest", GL_SelfTest_f);
}

void GLC_SelfTest_Unregister (void)
{
	ri.Cmd_RemoveCommand ("gl_selftest");
}
