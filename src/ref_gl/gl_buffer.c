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
 * gl_buffer.c: static and streamed buffer objects of the shared GL layer (gl_core.h).
 *
 * Stream buffers hand out CPU memory (a shadow block) and send it in one upload per GLB_StreamCommit. With
 * map_buffer_range the upload is a map (INVALIDATE_RANGE | UNSYNCHRONIZED) + memcpy + unmap, else glBufferSubData.
 * Nothing is mapped at allocation time: several allocations before one commit would need several simultaneous maps of
 * one buffer, which GL forbids.
 * A full buffer is orphaned (glBufferData with NULL) and the head resets.
 */
#include "gl_local.h"
#include "gl_core.h"

glbstats_t glb_stats;

typedef struct {
	unsigned id;
	byte    *shadow;
	int      size;
	int      stream;
} bufreg_t;

static bufreg_t *reg;
static int       reg_count, reg_max;
static cvar_t   *r_stream_unsync;

static void Reg_Add (const glbuf_t *b, int stream)
{
	if (reg_count == reg_max)
	{
		reg_max = reg_max ? reg_max * 2 : 64;
		reg = (bufreg_t *) R_Realloc (reg, reg_max * sizeof (bufreg_t), "Reg_Add");
	}
	reg[reg_count].id = b->id;
	reg[reg_count].shadow = b->shadow;
	reg[reg_count].size = b->size;
	reg[reg_count].stream = stream;
	reg_count++;
	glb_stats.buffers++;
	if (stream)
		glb_stats.stream_bytes += b->size;
	else
		glb_stats.static_bytes += b->size;
}

static void Reg_Remove (unsigned id)
{
	int i;

	for (i = 0; i < reg_count; i++)
	{
		if (reg[i].id != id)
			continue;
		glb_stats.buffers--;
		if (reg[i].stream)
			glb_stats.stream_bytes -= reg[i].size;
		else
			glb_stats.static_bytes -= reg[i].size;
		free (reg[i].shadow);
		reg[i] = reg[--reg_count];
		return;
	}
}

void GLB_CreateStatic (glbuf_t *b, GLenum target, const void *data, int size)
{
	memset (b, 0, sizeof (*b));
	if (!glcaps.entry_points)
		return;
	b->target = target;
	b->usage = GLC_STATIC_DRAW;
	b->size = size;
	qglGenBuffers (1, &b->id);
	GLV_BindBuffer (target, b->id);
	qglBufferData (target, size, data, GLC_STATIC_DRAW);
	Reg_Add (b, 0);
}

void GLB_CreateStream (glbuf_t *b, GLenum target, int size)
{
	memset (b, 0, sizeof (*b));
	if (!glcaps.entry_points)
		return;
	b->target = target;
	b->usage = GLC_STREAM_DRAW;
	b->size = size;
	b->shadow = (byte *) R_Malloc (size, "GLB_CreateStream");
	qglGenBuffers (1, &b->id);
	GLV_BindBuffer (target, b->id);
	qglBufferData (target, size, NULL, GLC_STREAM_DRAW);
	Reg_Add (b, 1);
}

void GLB_StreamCommit (glbuf_t *b)
{
	int bytes = b->head - b->committed;
	int use_unsync;

	if (!b->id || bytes <= 0)
		return;
	if (!r_stream_unsync && ri.Cvar_Get)
		r_stream_unsync = ri.Cvar_Get ("r_stream_unsync", "1", 0);
	/* Always prefer unsynchronized map_buffer_range for streaming ring uploads (mode 1):
	 * glBufferSubData on an active multi-MB VBO triggers implicit pipeline stalls or full
	 * buffer ghost-copies on AMD, Intel, and Mesa drivers even for tiny < 6 KB HUD/ragdoll
	 * batches. Mode 2 preserves the legacy NVIDIA < 6 KB hybrid for A/B testing; mode 0
	 * preserves the > 32 KB legacy threshold. */
	{
		int mode = r_stream_unsync ? (int)r_stream_unsync->value : 1;
		if (mode == 2)
			use_unsync = (bytes >= 6144);
		else if (mode == 0)
			use_unsync = (bytes > 32768);
		else
			use_unsync = 1;
	}
	GLV_BindBuffer (b->target, b->id);
	if (glcaps.map_buffer_range && qglMapBufferRange && qglUnmapBuffer && use_unsync)
	{
		void *p = qglMapBufferRange (b->target, b->committed, bytes, GLC_MAP_WRITE_BIT | GLC_MAP_INVALIDATE_RANGE_BIT | GLC_MAP_UNSYNCHRONIZED_BIT);

		if (p)
		{
			memcpy (p, b->shadow + b->committed, bytes);
			if (qglUnmapBuffer (b->target))
			{
				glb_stats.streamed_bytes += bytes;
				b->committed = b->head;
				return;
			}
		}
		// map failed or the store was lost: fall through to the plain upload
	}
	qglBufferSubData (b->target, b->committed, bytes, b->shadow + b->committed);
	glb_stats.streamed_bytes += bytes;
	b->committed = b->head;
}

void *GLB_StreamAlloc (glbuf_t *b, int bytes, int align, int *offset)
{
	int start;

	if (!b->id || bytes > b->size || bytes < 0)
		return NULL;
	if (align < 1)
		align = 1;
	start = (b->head + align - 1) / align * align;
	if (start + bytes > b->size)
	{
		// wrap: send what is pending, then orphan so draws already queued keep the old store
		GLB_StreamCommit (b);
		GLV_BindBuffer (b->target, b->id);
		qglBufferData (b->target, b->size, NULL, GLC_STREAM_DRAW);
		glb_stats.orphans++;
		b->head = b->committed = 0;
		start = 0;
	}
	b->head = start + bytes;	// alignment padding before start is part of the next upload (uninitialised, never read)
	*offset = start;
	return b->shadow + start;
}

void GLB_Free (glbuf_t *b)
{
	if (!b->id)
		return;
	if (GLV_BoundBuffer (b->target) == b->id)
		GLV_BindBuffer (b->target, 0);
	qglDeleteBuffers (1, &b->id);
	Reg_Remove (b->id);
	memset (b, 0, sizeof (*b));
}

void GLB_FreeAll (void)
{
	int i;

	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	for (i = 0; i < reg_count; i++)
	{
		qglDeleteBuffers (1, &reg[i].id);
		free (reg[i].shadow);
	}
	reg_count = 0;
	free (reg);
	reg = NULL;
	reg_max = 0;
	r_stream_unsync = NULL;
	memset (&glb_stats, 0, sizeof (glb_stats));
}

void GLB_ResetFrameStats (void)
{
	glb_stats.streamed_bytes = 0;
	glb_stats.orphans = 0;
}
