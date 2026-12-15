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
 * gl_vstate.c: vertex set-up and bound-object cache of the shared GL layer (gl_core.h).
 *
 * Cached: bound array / element buffer, enabled generic attribute arrays and their pointers, current program (in
 * gl_program.c). Not cached, by design: textures (GL_Bind / GL_MBind own them), blend / depth / cull / alpha state.
 * Vertex array objects are detected (glcaps.vertex_array_object) but not used: the diffed attribute cache serves every
 * client with the same calls, and a VAO would also own the element binding which GLV_BindBuffer caches.
 *
 * GLV_SetStream only records what the next draw wants; GLV_Draw applies the difference to what is enabled / bound.
 */
#include "gl_local.h"
#include "gl_core.h"

#define UNKNOWN ((unsigned) -1)

typedef struct {
	unsigned buf;
	int      size;
	GLenum   type;
	int      normalized;
	int      stride;
	size_t   offset;
} attrptr_t;

static unsigned  bound_array = UNKNOWN, bound_element = UNKNOWN;
static int       enabled[GLA_COUNT];		// -1 unknown, 0 off, 1 on
static attrptr_t cur[GLA_COUNT];			// what the GL pointer was last set to (meaningful when enabled)
static attrptr_t want[GLA_COUNT];			// recorded by GLV_SetStream since the last draw
static int       want_on[GLA_COUNT];
static int       cache_known;				// 0 until GLV_Reset / first use has put the enabled[] state in order

void GLV_BindBuffer (GLenum target, unsigned id)
{
	unsigned *slot = target == GLC_ELEMENT_ARRAY_BUFFER ? &bound_element : &bound_array;

	if (target != GLC_ELEMENT_ARRAY_BUFFER && target != GLC_ARRAY_BUFFER)
	{
		qglBindBuffer (target, id);		// e.g. pixel unpack: not cached
		return;
	}
	if (*slot == id)
		return;
	qglBindBuffer (target, id);
	*slot = id;
}

unsigned GLV_BoundBuffer (GLenum target)
{
	return target == GLC_ELEMENT_ARRAY_BUFFER ? bound_element : bound_array;
}

void GLV_SetStream (const glvformat_t *fmt, const glbuf_t *vbo, int base_offset)
{
	int i;

	for (i = 0; i < fmt->num_attrs; i++)
	{
		const glvattr_t *a = &fmt->attrs[i];

		if (a->attrib >= GLA_COUNT || a->attrib >= glcaps.max_vertex_attribs)
			continue;
		want_on[a->attrib] = 1;
		want[a->attrib].buf = vbo->id;
		want[a->attrib].size = a->size;
		want[a->attrib].type = a->type;
		want[a->attrib].normalized = a->normalized;
		want[a->attrib].stride = fmt->stride;
		want[a->attrib].offset = (size_t) base_offset + a->offset;
	}
}

static void Apply_Attribs (void)
{
	int i;

	for (i = 0; i < GLA_COUNT && i < glcaps.max_vertex_attribs; i++)
	{
		if (want_on[i])
		{
			if (enabled[i] != 1)
			{
				qglEnableVertexAttribArray (i);
				enabled[i] = 1;
				memset (&cur[i], 0xff, sizeof (cur[i]));	// pointer unknown after (re-)enable
			}
			if (memcmp (&cur[i], &want[i], sizeof (cur[i])))
			{
				GLV_BindBuffer (GLC_ARRAY_BUFFER, want[i].buf);
				qglVertexAttribPointer (i, want[i].size, want[i].type, (GLboolean) want[i].normalized, want[i].stride, (const void *) want[i].offset);
				cur[i] = want[i];
			}
		}
		else if (enabled[i] != 0)
		{
			qglDisableVertexAttribArray (i);
			enabled[i] = 0;
		}
	}
	memset (want_on, 0, sizeof (want_on));
}

/*
 * Puts the cached array state in order (all generic arrays off, no buffers bound) without touching what GLV_SetStream
 * has recorded for the coming draw (want_on / want) or the current program. GLV_Draw needs exactly this when the cache
 * is unknown: the public GLV_Reset also clears want_on and unbinds the program, which made the first draw after start-up
 * or GLV_Invalidate run with no attribute arrays and no program (found by gl_selftest, indexed draw step).
 */
static void Reset_ArrayState (void)
{
	int i;

	for (i = 0; i < GLA_COUNT && i < glcaps.max_vertex_attribs; i++)
	{
		if (enabled[i] != 0)
			qglDisableVertexAttribArray (i);
		enabled[i] = 0;
	}
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	cache_known = 1;
}

void GLV_Draw (GLenum mode, int count, GLenum index_type, const glbuf_t *ibo, int index_offset)
{
	if (!cache_known)
		Reset_ArrayState ();
	Apply_Attribs ();
	if (ibo)
	{
		GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, ibo->id);
		qglDrawElements (mode, count, index_type, (const void *) (size_t) index_offset);
	}
	else
		qglDrawArrays (mode, index_offset, count);
}

void GLV_Reset (void)
{
	int i;

	for (i = 0; i < GLA_COUNT && i < glcaps.max_vertex_attribs; i++)
	{
		if (enabled[i] != 0)
			qglDisableVertexAttribArray (i);
		enabled[i] = 0;
	}
	memset (want_on, 0, sizeof (want_on));
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	GLP_Use (NULL);
	cache_known = 1;
}

void GLV_Invalidate (void)
{
	int i;

	bound_array = bound_element = UNKNOWN;
	for (i = 0; i < GLA_COUNT; i++)
		enabled[i] = -1;
	memset (want_on, 0, sizeof (want_on));
	cache_known = 0;
	GLP_InvalidateCache ();
}
