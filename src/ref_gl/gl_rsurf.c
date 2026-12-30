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
// GL_RSURF.C: surface-related refresh code
#define R_LOG_AREA	LA_MAP		// this file's prints are in this log area (R_Printf, gl_local.h)
#include <assert.h>

#include "gl_local.h"
#include "gl_core.h"
#include "gl_prof.h"
#include "gl_flashlight.h"
#include "gl_wnorm.h"

static vec3_t	modelorg;		// relative to viewpoint

// the view origin in the space of what is drawn (world: the view origin; a brush entity: in its own axes): the world shader's eye
const float *R_ModelOrg (void)
{
	return modelorg;
}

vec3_t		forward;		// the view direction, set by R_DrawWorld and R_BlendLightmaps
static qboolean	r_bmodel_tinted;
static vec3_t	r_bmodel_tint = { 1.0f, 1.0f, 1.0f };

msurface_t	*r_alpha_surfaces;

#define DYNAMIC_LIGHT_WIDTH  128
#define DYNAMIC_LIGHT_HEIGHT 128

#define LIGHTMAP_BYTES 4

#define	STOCK_MAX_LIGHTMAPS	128

static int	lm_block_w = 128;
static int	lm_block_h = 128;

int		c_visible_lightmaps;
int		c_visible_textures;

typedef struct
{
	int			internal_format;
	int			current_lightmap_texture;

	msurface_t	**lightmap_surfaces;
	int			lightmap_surfaces_cap;

	int			*allocated;
	int			allocated_cap;

	// the lightmap texture data needs to be kept in
	// main memory so texsubimage can update properly
	byte		*lightmap_buffer;
	int			lightmap_buffer_cap;

	GLuint		*texnums;
	int			texnums_cap;

	byte		**cpu_pages;
	int			cpu_pages_cap;
	int			cpu_pages_w, cpu_pages_h;

	byte		*page_evicted;
	int			page_evicted_cap;
	int			evicted_count;
	qboolean	finelm_active;
} gllightmapstate_t;

static gllightmapstate_t gl_lms;
static byte	*r_merged_bmodels;
static int	r_merged_bmodels_cap;
static int	r_merged_bmodels_count;
static byte	*r_markleaves_fatvis;
static int	r_markleaves_fatvis_cap;
static unsigned	*lm_scratch;
static int		lm_scratch_cap;

static unsigned *LM_Scratch (int luxels)
{
	if (luxels > lm_scratch_cap)
	{
		lm_scratch = (unsigned *)R_Realloc (lm_scratch, (size_t)luxels * sizeof(unsigned), "LM_Scratch");
		lm_scratch_cap = luxels;
	}
	return lm_scratch;
}

int LM_BlockWidth (void)
{
	return lm_block_w;
}

int LM_BlockHeight (void)
{
	return lm_block_h;
}

static void LM_EnsurePageCapacity (int needed_pages)
{
	if (needed_pages > gl_lms.lightmap_surfaces_cap)
	{
		int			newcap = gl_lms.lightmap_surfaces_cap ? gl_lms.lightmap_surfaces_cap : 128;
		msurface_t	**p;

		while (newcap < needed_pages)
			newcap *= 2;
		p = (msurface_t **)realloc (gl_lms.lightmap_surfaces, (size_t)newcap * sizeof(msurface_t *));
		if (!p)
			ri.Sys_Error (ERR_FATAL, "LM_EnsurePageCapacity: out of memory");
		memset (p + gl_lms.lightmap_surfaces_cap, 0, (size_t)(newcap - gl_lms.lightmap_surfaces_cap) * sizeof(msurface_t *));
		gl_lms.lightmap_surfaces = p;
		gl_lms.lightmap_surfaces_cap = newcap;
	}
	if (needed_pages > gl_lms.texnums_cap)
	{
		int		newcap = gl_lms.texnums_cap ? gl_lms.texnums_cap : 128;
		GLuint	*t;

		while (newcap < needed_pages)
			newcap *= 2;
		t = (GLuint *)realloc (gl_lms.texnums, (size_t)newcap * sizeof(GLuint));
		if (!t)
			ri.Sys_Error (ERR_FATAL, "LM_EnsurePageCapacity: out of memory");
		memset (t + gl_lms.texnums_cap, 0, (size_t)(newcap - gl_lms.texnums_cap) * sizeof(GLuint));
		gl_lms.texnums = t;
		gl_lms.texnums_cap = newcap;
	}
	if (needed_pages > gl_lms.cpu_pages_cap)
	{
		int		newcap = gl_lms.cpu_pages_cap ? gl_lms.cpu_pages_cap : 128;
		byte	**cp;

		while (newcap < needed_pages)
			newcap *= 2;
		cp = (byte **)realloc (gl_lms.cpu_pages, (size_t)newcap * sizeof(byte *));
		if (!cp)
			ri.Sys_Error (ERR_FATAL, "LM_EnsurePageCapacity: out of memory");
		memset (cp + gl_lms.cpu_pages_cap, 0, (size_t)(newcap - gl_lms.cpu_pages_cap) * sizeof(byte *));
		gl_lms.cpu_pages = cp;
		gl_lms.cpu_pages_cap = newcap;
	}
	if (needed_pages > gl_lms.page_evicted_cap)
	{
		int		newcap = gl_lms.page_evicted_cap ? gl_lms.page_evicted_cap : 128;
		byte	*ev;

		while (newcap < needed_pages)
			newcap *= 2;
		ev = (byte *)realloc (gl_lms.page_evicted, (size_t)newcap * sizeof(byte));
		if (!ev)
			ri.Sys_Error (ERR_FATAL, "LM_EnsurePageCapacity: out of memory");
		memset (ev + gl_lms.page_evicted_cap, 0, (size_t)(newcap - gl_lms.page_evicted_cap) * sizeof(byte));
		gl_lms.page_evicted = ev;
		gl_lms.page_evicted_cap = newcap;
	}
}

lightstyle_t *GL_NeutralStyles (void);

void LM_FreeCPUStaging (void)
{
	int	i;

	if (!gl_lms.cpu_pages)
		return;
	for (i = 0; i < gl_lms.cpu_pages_cap; i++)
	{
		if (gl_lms.cpu_pages[i])
		{
			free (gl_lms.cpu_pages[i]);
			gl_lms.cpu_pages[i] = NULL;
		}
	}
	gl_lms.cpu_pages_w = 0;
	gl_lms.cpu_pages_h = 0;
}

const byte *LM_GetPageCPU (int page)
{
	if (page <= 0 || !gl_lms.cpu_pages || page >= gl_lms.cpu_pages_cap)
		return NULL;
	if (gl_lms.cpu_pages_w != lm_block_w || gl_lms.cpu_pages_h != lm_block_h)
		return NULL;
	return gl_lms.cpu_pages[page];
}

void LM_UpdatePageCPURect (int page, int x, int y, int w, int h, const byte *bgra)
{
	byte	*dst;
	int		row;

	if (!bgra || page <= 0 || !gl_lms.cpu_pages || page >= gl_lms.cpu_pages_cap)
		return;
	if (gl_lms.cpu_pages_w != lm_block_w || gl_lms.cpu_pages_h != lm_block_h)
		return;
	dst = gl_lms.cpu_pages[page];
	if (!dst || x < 0 || y < 0 || w <= 0 || h <= 0 || x + w > lm_block_w || y + h > lm_block_h)
		return;
	for (row = 0; row < h; row++)
		memcpy (dst + ((size_t)(y + row) * lm_block_w + x) * LIGHTMAP_BYTES,
			bgra + (size_t)row * w * LIGHTMAP_BYTES, (size_t)w * LIGHTMAP_BYTES);
}

void LM_UploadPageSubRect (int page, int x, int y, int w, int h, const byte *bgra)
{
	if (!bgra || page <= 0)
		return;
	LM_UpdatePageCPURect (page, x, y, w, h, bgra);
	if (gl_lms.page_evicted && page < gl_lms.page_evicted_cap && gl_lms.page_evicted[page])
		return;
	GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (page));
	qglTexSubImage2D (GL_TEXTURE_2D, 0, x, y, w, h, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, bgra);
}

static void LM_RestorePage_ (int page)
{
	byte			*buf;
	qboolean		temp_buf = false;
	size_t			bytes = (size_t)lm_block_w * lm_block_h * LIGHTMAP_BYTES;
	int				i, saved_tmu = gl_state.currenttmu;
	lightstyle_t	*saved_styles = r_newrefdef.lightstyles;

	if (page <= 0 || page >= gl_lms.current_lightmap_texture)
		return;
	if (gl_lms.page_evicted && page < gl_lms.page_evicted_cap && gl_lms.page_evicted[page])
	{
		gl_lms.page_evicted[page] = 0;
		if (gl_lms.evicted_count > 0)
			gl_lms.evicted_count--;
	}
	LM_EnsurePageCapacity (page + 1);
	if (!gl_lms.texnums[page])
		qglGenTextures (1, &gl_lms.texnums[page]);

	if (gl_lms.lightmap_buffer && (size_t)gl_lms.lightmap_buffer_cap >= bytes)
	{
		buf = gl_lms.lightmap_buffer;
		memset (buf, 0, bytes);
	}
	else
	{
		buf = (byte *)R_Calloc (bytes, 1, "LM_RestorePage");
		temp_buf = true;
	}

	if (!r_newrefdef.lightstyles)
		r_newrefdef.lightstyles = GL_NeutralStyles ();

	if (r_worldmodel && r_worldmodel->surfaces)
	{
		for (i = 0; i < r_worldmodel->numsurfaces; i++)
		{
			msurface_t	*s = &r_worldmodel->surfaces[i];
			int			saved_dl;
			byte		*dst;

			if (s->lightmaptexturenum != page || (s->flags & (SURF_DRAWSKY | SURF_DRAWTURB)))
				continue;
			saved_dl = s->dlightframe;
			if (saved_dl == r_framecount)
				s->dlightframe = 0;
			dst = buf + ((size_t)s->light_t * lm_block_w + s->light_s) * LIGHTMAP_BYTES;
			R_BuildLightMap (s, dst, lm_block_w * LIGHTMAP_BYTES);
			s->dlightframe = saved_dl;
			R_SetCacheState (s);
		}
	}
	r_newrefdef.lightstyles = saved_styles;

	qglBindTexture (GL_TEXTURE_2D, gl_lms.texnums[page]);
	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexImage2D (GL_TEXTURE_2D, 0, gl_lms.internal_format, lm_block_w, lm_block_h, 0, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, buf);
	if (saved_tmu >= 0 && saved_tmu < 2)
		gl_state.currenttextures[saved_tmu] = -1;

	if (temp_buf)
		free (buf);
}

void LM_Evict2DPage (int page)
{
	GLuint	tex;

	if (page <= 0 || page >= gl_lms.current_lightmap_texture)
		return;
	LM_EnsurePageCapacity (page + 1);
	if (gl_lms.page_evicted[page])
		return;
	tex = gl_lms.texnums[page];
	if (tex)
	{
		if (gl_state.currenttextures[0] == (int)tex)
			gl_state.currenttextures[0] = -1;
		if (gl_state.currenttextures[1] == (int)tex)
			gl_state.currenttextures[1] = -1;
		qglDeleteTextures (1, &gl_lms.texnums[page]);
		gl_lms.texnums[page] = 0;
	}
	gl_lms.page_evicted[page] = 1;
	gl_lms.evicted_count++;
}

void LM_RestoreAllEvictedPages (void)
{
	int	page;

	if (gl_lms.evicted_count <= 0 || !gl_lms.page_evicted)
		return;
	for (page = 1; page < gl_lms.current_lightmap_texture && page < gl_lms.page_evicted_cap; page++)
	{
		if (gl_lms.page_evicted[page])
			LM_RestorePage_ (page);
	}
}

GLuint LM_TexNum (int page)
{
	if (page < 0)
		return 0;
	LM_EnsurePageCapacity (page + 1);
	if (page > 0 && gl_lms.evicted_count > 0 && gl_lms.page_evicted && page < gl_lms.page_evicted_cap && gl_lms.page_evicted[page])
		LM_RestorePage_ (page);
	if (!gl_lms.texnums[page])
		qglGenTextures (1, &gl_lms.texnums[page]);
	return gl_lms.texnums[page];
}


static msurface_t	**r_showtris_surfs;
static int			r_showtris_count;
static int			r_showtris_cap;

static void		LM_InitBlock( void );
static void		LM_UploadBlock( qboolean dynamic );
static qboolean	LM_AllocBlock (int w, int h, int *x, int *y);

void LM_Shutdown (void)
{
	int	i;

	if (gl_lms.texnums)
	{
		for (i = 0; i < gl_lms.texnums_cap; i++)
		{
			if (gl_lms.texnums[i])
			{
				qglDeleteTextures (1, &gl_lms.texnums[i]);
				gl_lms.texnums[i] = 0;
			}
		}
		free (gl_lms.texnums);
		gl_lms.texnums = NULL;
		gl_lms.texnums_cap = 0;
	}
	LM_FreeCPUStaging ();
	free (gl_lms.cpu_pages);
	gl_lms.cpu_pages = NULL;
	gl_lms.cpu_pages_cap = 0;
	free (gl_lms.page_evicted);
	gl_lms.page_evicted = NULL;
	gl_lms.page_evicted_cap = 0;
	gl_lms.evicted_count = 0;
	free (gl_lms.lightmap_surfaces);
	gl_lms.lightmap_surfaces = NULL;
	gl_lms.lightmap_surfaces_cap = 0;
	free (gl_lms.allocated);
	gl_lms.allocated = NULL;
	gl_lms.allocated_cap = 0;
	free (lm_scratch);
	lm_scratch = NULL;
	lm_scratch_cap = 0;
	free (gl_lms.lightmap_buffer);
	gl_lms.lightmap_buffer = NULL;
	gl_lms.lightmap_buffer_cap = 0;
	gl_lms.current_lightmap_texture = 0;
	gl_state.lightmap_textures = 0;
	free (r_merged_bmodels);
	r_merged_bmodels = NULL;
	r_merged_bmodels_cap = 0;
	r_merged_bmodels_count = 0;
	free (r_markleaves_fatvis);
	r_markleaves_fatvis = NULL;
	r_markleaves_fatvis_cap = 0;
	free (r_showtris_surfs);
	r_showtris_surfs = NULL;
	r_showtris_count = 0;
	r_showtris_cap = 0;

	REFL_Shutdown ();
}
/*
=============================================================

	BRUSH MODELS

=============================================================
*/

// lightmapped drawing with both texture units; the image is the surface's texture (animated for the world)
static void GL_RenderLightmappedPoly( msurface_t *surf );
static void GL_RenderLightmappedPoly_( msurface_t *surf, image_t *image );

static void LM_InitBlock( void );
static void LM_UploadBlock( qboolean dynamic );
static qboolean LM_AllocBlock (int w, int h, int *x, int *y);

/*
===============
R_TextureAnimation

Returns the proper texture for a given time and base texture
===============
*/
image_t *R_TextureAnimation (mtexinfo_t *tex)
{
	int		c;

	if (!tex->next)
		return tex->image;

	c = (currententity ? currententity->frame : (int)(r_newrefdef.time * 2)) % tex->numframes;
	while (c)
	{
		tex = tex->next;
		c--;
	}

	return tex->image;
}

#if 0
/*
=================
WaterWarpPolyVerts

Mangles the x and y coordinates in a copy of the poly
so that any drawing routine can be water warped
=================
*/
glpoly_t *WaterWarpPolyVerts (glpoly_t *p)
{
	int		i;
	float	*v, *nv;
	static byte	buffer[1024];
	glpoly_t *out;

	out = (glpoly_t *)buffer;

	out->numverts = p->numverts;
	v = p->verts[0];
	nv = out->verts[0];
	for (i=0 ; i<p->numverts ; i++, v+= VERTEXSIZE, nv+=VERTEXSIZE)
	{
		nv[0] = v[0] + 4*sin(v[1]*0.05+r_newrefdef.time)*sin(v[2]*0.05+r_newrefdef.time);
		nv[1] = v[1] + 4*sin(v[0]*0.05+r_newrefdef.time)*sin(v[2]*0.05+r_newrefdef.time);

		nv[2] = v[2];
		nv[3] = v[3];
		nv[4] = v[4];
		nv[5] = v[5];
		nv[6] = v[6];
	}

	return out;
}

/*
================
DrawGLWaterPoly

Warp the vertex coordinates
================
*/
void DrawGLWaterPoly (glpoly_t *p)
{
	int		i;
	float	*v;

	p = WaterWarpPolyVerts (p);
	qglBegin (GL_TRIANGLE_FAN);
	v = p->verts[0];
	for (i=0 ; i<p->numverts ; i++, v+= VERTEXSIZE)
	{
		qglTexCoord2f (v[3], v[4]);
		qglVertex3fv (v);
	}
	qglEnd ();
}
void DrawGLWaterPolyLightmap (glpoly_t *p)
{
	int		i;
	float	*v;

	p = WaterWarpPolyVerts (p);
	qglBegin (GL_TRIANGLE_FAN);
	v = p->verts[0];
	for (i=0 ; i<p->numverts ; i++, v+= VERTEXSIZE)
	{
		qglTexCoord2f (v[5], v[6]);
		qglVertex3fv (v);
	}
	qglEnd ();
}
#endif

/*
================
DrawGLPoly
================
*/
void DrawGLPoly (glpoly_t *p)
{
	int		i;
	float	*v;

	qglBegin (GL_POLYGON);
	v = p->verts[0];
	for (i=0 ; i<p->numverts ; i++, v+= VERTEXSIZE)
	{
		qglTexCoord2f (v[3], v[4]);
		qglVertex3fv (v);
	}
	qglEnd ();
}

//============
//PGM
/*
================
DrawGLFlowingPoly -- version of DrawGLPoly that handles scrolling texture
================
*/
void DrawGLFlowingPoly (msurface_t *fa)
{
	int		i;
	float	*v;
	glpoly_t *p;
	float	scroll;

	p = fa->polys;

	scroll = -64 * ( (r_newrefdef.time / 40.0) - (int)(r_newrefdef.time / 40.0) );
	if(scroll == 0.0)
		scroll = -64.0;

	qglBegin (GL_POLYGON);
	v = p->verts[0];
	for (i=0 ; i<p->numverts ; i++, v+= VERTEXSIZE)
	{
		qglTexCoord2f ((v[3] + scroll), v[4]);
		qglVertex3fv (v);
	}
	qglEnd ();
}
//PGM
//============

/*
** R_DrawTriangleOutlines
*/
static void R_AddShowTrisSurface (msurface_t *surf)
{
	if (!gl_showtris->value || !surf->polys)
		return;
	if (r_showtris_count == r_showtris_cap)
	{
		r_showtris_cap = r_showtris_cap ? r_showtris_cap * 2 : 1024;
		r_showtris_surfs = (msurface_t **)R_Realloc (r_showtris_surfs, (size_t)r_showtris_cap * sizeof (*r_showtris_surfs), "R_ShowTris");
	}
	r_showtris_surfs[r_showtris_count++] = surf;
}

static void R_DrawSurfaceOutlines (const msurface_t *surf)
{
	int			vertnum;
	glpoly_t	*poly;

	for (poly = surf->polys; poly; poly = poly->chain)
	{
		// each triangle of the fan as a closed line loop
		for (vertnum = 2; vertnum < poly->numverts; vertnum++)
		{
			qglBegin (GL_LINE_STRIP);
			qglVertex3fv (poly->verts[0]);
			qglVertex3fv (poly->verts[vertnum - 1]);
			qglVertex3fv (poly->verts[vertnum]);
			qglVertex3fv (poly->verts[0]);
			qglEnd ();
		}
	}
}

void R_DrawTriangleOutlines (void)
{
	int			page, i;
	msurface_t	*surf;

	if (!gl_showtris->value)
		return;

	GLP_Use (NULL);
	GL_EnableMultitexture (false);
	qglDisable (GL_TEXTURE_2D);
	qglDisable (GL_DEPTH_TEST);
	qglColor4f (1, 1, 1, 1);

	for (page = 0; page < gl_lms.lightmap_surfaces_cap; page++)
	{
		for (surf = gl_lms.lightmap_surfaces[page]; surf; surf = surf->lightmapchain)
			R_DrawSurfaceOutlines (surf);
	}
	for (i = 0; i < r_showtris_count; i++)
		R_DrawSurfaceOutlines (r_showtris_surfs[i]);

	qglEnable (GL_DEPTH_TEST);
	qglEnable (GL_TEXTURE_2D);
}

/*
** DrawGLPolyChain
**
** Draws the surface's polygons with their lightmap coordinates only,
** shifted by the given offsets.
*/
void DrawGLPolyChain( msurface_t *surf, float soffset, float toffset )
{
	glpoly_t	*poly;
	float		*vert;
	int			vertnum;

	for (poly = surf->polys; poly; poly = poly->chain)
	{
		qglBegin (GL_POLYGON);
		for (vertnum = 0, vert = poly->verts[0]; vertnum < poly->numverts; vertnum++, vert += VERTEXSIZE)
		{
			qglTexCoord2f (vert[5] - soffset, vert[6] - toffset);
			qglVertex3fv (vert);
		}
		qglEnd ();
	}
}

/*
** R_BlendLightMaps
**
** This routine takes all the given light mapped surfaces in the world and
** blends them into the framebuffer.
*/
// lightmap offset of a surface packed into the dynamic page, in texture coordinates
#define DLIGHT_SOFS(surf)	(((surf)->light_s - (surf)->dlight_s) * (1.0f / (float)lm_block_w))
#define DLIGHT_TOFS(surf)	(((surf)->light_t - (surf)->dlight_t) * (1.0f / (float)lm_block_h))

void R_BlendLightmaps (void)
{
	int			page, lm_width, lm_height;
	msurface_t	*surf, *pending, *first_pending;
	byte		*dest;

	// nothing to blend at full brightness or without light data
	if (r_fullbright->value)
		return;
	if (!r_worldmodel->lightdata)
		return;

	AngleVectors (r_newrefdef.viewangles, forward, NULL, NULL);

	// the lightmaps do not write depth
	qglDepthMask (0);

	// unless only the lightmaps are shown, choose how they combine with the texture
	if (!gl_lightmap->value)
	{
		qglEnable (GL_BLEND);

		if (gl_saturatelighting->value)
			qglBlendFunc (GL_ONE, GL_ONE);
		else
		{
			switch (gl_monolightmap->string[0] == '0' ? 'L' : toupper (gl_monolightmap->string[0]))
			{
			case 'I':
			case 'L':
				qglBlendFunc (GL_ZERO, GL_SRC_COLOR);
				break;
			default:
				qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
				break;
			}
		}
	}

	if (currentmodel == r_worldmodel)
		c_visible_lightmaps = 0;

	// static lightmap pages
	for (page = 1; page < gl_lms.lightmap_surfaces_cap; page++)
	{
		if (!gl_lms.lightmap_surfaces[page])
			continue;
		if (currentmodel == r_worldmodel)
			c_visible_lightmaps++;
		GL_Bind (LM_TexNum (page));

		for (surf = gl_lms.lightmap_surfaces[page]; surf; surf = surf->lightmapchain)
			if (surf->polys)
				DrawGLPolyChain (surf, 0, 0);
	}

	// dynamic lightmaps: packed into page 0, uploaded and drawn whenever the page fills up
	if (gl_dynamic->value)
	{
		LM_InitBlock ();
		GL_Bind (LM_TexNum (0));

		if (currentmodel == r_worldmodel)
			c_visible_lightmaps++;

		first_pending = gl_lms.lightmap_surfaces[0];

		for (surf = gl_lms.lightmap_surfaces[0]; surf; surf = surf->lightmapchain)
		{
			lm_width = (surf->extents[0] >> 4) + 1;
			lm_height = (surf->extents[1] >> 4) + 1;

			if (!LM_AllocBlock (lm_width, lm_height, &surf->dlight_s, &surf->dlight_t))
			{
				// the page is full: draw what it holds, then start it again
				LM_UploadBlock (true);

				for (pending = first_pending; pending != surf; pending = pending->lightmapchain)
					if (pending->polys)
						DrawGLPolyChain (pending, DLIGHT_SOFS (pending), DLIGHT_TOFS (pending));

				first_pending = surf;
				LM_InitBlock ();

				if (!LM_AllocBlock (lm_width, lm_height, &surf->dlight_s, &surf->dlight_t))
				{
					ri.Sys_Error (ERR_DROP, "Consecutive calls to LM_AllocBlock(%d,%d) failed (dynamic)\n", lm_width, lm_height);
					return;
				}
			}

			dest = gl_lms.lightmap_buffer;
			dest += (surf->dlight_t * lm_block_w + surf->dlight_s) * LIGHTMAP_BYTES;
			R_BuildLightMap (surf, dest, lm_block_w * LIGHTMAP_BYTES);
		}

		// the surfaces still waiting in the page
		if (first_pending)
			LM_UploadBlock (true);

		for (surf = first_pending; surf; surf = surf->lightmapchain)
			if (surf->polys)
				DrawGLPolyChain (surf, DLIGHT_SOFS (surf), DLIGHT_TOFS (surf));
	}

	qglDisable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglDepthMask (1);
}

/*
================
R_RenderBrushPoly
================
*/
// the first style slot whose value changed since the lightmap was built, or the end of the styles
static int R_ChangedStyleSlot (const msurface_t *surf)
{
	int		slot;

	for (slot = 0; slot < MAXLIGHTMAPS && surf->styles[slot] != 255; slot++)
		if (r_newrefdef.lightstyles[surf->styles[slot]].white != surf->cached_light[slot])
			break;
	return slot;
}

// the style at a slot; past the last slot counts as the end of the styles
static int R_StyleAt (const msurface_t *surf, int slot)
{
	return slot < MAXLIGHTMAPS ? surf->styles[slot] : 255;
}

static int GL_UpdateSurfaceLightmap (msurface_t *surf, qboolean count_prof, qboolean *out_dynamic);

qboolean R_SurfaceIsLit (const msurface_t *surf)
{
	if ((surf->texinfo->flags & SURF_NOLIGHTMAP) || (surf->flags & SURF_UNLIT))
		return false;
	return true;
}

void R_RenderBrushPoly (msurface_t *surf)
{
	int				slot, style;
	image_t			*image;
	const rm_wmat_t	*mat = surf->texinfo->wmat;
	qboolean		is_dynamic = false, had_dlights = false;
	float			inv_intensity = gl_state.inverse_intensity;

	c_brush_polys++;

	image = R_TextureAnimation (surf->texinfo);
	if (image->rc_evicted_2d)
		GL_RestoreEvictedWall_ (image);

	if (surf->flags & SURF_DRAWTURB)
	{
		qboolean fl_sh = false;
		float tint[4];
		const entity_t *went = (currentmodel != r_worldmodel) ? currententity : NULL;

		// warped: no lightmap, tinted by the texture's lighting colour if it has one
		if (mat->differs & RMW_D_RGB)
		{
			tint[0] = inv_intensity * mat->rgb[0];
			tint[1] = inv_intensity * mat->rgb[1];
			tint[2] = inv_intensity * mat->rgb[2];
			tint[3] = 1.0f;
		}
		else
		{
			tint[0] = tint[1] = tint[2] = inv_intensity;
			tint[3] = 1.0f;
		}
		if (r_bmodel_tinted)
		{
			tint[0] *= r_bmodel_tint[0];
			tint[1] *= r_bmodel_tint[1];
			tint[2] *= r_bmodel_tint[2];
		}

		if (!mat->normal_image && !(surf->flags & SURF_CLAMP_T)
			&& R_WaterBatchAdd (surf, image, tint, false, went))
		{
			if (went)
				R_WaterBatchFlush ();
			return;
		}

		R_WaterBatchFlush ();
		GL_Bind (image->texnum);
		GL_TexEnv (GL_MODULATE);
		qglColor4f (tint[0], tint[1], tint[2], 1.0F);
		PROF_COUNT (PROFC_WORLD_TRIS, R_WaterSurfTris (surf));
		if (mat->normal_image && WN_DrawWater (surf, image, tint, false, went))
		{
			GL_TexEnv (GL_REPLACE);
			if (r_bmodel_tinted)
				qglColor4f (1, 1, 1, 1);
			return;
		}
		if (!gl_lightmap->value && !r_fullbright->value && !gl_saturatelighting->value && FL_ActiveCount () > 0)
			fl_sh = FL_BeginSurfShader (0, 0.0f, 0, 1.0f, tint, went);
		EmitWaterPolys (surf);
		if (fl_sh)
			FL_EndSurfShader ();
		GL_TexEnv (GL_REPLACE);
		if (r_bmodel_tinted)
			qglColor4f (1, 1, 1, 1);
		return;
	}

	GL_Bind (image->texnum);

	if (r_bmodel_tinted)
	{
		GL_TexEnv (GL_MODULATE);
		qglColor3fv (r_bmodel_tint);
	}
	else
		GL_TexEnv (GL_REPLACE);

	{
		glpoly_t *tp;
		int tris = 0;
		for (tp = surf->polys; tp; tp = tp->chain)
			if (tp->numverts >= 3) tris += tp->numverts - 2;
		PROF_COUNT (PROFC_WORLD_TRIS, tris);
	}

	if (gl_reflections->value && mat->refl_fake)
	{
		qglEnable (GL_BLEND);
		qglBlendFunc (GL_ONE, GL_SRC_COLOR);
		DrawGLPoly (surf->polys);
		qglDisable (GL_BLEND);
	}
	else
		DrawGLPoly (surf->polys);

	if (r_bmodel_tinted)
	{
		GL_TexEnv (GL_REPLACE);
		qglColor3f (1, 1, 1);
	}

	// a face without a lightmap (a brush model's sky face) is its texture alone: it goes on no lightmap chain
	if (!R_SurfaceIsLit (surf))
		return;

	// does the lightmap need work?
	slot = R_ChangedStyleSlot (surf);

	if (surf->flags & SURF_RECACHE)
	{
		surf->flags &= ~SURF_RECACHE;
		if (surf->dlightframe == r_framecount)
		{
			had_dlights = true;
			surf->dlightframe = 0;
		}
		is_dynamic = true;
	}
	else if ((R_StyleAt (surf, slot) != 255 || surf->dlightframe == r_framecount) && gl_dynamic->value
		&& R_SurfaceIsLit (surf))
		is_dynamic = true;

	if (!is_dynamic)
	{
		surf->lightmapchain = gl_lms.lightmap_surfaces[surf->lightmaptexturenum];
		gl_lms.lightmap_surfaces[surf->lightmaptexturenum] = surf;
		return;
	}

	style = R_StyleAt (surf, slot);
	if ((style >= 32 || style == 0) && surf->dlightframe != r_framecount)
	{
		// a switched or constant style: rebuild the surface's part of its own page
		int			lm_width, lm_height;
		unsigned	*block;

		lm_width = (surf->extents[0] >> 4) + 1;
		lm_height = (surf->extents[1] >> 4) + 1;
		block = LM_Scratch (lm_width * lm_height);

		R_BuildLightMap (surf, (void *)block, lm_width * 4);
		R_SetCacheState (surf);

		GL_Bind (LM_TexNum (surf->lightmaptexturenum));
		qglTexSubImage2D (GL_TEXTURE_2D, 0, surf->light_s, surf->light_t, lm_width, lm_height, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, block);

		if (!had_dlights)
		{
			surf->lightmapchain = gl_lms.lightmap_surfaces[surf->lightmaptexturenum];
			gl_lms.lightmap_surfaces[surf->lightmaptexturenum] = surf;
			return;
		}
	}

	// the dynamic page: its dynamic lights (and animated styles) are applied by R_BlendLightmaps
	if (had_dlights)
		surf->dlightframe = r_framecount;
	surf->lightmapchain = gl_lms.lightmap_surfaces[0];
	gl_lms.lightmap_surfaces[0] = surf;
}


/*
================
R_RotateForBrushEntity

R_RotateForEntity turns pitch and roll the other way round for brush models.
================
*/
void R_RotateForBrushEntity (entity_t *ent)
{
	ent->angles[0] = -ent->angles[0];
	ent->angles[2] = -ent->angles[2];
	R_RotateForEntity (ent);
	ent->angles[0] = -ent->angles[0];
	ent->angles[2] = -ent->angles[2];
}

// the axes of a brush entity's own space (AngleVectors of its angles), kept for the frame
static struct
{
	const entity_t	*ent;
	int				framecount;
	qboolean		rotated;
	vec3_t			fwd, right, up;
} brush_basis;

static void R_BrushBasis (const entity_t *ent)
{
	if (brush_basis.ent == ent && brush_basis.framecount == r_framecount)
		return;
	brush_basis.ent = ent;
	brush_basis.framecount = r_framecount;
	brush_basis.rotated = ent->angles[0] || ent->angles[1] || ent->angles[2];
	if (brush_basis.rotated)
	{
		vec3_t	angles;

		VectorCopy (ent->angles, angles);
		AngleVectors (angles, brush_basis.fwd, brush_basis.right, brush_basis.up);
	}
}

/*
================
R_BrushEntitySpace

A world point in the space of brush entity ent: the inverse of the transform R_RotateForBrushEntity draws it
with (relative to its origin and turned back by its angles, so (d.fwd, -d.right, d.up) for the offset d). The
view origin for its BSP walk, its translucent faces and the dynamic lights all use this one transform.
================
*/
void R_BrushEntitySpace (const entity_t *ent, const vec3_t point, vec3_t out)
{
	vec3_t	offset;

	R_BrushBasis (ent);
	VectorSubtract (point, ent->origin, offset);
	if (!brush_basis.rotated)
	{
		VectorCopy (offset, out);
		return;
	}
	out[0] = DotProduct (offset, brush_basis.fwd);
	out[1] = -DotProduct (offset, brush_basis.right);
	out[2] = DotProduct (offset, brush_basis.up);
}

// the world point of a point in the space of brush entity ent (the inverse of R_BrushEntitySpace)
static void R_BrushEntityToWorld (const entity_t *ent, const vec3_t point, vec3_t out)
{
	vec3_t	local, origin;

	R_BrushBasis (ent);
	VectorCopy (point, local);
	VectorCopy (ent->origin, origin);
	if (!brush_basis.rotated)
	{
		VectorAdd (local, origin, out);
		return;
	}
	VectorMA (origin, local[0], brush_basis.fwd, out);
	VectorMA (out, -local[1], brush_basis.right, out);
	VectorMA (out, local[2], brush_basis.up, out);
}

/*
================
R_DrawAlphaSurfaces

Draw water surfaces and windows, and the translucent entities between them.
The BSP tree is waled front to back, so unwinding the chain
of alpha_surfaces will draw back to front, giving proper ordering.

The faces of brush entities are moved into that order first (R_SortAlphaSurfaces) and drawn with their entity's matrix.
An entity of the translucent list (R_DrawEntitiesOnList, far to near) is drawn before the first face that is
between it and the eye, so what is behind a window is drawn before the window; the entities no face hides come last.
================
*/
#ifndef GL_COMBINE
#define GL_COMBINE			0x8570
#endif
#ifndef GL_COMBINE_RGB
#define GL_COMBINE_RGB		0x8571
#endif
#ifndef GL_COMBINE_ALPHA
#define GL_COMBINE_ALPHA	0x8572
#endif
#ifndef GL_SOURCE0_RGB
#define GL_SOURCE0_RGB		0x8580
#endif
#ifndef GL_SOURCE1_RGB
#define GL_SOURCE1_RGB		0x8581
#endif
#ifndef GL_SOURCE0_ALPHA
#define GL_SOURCE0_ALPHA	0x8588
#endif
#ifndef GL_OPERAND0_RGB
#define GL_OPERAND0_RGB		0x8590
#endif
#ifndef GL_OPERAND1_RGB
#define GL_OPERAND1_RGB		0x8591
#endif
#ifndef GL_OPERAND0_ALPHA
#define GL_OPERAND0_ALPHA	0x8598
#endif
#ifndef GL_PREVIOUS
#define GL_PREVIOUS			0x8578
#endif

static void GL_DrawMultitexturedPolys (msurface_t *surf, image_t *image, int lm_page);
static void R_DrawAlphaSurface (msurface_t *surf, float intensity);

// the alpha test of a masked surface: GL_GEQUAL at the cutoff a texture's .props gives, else GL_GREATER at the default for
// its texture (0.6, or 0.03 with a transparent border); off again, with the engine's default test (GL_GREATER 0.666)
static void R_AlphaTestOn (const rm_wmat_t *mat)
{
	qglEnable (GL_ALPHA_TEST);
	qglAlphaFunc ((mat->differs & RMW_D_ALPHA) ? GL_GEQUAL : GL_GREATER, mat->alpha_value);
}

static void R_AlphaTestOff (void)
{
	qglDisable (GL_ALPHA_TEST);
	qglAlphaFunc (GL_GREATER, 0.60f);
}

static entity_t	*alpha_space;		// the brush entity whose matrix is loaded (NULL = the world's)
static int		alpha_ents_left;	// entities of the translucent list not drawn yet

// whether the point is inside the edges of the (convex) polygon, on its plane; a warped face's polygons are tested by
// their rim (without the centre vertex and the repeated first rim vertex)
static qboolean R_PointInPoly (const glpoly_t *poly, qboolean warped, const vec3_t normal, const vec3_t point)
{
	const float	*first, *v0, *v1;
	vec3_t		edge, rel, cross;
	float		d;
	int			i, numverts, side = 0;

	first = warped ? poly->verts[1] : poly->verts[0];
	numverts = warped ? poly->numverts - 2 : poly->numverts;
	for (i = 0, v0 = first; i < numverts; i++, v0 = v1)
	{
		v1 = i + 1 < numverts ? v0 + VERTEXSIZE : first;
		VectorSubtract (v1, v0, edge);
		VectorSubtract (point, v0, rel);
		CrossProduct (edge, rel, cross);
		d = DotProduct (cross, normal);
		if (d == 0)
			continue;
		if (!side)
			side = d > 0 ? 1 : -1;
		else if ((d > 0 ? 1 : -1) != side)
			return false;
	}
	return true;
}

// whether the straight line from one world point to another passes through the surface (its polygons; the faces of
// brush entities in their entity's space)
static qboolean R_SurfaceBlocks (const msurface_t *surf, const vec3_t from, const vec3_t to)
{
	vec3_t			a, b, hit;
	float			da, db;
	const glpoly_t	*poly;

	if (surf->alpha_entity)
	{
		R_BrushEntitySpace (surf->alpha_entity, from, a);
		R_BrushEntitySpace (surf->alpha_entity, to, b);
	}
	else
	{
		VectorCopy (from, a);
		VectorCopy (to, b);
	}

	da = DotProduct (a, surf->plane->normal) - surf->plane->dist;
	db = DotProduct (b, surf->plane->normal) - surf->plane->dist;
	if (da * db > 0 || da == db)
		return false;

	VectorSubtract (b, a, hit);
	VectorMA (a, da / (da - db), hit, hit);
	for (poly = surf->polys; poly; poly = poly->next)
		if (R_PointInPoly (poly, (surf->flags & SURF_DRAWTURB) != 0, surf->plane->normal, hit))
			return true;
	return false;
}

// the middle of the surface's first polygon (a warped polygon's centre vertex), in world space
static void R_AlphaSurfaceCenter (const msurface_t *surf, vec3_t center)
{
	const glpoly_t	*poly = surf->polys;
	const float		*v;
	int				i;

	if (surf->flags & SURF_DRAWTURB)
		VectorCopy (poly->verts[0], center);
	else
	{
		VectorClear (center);
		for (i = 0, v = poly->verts[0]; i < poly->numverts; i++, v += VERTEXSIZE)
			VectorAdd (center, v, center);
		VectorScale (center, 1.0f / poly->numverts, center);
	}
	if (surf->alpha_entity)
		R_BrushEntityToWorld (surf->alpha_entity, center, center);
}

/*
================
R_SortAlphaSurfaces

The faces of brush entities were chained in front of the world's (the entities are drawn after the world). Each goes in
front of the first face of the chain that is between it and the eye, so a door's glass behind a window is drawn before the window.
================
*/
static void R_SortAlphaSurfaces (void)
{
	msurface_t	*s, *next, *world = NULL, **wtail = &world, *brush = NULL, **btail = &brush, **link;
	vec3_t		center;

	for (s = r_alpha_surfaces; s; s = s->texturechain)
		if (s->alpha_entity)
			break;
	if (!s)
		return;

	for (s = r_alpha_surfaces; s; s = next)
	{
		next = s->texturechain;
		s->texturechain = NULL;
		if (s->alpha_entity)
		{
			*btail = s;
			btail = &s->texturechain;
		}
		else
		{
			*wtail = s;
			wtail = &s->texturechain;
		}
	}

	r_alpha_surfaces = world;
	for (s = brush; s; s = next)
	{
		next = s->texturechain;
		R_AlphaSurfaceCenter (s, center);
		for (link = &r_alpha_surfaces; *link; link = &(*link)->texturechain)
			if (R_SurfaceBlocks (*link, r_origin, center))
				break;
		s->texturechain = *link;
		*link = s;
	}
}

// the second texture unit (the lightmap) is on while lit translucent surfaces are drawn
static qboolean	alpha_multitexture;

// a translucent surface with a lightmap is drawn lit (texture x translucency x lightmap in one pass); with r_fullbright it is drawn unlit
static qboolean R_AlphaSurfaceIsLit (const msurface_t *surf)
{
	return qglMTexCoord2fSGIS && !r_fullbright->value && !(surf->flags & (SURF_OVERLAY | SURF_UNLIT)) && !(surf->texinfo->flags & SURF_NOLIGHTMAP);
}

// how the second texture unit combines the lightmap with a lit face's texture: gl_saturatelighting adds it, otherwise
// it multiplies the texture
static GLenum R_LightmapTexEnv (void)
{
	return gl_saturatelighting->value ? GL_ADD : GL_MODULATE;
}

// the texture units for a lit translucent surface (lit) or an unlit one
static void R_AlphaMultitexture (qboolean lit)
{
	if (lit == alpha_multitexture)
		return;
	alpha_multitexture = lit;
	GL_EnableMultitexture (lit);
	// the first unit modulates the texture with the translucency in the vertex colour
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	GL_TexEnv (GL_MODULATE);
	if (lit)
	{
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		GL_TexEnv (gl_lightmap->value ? GL_REPLACE : R_LightmapTexEnv ());
		GL_SelectTexture (GL_TEXTURE0_SGIS);
	}
}

static void R_AlphaState (void)
{
	qglDisable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	qglEnable (GL_BLEND);
	GL_TexEnv( GL_MODULATE );
}

// the matrix of the world, or of a brush entity for its faces
static void R_AlphaSpace (entity_t *ent)
{
	if (ent == alpha_space)
		return;
	R_WaterBatchFlush ();
	qglLoadMatrixf (r_world_matrix);
	if (ent)
		R_RotateForBrushEntity (ent);
	alpha_space = ent;
}

static void R_DrawAlphaSurfaceInSpace (msurface_t *surf, float intensity)
{
	entity_t	*prev_ent = currententity;

	R_AlphaSpace (surf->alpha_entity);
	if (surf->alpha_entity)
		currententity = surf->alpha_entity;
	r_dlight_ent = surf->alpha_entity;		// a lit face's dynamic lights in the same space
	R_DrawAlphaSurface (surf, intensity);
	r_dlight_ent = NULL;
	currententity = prev_ent;
}

// an entity of the translucent list (without depth writes), and the translucent faces it chains (a brush model) with it
static void R_DrawAlphaEntity (r_transent_t *te, int depthmask, float intensity)
{
	msurface_t	*chained = r_alpha_surfaces, *s;

	R_WaterBatchFlush ();
	R_AlphaSpace (NULL);
	R_AlphaMultitexture (false);
	qglDepthMask (0);
	R_DrawTranslucentEntity (te->ent);
	te->ent = NULL;
	alpha_ents_left--;
	qglDepthMask (depthmask);
	R_AlphaState ();

	for (s = r_alpha_surfaces; s != chained; s = s->texturechain)
		R_DrawAlphaSurfaceInSpace (s, intensity);
	r_alpha_surfaces = chained;
}

// the entities of the translucent list that the surface hides from the eye
static void R_DrawEntitiesBehind (const msurface_t *surf, int depthmask, float intensity)
{
	int		i;

	for (i = 0; alpha_ents_left && i < r_num_transents; i++)
		if (r_transents[i].ent && R_SurfaceBlocks (surf, r_origin, r_transents[i].center))
			R_DrawAlphaEntity (&r_transents[i], depthmask, intensity);
}

void R_DrawAlphaSurfaces (void)
{
	msurface_t	*s, **group;
	entity_t	*saved_entity = currententity;
	entity_t	world_ent;
	float		intens;
	int			i, n;

	memset (&world_ent, 0, sizeof(world_ent));
	world_ent.frame = (int)(r_newrefdef.time * 2);
	currententity = &world_ent;
	alpha_multitexture = false;
	//
	// go back to the world matrix
	//
    qglLoadMatrixf (r_world_matrix);
	alpha_space = NULL;
	alpha_ents_left = r_num_transents;

	R_AlphaState ();
	R_SortAlphaSurfaces ();

	// the textures are prescaled up for a better lighting range,
	// so scale it back down
	intens = gl_state.inverse_intensity;

	// the map overlay's translucent group first (before the map's translucent faces), back to front
	// (gl_rovl.c OVL_AlphaSorted), WITHOUT depth writes, so stacked layers (a static scum layer over flowing water) composite instead of the nearer
	// one hiding the rest; then the group's depth alone (colour masked), so what is drawn after it (the map's translucent faces, sprites, particles)
	// is hidden below the water as in 1999 (the 1999 trans33 / trans66 / warp faces write depth: Quake II's R_DrawAlphaSurfaces never turns it off)
	group = OVL_AlphaSorted (&n);
	if (n)
	{
		glpoly_t	*p;

		qglDepthMask (0);
		for (i = 0; i < n; i++)
		{
			R_DrawEntitiesBehind (group[i], 0, intens);
			R_DrawAlphaSurfaceInSpace (group[i], intens);
		}
		R_AlphaSpace (NULL);
		qglDepthMask (1);
		qglColorMask (0, 0, 0, 0);
		for (i = 0; i < n; i++)
			for (p = group[i]->polys; p; p = p->chain)
				DrawGLPoly (p);
		qglColorMask (1, 1, 1, 1);
	}

	RC_FlushTrans ();

	R_WaterBatchBegin ();
	for (s=r_alpha_surfaces ; s ; s=s->texturechain)
	{
		R_DrawEntitiesBehind (s, 1, intens);
		R_DrawAlphaSurfaceInSpace (s, intens);
	}
	R_WaterBatchFlush ();

	// the entities no face hides from the eye
	for (i = 0; alpha_ents_left && i < r_num_transents; i++)
		if (r_transents[i].ent)
			R_DrawAlphaEntity (&r_transents[i], 1, intens);
	R_AlphaSpace (NULL);
	r_num_transents = 0;

	R_AlphaMultitexture (false);
	GL_TexEnv( GL_REPLACE );
	qglColor4f (1,1,1,1);
	qglDisable (GL_BLEND);

	r_alpha_surfaces = NULL;
	currententity = saved_entity;
}

static void R_DrawAlphaSurface (msurface_t *surf, float intensity)
{
	const rm_wmat_t	*mat = surf->texinfo->wmat;
	float			red, green, blue;
	qboolean		alpha_tested, lit;
	image_t			*image;
	qboolean		fl_sh = false;
	float			tint[4];
	float			cutoff = 0.0f;
	int				cutoff_gequal = 0;

	// the map overlay draws its own water, lit
	if (surf->flags & SURF_OVERLAY)
	{
		R_WaterBatchFlush ();
		if (OVL_DrawAlpha (surf))
		{
			c_brush_polys++;
			PROF_COUNT (PROFC_ALPHA_SURFS, 1);
			return;
		}
	}

	image = R_TextureAnimation (surf->texinfo);
	if (image->rc_evicted_2d)
		GL_RestoreEvictedWall_ (image);
	lit = R_AlphaSurfaceIsLit (surf) && surf->lightmaptexturenum > 0 && surf->polys;

	/* Fast batched GPU VBO path for translucent warped water surfaces (preserves strict draw order) */
	if ((surf->flags & SURF_DRAWTURB) && !lit && !mat->normal_image
		&& mat->alpha != RMW_ALPHA_MASK && !(surf->flags & SURF_CLAMP_T))
	{
		red = green = blue = intensity;
		if (mat->differs & RMW_D_RGB)
		{
			red *= mat->rgb[0];
			green *= mat->rgb[1];
			blue *= mat->rgb[2];
		}
		if (surf->alpha_entity)
		{
			vec3_t	btint;

			if (R_EntColor_ForBrush (surf->alpha_entity->model, btint))
			{
				red *= btint[0];
				green *= btint[1];
				blue *= btint[2];
			}
		}
		tint[0] = red;
		tint[1] = green;
		tint[2] = blue;
		tint[3] = mat->alpha_value;
		R_AlphaMultitexture (false);
		if (R_WaterBatchAdd (surf, image, tint, true, surf->alpha_entity))
		{
			c_brush_polys++;
			PROF_COUNT (PROFC_ALPHA_SURFS, 1);
			return;
		}
	}

	R_WaterBatchFlush ();
	R_AlphaMultitexture (lit);
	if (lit)
	{
		if (!gl_lightmap->value && (gl_lms.internal_format == 4 || gl_lms.internal_format == GL_INTENSITY8))
		{
			GL_SelectTexture (GL_TEXTURE1_SGIS);
			GL_TexEnv (GL_COMBINE);
			qglTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_RGB, R_LightmapTexEnv ());
			qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE);
			qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR);
			qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_PREVIOUS);
			qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND1_RGB, GL_SRC_COLOR);
			qglTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
			qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_PREVIOUS);
			qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_ALPHA);
			GL_SelectTexture (GL_TEXTURE0_SGIS);
		}
	}
	else
	{
		GL_Bind (image->texnum);
		c_brush_polys++;
	}
	PROF_COUNT (PROFC_ALPHA_SURFS, 1);
	PROF_COUNT (PROFC_ALPHA_DRAWS, 1);

	// the brightness a lit surface's texture is scaled back by is in its lightmap
	red = green = blue = lit ? 1.0f : intensity;
	if (mat->differs & RMW_D_RGB)
	{
		red *= mat->rgb[0];
		green *= mat->rgb[1];
		blue *= mat->rgb[2];
	}
	if (surf->alpha_entity)
	{
		vec3_t	btint;

		if (R_EntColor_ForBrush (surf->alpha_entity->model, btint))
		{
			red *= btint[0];
			green *= btint[1];
			blue *= btint[2];
		}
	}

	// masked textures are alpha-tested at full opacity; the others blend with the texture's alpha
	alpha_tested = (mat->alpha == RMW_ALPHA_MASK);
	if (alpha_tested)
	{
		qglDisable (GL_BLEND);
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		qglEnable (GL_BLEND);
		qglColor4f (red, green, blue, 1);
		R_AlphaTestOn (mat);
		cutoff = mat->alpha_value;
		cutoff_gequal = (mat->differs & RMW_D_ALPHA) ? 1 : 0;
	}
	else
		qglColor4f (red, green, blue, mat->alpha_value);

	if (!lit)
	{
		if (surf->flags & SURF_DRAWTURB)
		{
			PROF_COUNT (PROFC_WORLD_TRIS, R_WaterSurfTris (surf));
		}
		else if (prof_enabled)
		{
			glpoly_t *tp;
			int tris = 0;
			for (tp = surf->polys; tp; tp = tp->chain)
				if (tp->numverts >= 3) tris += tp->numverts - 2;
			PROF_COUNT (PROFC_WORLD_TRIS, tris);
		}
	}

	tint[0] = red;
	tint[1] = green;
	tint[2] = blue;
	tint[3] = alpha_tested ? 1.0f : mat->alpha_value;

	if ((surf->flags & SURF_DRAWTURB) && mat->normal_image
		&& WN_DrawWater (surf, image, tint, true, surf->alpha_entity))
	{
		if (alpha_tested)
			R_AlphaTestOff ();
		return;
	}
	if (!(surf->flags & SURF_DRAWTURB) && lit && mat->normal_image
		&& RW_DrawAlphaNormalSurface (surf, image, tint, alpha_tested, surf->alpha_entity))
	{
		if (alpha_tested)
			R_AlphaTestOff ();
		return;
	}

	if (!gl_lightmap->value && !r_fullbright->value && !gl_saturatelighting->value && FL_ActiveCount () > 0)
		fl_sh = FL_BeginSurfShader (lit ? 1 : 0, cutoff, cutoff_gequal, 1.0f, tint, surf->alpha_entity);

	if (surf->flags & SURF_DRAWTURB)
		EmitWaterPolys (surf);
	else if (lit)
		GL_RenderLightmappedPoly_ (surf, image);
	else
	{
		if (surf->flags & SURF_CLAMP_T)
			qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F /* GL_CLAMP_TO_EDGE */);
		DrawGLPoly (surf->polys);
		if (surf->flags & SURF_CLAMP_T)
			qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	}

	if (fl_sh)
		FL_EndSurfShader ();

	if (alpha_tested)
		R_AlphaTestOff ();
}

/*
================
DrawTextureChains
================
*/
void DrawTextureChains (void)
{
	int			texnum;
	msurface_t	*surf;
	image_t		*image;

	c_visible_textures = 0;

	if (!qglMTexCoord2fSGIS)
	{
		R_WaterBatchBegin ();
		for (texnum = 0, image = gltextures; texnum < numgltextures; texnum++, image++)
		{
			if (!image->registration_sequence || !image->texturechain)
				continue;
			c_visible_textures++;

			for (surf = image->texturechain; surf; surf = surf->texturechain)
				R_RenderBrushPoly (surf);

			image->texturechain = NULL;
		}
		R_WaterBatchFlush ();
	}
	else
	{
		// lightmapped surfaces left on the chains first, then the warped ones without multitexture
		for (texnum = 0, image = gltextures; texnum < numgltextures; texnum++, image++)
		{
			if (!image->registration_sequence || !image->texturechain)
				continue;
			c_visible_textures++;

			for (surf = image->texturechain; surf; surf = surf->texturechain)
				if (!(surf->flags & SURF_DRAWTURB))
					R_RenderBrushPoly (surf);
		}

		GL_EnableMultitexture (false);

		R_WaterBatchBegin ();
		for (texnum = 0, image = gltextures; texnum < numgltextures; texnum++, image++)
		{
			if (!image->registration_sequence || !image->texturechain)
				continue;

			for (surf = image->texturechain; surf; surf = surf->texturechain)
				if (surf->flags & SURF_DRAWTURB)
					R_RenderBrushPoly (surf);

			image->texturechain = NULL;
		}
		R_WaterBatchFlush ();
	}

	GL_TexEnv (GL_REPLACE);
}

// goes on the translucent chain rather than being drawn now: translucent and blended faces, and fences whose image has a
// transparent border (they do not tile: drawn in order with the rest), or that cannot be lit in the opaque pass
qboolean R_SurfaceIsTranslucent (const msurface_t *surf)
{
	const mtexinfo_t	*ti = surf->texinfo;

	if (ti->flags & (SURF_TRANS33 | SURF_TRANS66))
		return true;
	if ((ti->flags & SURF_ALPHA) && ti->wmat->alpha == RMW_ALPHA_MASK && (ti->image->alpha_border || !qglMTexCoord2fSGIS))
		return true;
	return ti->wmat->alpha == RMW_ALPHA_BLEND;
}

// a fence in the opaque pass: its texture's alpha decides which of its texels are drawn
static qboolean R_IsOpaqueFence (const msurface_t *surf, const image_t *image)
{
	return (surf->texinfo->flags & SURF_ALPHA) && surf->texinfo->wmat->alpha == RMW_ALPHA_MASK && image->has_alpha;
}

qboolean R_SurfaceIsAlphaMask (const msurface_t *surf)
{
	return (surf->texinfo->wmat->alpha == RMW_ALPHA_MASK)
		&& !surf->texinfo->image->alpha_border
		&& !(surf->texinfo->flags & (SURF_SKY | SURF_WARP | SURF_TRANS66))
		&& !(surf->flags & (SURF_DRAWTURB | SURF_DRAWSKY | SURF_OVERLAY));
}

static void R_SubmitAlphaMaskSurface (msurface_t *surf)
{
	const rm_wmat_t	*mat = surf->texinfo->wmat;
	image_t			*image = R_TextureAnimation (surf->texinfo);

	if (!(surf->flags & SURF_CLAMP_T) && !surf->texinfo->image->alpha_border && !(mat->differs & (RMW_D_ALPHA | RMW_D_RGB | RMW_D_SHADER)) && surf->polys)
	{
		if (!r_fullbright->value && R_SurfaceIsLit (surf) && surf->lightmaptexturenum > 0 && !(surf->flags & SURF_DRAWTURB) && qglMTexCoord2fSGIS)
		{
			qboolean	is_dynamic = false;
			int			lm_page = GL_UpdateSurfaceLightmap (surf, true, &is_dynamic);

			if (!is_dynamic && RW_AddAlphaMask (surf, image, lm_page))
			{
				c_brush_polys++;
				PROF_COUNT (PROFC_ALPHA_SURFS, 1);
				return;
			}
		}
		else if ((r_fullbright->value || !R_SurfaceIsLit (surf)) && !(surf->flags & SURF_DRAWTURB) && qglMTexCoord2fSGIS)
		{
			if (RW_AddAlphaMaskUnlit (surf, image))
			{
				c_brush_polys++;
				PROF_COUNT (PROFC_ALPHA_SURFS, 1);
				return;
			}
		}
	}

	surf->alpha_entity = NULL;
	surf->texturechain = r_alpha_surfaces;
	r_alpha_surfaces = surf;
}

qboolean R_WasEntityMergedInWorld (int entity_index)
{
	if (!r_merged_bmodels || entity_index < 0 || entity_index >= r_merged_bmodels_count)
		return false;
	return r_merged_bmodels[entity_index] != 0;
}

void R_MarkEntityMergedInWorld (int entity_index, int total_entities)
{
	if (total_entities > r_merged_bmodels_cap)
	{
		r_merged_bmodels_cap = total_entities;
		r_merged_bmodels = (byte *)realloc (r_merged_bmodels, (size_t)r_merged_bmodels_cap);
		if (!r_merged_bmodels)
			ri.Sys_Error (ERR_FATAL, "R_MarkEntityMergedInWorld: out of memory");
	}
	if (entity_index < 0)
	{
		r_merged_bmodels_count = total_entities;
		if (r_merged_bmodels_count > 0 && r_merged_bmodels)
			memset (r_merged_bmodels, 0, (size_t)r_merged_bmodels_count);
		return;
	}
	if (entity_index < r_merged_bmodels_count && r_merged_bmodels)
		r_merged_bmodels[entity_index] = 1;
}

qboolean R_IsIdentityStaticBModel (const entity_t *ent)
{
	const model_t *m = (const model_t *)ent->model;
	vec3_t btint;

	if (!m || !r_worldmodel || m->type != mod_brush || !m->nummodelsurfaces || m->surfaces != r_worldmodel->surfaces)
		return false;
	if (m->has_anim_tex || ent->frame != 0)
		return false;
	if (ent->origin[0] || ent->origin[1] || ent->origin[2] ||
		ent->angles[0] || ent->angles[1] || ent->angles[2])
		return false;
	if (ent->flags & (RF_TRANSLUCENT | RF_BEAM | RF_REFL_MAP))
		return false;
	if (ent->renderfx2 & (0x200 | RF2_SURF_ALPHA | RF2_PASSALPHA))
		return false;
	if (R_EntColor_ForBrush (m, btint))
		return false;
	return true;
}

static void R_DrawIdentityStaticBModels (void)
{
	int			i, surfnum, lightnum;
	entity_t	*saved_ent = currententity;
	model_t		*saved_mod = currentmodel;
	vec3_t		saved_org;
	dlight_t	*light;

	if (!r_drawentities->value || r_newrefdef.num_entities <= 0)
		return;

	if (r_newrefdef.num_entities > r_merged_bmodels_cap)
	{
		r_merged_bmodels_cap = r_newrefdef.num_entities;
		r_merged_bmodels = (byte *)realloc (r_merged_bmodels, (size_t)r_merged_bmodels_cap);
		if (!r_merged_bmodels)
			ri.Sys_Error (ERR_FATAL, "R_DrawIdentityStaticBModels: out of memory");
	}
	r_merged_bmodels_count = r_newrefdef.num_entities;
	memset (r_merged_bmodels, 0, (size_t)r_merged_bmodels_count);

	VectorCopy (modelorg, saved_org);
	VectorCopy (r_newrefdef.vieworg, modelorg);

	for (i = 0; i < r_newrefdef.num_entities; i++)
	{
		entity_t	*ent = &r_newrefdef.entities[i];
		model_t		*mod;
		msurface_t	*surf;

		if (!R_IsIdentityStaticBModel (ent))
			continue;

		r_merged_bmodels[i] = 1;
		mod = (model_t *)ent->model;
		if (R_CullBox (mod->mins, mod->maxs))
			continue;

		currententity = ent;
		currentmodel = mod;

		if (!gl_flashblend->value && R_GLDynamicFull () && r_newrefdef.num_dlights > 0 && mod->firstnode >= 0)
		{
			int nd = r_newrefdef.num_dlights > MAX_DLIGHTS ? MAX_DLIGHTS : r_newrefdef.num_dlights;

			for (lightnum = 0, light = r_newrefdef.dlights; lightnum < nd; lightnum++, light++)
				R_MarkLights (light, light->origin, 1u << lightnum, mod->nodes + mod->firstnode);
		}

		surf = &mod->surfaces[mod->firstmodelsurface];
		for (surfnum = 0; surfnum < mod->nummodelsurfaces; surfnum++, surf++)
		{
			cplane_t	*plane;
			float		dist;

			if (surf->flags & SURF_HIDDEN)
				continue;

			plane = surf->plane;
			dist = DotProduct (modelorg, plane->normal) - plane->dist;
			if (!(((surf->flags & SURF_PLANEBACK) && (dist < -BACKFACE_EPSILON)) ||
				(!(surf->flags & SURF_PLANEBACK) && (dist > BACKFACE_EPSILON))))
				continue;

			if (surf->texinfo->wmat->refl_strength > 0)
				R_AddReflSurface (surf);

			if (surf->texinfo->flags & SURF_SKY)
			{
				R_AddSkySurface (surf);
			}
			else if (R_SurfaceIsAlphaMask (surf))
			{
				R_SubmitAlphaMaskSurface (surf);
			}
			else if (R_SurfaceIsTranslucent (surf))
			{
				surf->alpha_entity = NULL;
				surf->texturechain = r_alpha_surfaces;
				r_alpha_surfaces = surf;
			}
			else if (qglMTexCoord2fSGIS && !(surf->flags & SURF_DRAWTURB))
			{
				R_AddShowTrisSurface (surf);
				GL_RenderLightmappedPoly (surf);
			}
			else
			{
				image_t *image = R_TextureAnimation (surf->texinfo);
				surf->texturechain = image->texturechain;
				image->texturechain = surf;
			}
		}
	}

	VectorCopy (saved_org, modelorg);
	currententity = saved_ent;
	currentmodel = saved_mod;
}

// the texture units for a brush entity's lit faces: the texture on unit 0, the lightmap on unit 1
// (unit 1 off with r_fullbright; unit 1 GL_REPLACE with gl_lightmap)
static void R_BrushEntityMultitexture (void)
{
	GL_EnableMultitexture (!r_fullbright->value);
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	GL_TexEnv (r_bmodel_tinted ? GL_MODULATE : GL_REPLACE);
	GL_SelectTexture (GL_TEXTURE1_SGIS);
	GL_TexEnv (gl_lightmap->value ? GL_REPLACE : R_LightmapTexEnv ());
}

// sets the colour of an unlit, translucent, or tinted brush entity's faces
static void R_BrushEntityColour (qboolean unlit)
{
	if (unlit)
	{
		if (r_bmodel_tinted)
			qglColor4f (gl_state.inverse_intensity * r_bmodel_tint[0],
				gl_state.inverse_intensity * r_bmodel_tint[1],
				gl_state.inverse_intensity * r_bmodel_tint[2], 1.0f);
		else
			qglColor4f (gl_state.inverse_intensity, gl_state.inverse_intensity, gl_state.inverse_intensity, 1.0f);
	}
	else if (currententity->flags & RF_TRANSLUCENT)
	{
		if (r_bmodel_tinted)
			qglColor4f (r_bmodel_tint[0], r_bmodel_tint[1], r_bmodel_tint[2], 0.25f);
		else
			qglColor4f (1, 1, 1, 0.25f);
	}
	else if (r_bmodel_tinted)
		qglColor3fv (r_bmodel_tint);
}

/*
=================
R_DrawInlineBModel
=================
*/
void R_DrawInlineBModel (void)
{
	int			surfnum, lightnum;
	cplane_t	*plane;
	float		dist;
	msurface_t	*surf;
	dlight_t	*light;
	qboolean	unlit = (currententity->renderfx2 & RF2_SURF_ALPHA) != 0;

	// dynamic lights on the model, in the model's own space
	r_dlight_ent = currententity;
	if (!gl_flashblend->value && R_GLDynamicFull () && currentmodel->firstnode >= 0)		// (a negative one is a model without nodes)
	{
		for (lightnum = 0, light = r_newrefdef.dlights; lightnum < r_newrefdef.num_dlights; lightnum++, light++)
		{
			vec3_t	lightOrigin;

			R_DlightOrigin (light, lightOrigin);
			R_MarkLights (light, lightOrigin, 1u << lightnum, currentmodel->nodes + currentmodel->firstnode);
		}
	}

	surf = &currentmodel->surfaces[currentmodel->firstmodelsurface];

	if (currententity->flags & RF_TRANSLUCENT)
		qglEnable (GL_BLEND);

	if (unlit)
	{
		qglDisable (GL_BLEND);
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		qglEnable (GL_BLEND);
	}

	R_BrushEntityColour (unlit);

	if (!r_bmodel_tinted)
		RW_BeginEntity ();

	for (surfnum = 0; surfnum < currentmodel->nummodelsurfaces; surfnum++, surf++)
	{
		if (surf->flags & SURF_HIDDEN)
			continue;

		// only the faces turned towards the viewer
		plane = surf->plane;
		dist = DotProduct (modelorg, plane->normal) - plane->dist;

		if (((surf->flags & SURF_PLANEBACK) && (dist < -BACKFACE_EPSILON)) ||
			(!(surf->flags & SURF_PLANEBACK) && (dist > BACKFACE_EPSILON)))
		{
			if (R_SurfaceIsTranslucent (surf))
			{
				surf->alpha_entity = currententity;
				surf->texturechain = r_alpha_surfaces;
				r_alpha_surfaces = surf;
			}
			else if ((surf->flags & SURF_DRAWTURB) || !R_SurfaceIsLit (surf))
			{
				// a warped or unlit (e.g. sky) face has no lightmap and may set its own colour:
				// draw it with the second unit off, then restore the entity's colour and texture units
				GL_EnableMultitexture (false);
				R_RenderBrushPoly (surf);
				R_BrushEntityColour (unlit);
				if (qglMTexCoord2fSGIS)
					R_BrushEntityMultitexture ();
			}
			else if (qglMTexCoord2fSGIS)
			{
				GL_RenderLightmappedPoly (surf);
			}
			else
			{
				R_RenderBrushPoly (surf);
			}
		}
	}

	RW_Flush ();

	// with r_alphalightmaps the lightmap pass also covers masked and translucent entities
	if (r_alphalightmaps->value)
	{
		// the separate pass takes the second texture unit off first
		GL_EnableMultitexture (false);
		R_BlendLightmaps ();
	}
	else if (!unlit && !(currententity->flags & RF_TRANSLUCENT) && !qglMTexCoord2fSGIS)
		R_BlendLightmaps ();

	if (unlit || (currententity->flags & RF_TRANSLUCENT))
	{
		qglDisable (GL_BLEND);
		qglColor4f (1, 1, 1, 1);
		GL_TexEnv (GL_REPLACE);
	}

	r_dlight_ent = NULL;
}


// a visible map overlay surface (gl_rovl.c OVL_Draw) takes the branch R_RecursiveWorldNode gives an opaque or blended BSP face
void R_DrawOverlaySurface (msurface_t *surf)
{
	if ( surf->texinfo->wmat->alpha == RMW_ALPHA_BLEND )
	{
		// the overlay's translucent group (sorted, no depth writes); the map's chain only if the group cannot take it
		if ( !OVL_QueueAlpha( surf ) )
		{
			surf->alpha_entity = NULL;
			surf->texturechain = r_alpha_surfaces;
			r_alpha_surfaces = surf;
		}
	}
	else
	{
		if (qglMTexCoord2fSGIS)
			R_AddShowTrisSurface (surf);
		GL_RenderLightmappedPoly( surf );
	}
}

static void GL_RenderLightmappedPoly( msurface_t *surf )
{
	image_t		*image = R_TextureAnimation (surf->texinfo);
	qboolean	fence = R_IsOpaqueFence (surf, image);

	PROF_BEGIN (PROF_LMPOLY);
	if (fence)
		R_AlphaTestOn (surf->texinfo->wmat);
	GL_RenderLightmappedPoly_ (surf, image);
	if (fence)
		R_AlphaTestOff ();
	PROF_END (PROF_LMPOLY);
}

// both texture units: the texture from floats 3-4, the lightmap from floats 5-6; every polygon uses the first one's vertex count
static void GL_DrawMultitexturedPolys (msurface_t *surf, image_t *image, int lm_page)
{
	int			vertnum, numverts = surf->polys->numverts;
	float		*vert;
	glpoly_t	*poly;
	qboolean	fl_sh = false;

	if (image->rc_evicted_2d)
		GL_RestoreEvictedWall_ (image);
	GL_MBind (GL_TEXTURE0_SGIS, image->texnum);
	if (surf->flags & SURF_CLAMP_T)
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F /* GL_CLAMP_TO_EDGE */);
	GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (lm_page));

	if (!GLP_Current () && !gl_lightmap->value && !r_fullbright->value && !gl_saturatelighting->value && FL_ActiveCount () > 0)
	{
		int use_lm = (R_SurfaceIsLit (surf) && lm_page >= 0 && surf->lightmaptexturenum > 0) ? 1 : 0;
		float alpha = (currententity && (currententity->flags & RF_TRANSLUCENT)) ? 0.25f : 1.0f;
		float twosided = ((surf->texinfo->flags & (SURF_ALPHA | SURF_TRANS33 | SURF_TRANS66))
			|| (currententity && (currententity->flags & RF_TRANSLUCENT))) ? 1.0f : 0.0f;
		float c = use_lm ? 1.0f : gl_state.inverse_intensity;
		float cutoff = 0.0f;
		int cutoff_gequal = 0;
		float tint[4];

		if (R_IsOpaqueFence (surf, image))
		{
			cutoff = surf->texinfo->wmat->alpha_value;
			cutoff_gequal = (surf->texinfo->wmat->differs & RMW_D_ALPHA) ? 1 : 0;
		}
		tint[0] = tint[1] = tint[2] = c;
		if (r_bmodel_tinted)
		{
			tint[0] *= r_bmodel_tint[0];
			tint[1] *= r_bmodel_tint[1];
			tint[2] *= r_bmodel_tint[2];
		}
		tint[3] = alpha;
		fl_sh = FL_BeginSurfShader (use_lm, cutoff, cutoff_gequal, twosided, tint, currententity);
	}

	for (poly = surf->polys; poly; poly = poly->chain)
	{
		if (numverts >= 3)
			PROF_COUNT (PROFC_WORLD_TRIS, numverts - 2);
		vert = poly->verts[0];
		qglBegin (GL_POLYGON);
		for (vertnum = 0; vertnum < numverts; vertnum++, vert += VERTEXSIZE)
		{
			qglMTexCoord2fSGIS (GL_TEXTURE0_SGIS, vert[3], vert[4]);
			qglMTexCoord2fSGIS (GL_TEXTURE1_SGIS, vert[5], vert[6]);
			qglVertex3fv (vert);
		}
		qglEnd ();
	}

	if (fl_sh)
		FL_EndSurfShader ();

	// the texture's wrap goes back for the faces that tile it
	if (surf->flags & SURF_CLAMP_T)
	{
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
	}
}

// how many dynamic lights touch the surface, for the profiler
static void GL_CountDlights (const msurface_t *surf)
{
	unsigned	lightbits = surf->dlightbits;
	int			count = 0;

	// clear the lowest set bit until none is left
	while (lightbits)
	{
		lightbits &= lightbits - 1;
		count++;
	}
	PROF_COUNT (PROFC_SURF_DLIT, 1);
	if (count <= 4)
		PROF_COUNT (PROFC_DLIT_1 + (count ? count - 1 : 0), 1);
	else if (count <= 8)
		PROF_COUNT (PROFC_DLIT_5_8, 1);
	else
		PROF_COUNT (PROFC_DLIT_9UP, 1);
}

static int GL_UpdateSurfaceLightmap (msurface_t *surf, qboolean count_prof, qboolean *out_dynamic)
{
	unsigned		*block;
	int				slot, style, lm_width, lm_height;
	qboolean		is_dynamic = false, had_dlights = false;

	slot = R_ChangedStyleSlot (surf);

	if (count_prof && prof_enabled && surf->dlightframe == r_framecount)
		GL_CountDlights (surf);

	if (surf->flags & SURF_RECACHE)
	{
		// force a rebuild from the current styles
		surf->flags &= ~SURF_RECACHE;
		if (surf->dlightframe == r_framecount)
		{
			had_dlights = true;
			surf->dlightframe = 0;
		}
		for (slot = 0; slot < MAXLIGHTMAPS && surf->styles[slot] != 255; slot++)
			surf->cached_light[slot] = -99999.0;
		is_dynamic = true;
	}
	else if ((R_StyleAt (surf, slot) != 255 || surf->dlightframe == r_framecount) && gl_dynamic->value
		&& R_SurfaceIsLit (surf))
		is_dynamic = true;

	*out_dynamic = is_dynamic;
	if (!is_dynamic)
		return surf->lightmaptexturenum;

	lm_width = (surf->extents[0] >> 4) + 1;
	lm_height = (surf->extents[1] >> 4) + 1;
	block = LM_Scratch (lm_width * lm_height);

	style = R_StyleAt (surf, slot);
	if ((style >= 32 || style == 0) && surf->dlightframe != r_framecount)
	{
		// a switched or constant style: refresh the surface's part of its own page
		PROF_BEGIN (PROF_LMBUILD);
		R_BuildLightMap (surf, (void *)block, lm_width * 4);
		R_SetCacheState (surf);
		GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (surf->lightmaptexturenum));
		qglTexSubImage2D (GL_TEXTURE_2D, 0, surf->light_s, surf->light_t, lm_width, lm_height, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, block);
		PROF_END (PROF_LMBUILD);
		PROF_COUNT (PROFC_LM_UPLOADS, 1);
		PROF_COUNT (PROFC_LM_BYTES, lm_width * lm_height * 4);
		PROF_COUNT (PROFC_SURF_STYLE, 1);

		if (!had_dlights)
			return surf->lightmaptexturenum;
	}

	// dynamic lights or an animated style: built with the lights into the dynamic page at the surface's own place
	if (had_dlights)
		surf->dlightframe = r_framecount;

	PROF_BEGIN (PROF_LMBUILD);
	R_BuildLightMap (surf, (void *)block, lm_width * 4);
	GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (0));
	qglTexSubImage2D (GL_TEXTURE_2D, 0, surf->light_s, surf->light_t, lm_width, lm_height, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, block);
	PROF_END (PROF_LMBUILD);
	PROF_COUNT (PROFC_LM_UPLOADS, 1);
	PROF_COUNT (PROFC_LM_BYTES, lm_width * lm_height * 4);
	return 0;
}

static void GL_RenderLightmappedPoly_( msurface_t *surf, image_t *image )
{
	qboolean		is_dynamic = false;
	int				lm_page;

	// the world shader takes opaque surfaces
	if (!r_bmodel_tinted && !(surf->texinfo->flags & SURF_SEE_THROUGH) && WL_Queue (surf, image))
		return;
	// too large for the CPU lightmap: only the static page can show it
	if ((surf->flags & SURF_OVL_GPU) && (surf->dlightframe == r_framecount || !RW_Plain (surf)))
		return;

	lm_page = GL_UpdateSurfaceLightmap (surf, true, &is_dynamic);

	if (!is_dynamic)
	{
		c_brush_polys++;
		if (!r_bmodel_tinted && !(surf->texinfo->flags & SURF_SEE_THROUGH) && RW_Add (surf, image, lm_page))
			return;
		PROF_COUNT (PROFC_WORLD_IMMEDIATE, 1);
		GL_DrawMultitexturedPolys (surf, image, lm_page);
		return;
	}

	c_brush_polys++;
	PROF_COUNT (PROFC_WORLD_IMMEDIATE, 1);
	GL_DrawMultitexturedPolys (surf, image, lm_page);
}

/*
=================
R_DrawBrushModel
=================
*/
static void R_DrawBrushModel_ (entity_t *ent);
void R_DrawBrushModel (entity_t *e)
{
	PROF_COUNT (PROFC_BRUSH_MODELS, 1);
	PROF_BEGIN (PROF_BRUSHMODEL);
	R_DrawBrushModel_ (e);
	PROF_END (PROF_BRUSHMODEL);
}

static void R_DrawBrushModel_ (entity_t *ent)
{
	vec3_t		mins, maxs;
	int			axis;
	qboolean	rotated;

	if (currentmodel->nummodelsurfaces == 0)
		return;

	currententity = ent;
	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;

	// a rotated model is bounded by its radius around the origin
	rotated = (ent->angles[0] || ent->angles[1] || ent->angles[2]);
	if (rotated)
	{
		for (axis = 0; axis < 3; axis++)
		{
			mins[axis] = ent->origin[axis] - currentmodel->radius;
			maxs[axis] = ent->origin[axis] + currentmodel->radius;
		}
	}
	else
	{
		VectorAdd (ent->origin, currentmodel->mins, mins);
		VectorAdd (ent->origin, currentmodel->maxs, maxs);
	}

	if (R_CullBox (mins, maxs))
		return;

	r_bmodel_tinted = R_EntColor_ForBrush (currentmodel, r_bmodel_tint) ? true : false;
	if (r_bmodel_tinted)
		qglColor3fv (r_bmodel_tint);
	else
		qglColor3f (1, 1, 1);
	if (gl_lms.lightmap_surfaces)
		memset (gl_lms.lightmap_surfaces, 0, (size_t)gl_lms.lightmap_surfaces_cap * sizeof(msurface_t *));

	R_BrushEntitySpace (ent, r_newrefdef.vieworg, modelorg);

	qglPushMatrix ();
	R_RotateForBrushEntity (ent);

	if (qglMTexCoord2fSGIS)
		R_BrushEntityMultitexture ();

	R_DrawInlineBModel ();
	if (r_bmodel_tinted)
	{
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		GL_TexEnv (GL_REPLACE);
		qglColor4f (1, 1, 1, 1);
		r_bmodel_tinted = false;
	}
	GL_EnableMultitexture (false);

	qglPopMatrix ();
}

/*
=============================================================

	WORLD MODEL

=============================================================
*/

/*
================
R_RecursiveWorldNode
================
*/
void R_RecursiveWorldNode (mnode_t *node)
{
	int			count, side, side_flag;
	cplane_t	*plane;
	msurface_t	*surf, **mark;
	mleaf_t		*leaf;
	float		dist;
	image_t		*image;

	if (node->contents == CONTENTS_SOLID)
		return;
	if (node->visframe != r_visframecount)
		return;
	if (R_CullBox (node->minmaxs, node->minmaxs + 3))
		return;

	// a leaf: mark its surfaces visible
	if (node->contents != -1)
	{
		leaf = (mleaf_t *)node;

		// closed doors between areas
		if (r_newrefdef.areabits)
		{
			if (!(r_newrefdef.areabits[leaf->area >> 3] & (1 << (leaf->area & 7))))
				return;
		}

		for (count = leaf->nummarksurfaces, mark = leaf->firstmarksurface; count > 0; count--, mark++)
			(*mark)->visframe = r_framecount;
		return;
	}

	// which side of the node the viewer is on
	plane = node->plane;
	switch (plane->type)
	{
	case PLANE_X:
		dist = modelorg[0] - plane->dist;
		break;
	case PLANE_Y:
		dist = modelorg[1] - plane->dist;
		break;
	case PLANE_Z:
		dist = modelorg[2] - plane->dist;
		break;
	default:
		dist = DotProduct (modelorg, plane->normal) - plane->dist;
		break;
	}

	if (dist >= 0)
	{
		side = 0;
		side_flag = 0;
	}
	else
	{
		side = 1;
		side_flag = SURF_PLANEBACK;
	}

	// the near side first
	R_RecursiveWorldNode (node->children[side]);

	for (count = node->numsurfaces, surf = r_worldmodel->surfaces + node->firstsurface; count; count--, surf++)
	{
		// faces the map overlay replaces: it may draw its own geometry in their place
		if (surf->flags & SURF_HIDDEN)
		{
			if ((surf->flags & SURF_HIDDEN_OVL) && surf->visframe == r_framecount && (surf->flags & SURF_PLANEBACK) == side_flag)
				OVL_DrawHosted (surf);
			continue;
		}

		if (surf->visframe != r_framecount)
			continue;
		if ((surf->flags & SURF_PLANEBACK) != side_flag)
			continue;

		if (surf->texinfo->wmat->refl_strength > 0)		// flags 0xc000, or reflection strength in the texture's .props
			R_AddReflSurface (surf);

		if (surf->texinfo->flags & SURF_SKY)
		{
			// only widens the sky box bounds
			R_AddSkySurface (surf);
		}
		else if (R_SurfaceIsAlphaMask (surf))
		{
			R_SubmitAlphaMaskSurface (surf);
		}
		else if (R_SurfaceIsTranslucent (surf))
		{
			surf->alpha_entity = NULL;
			surf->texturechain = r_alpha_surfaces;
			r_alpha_surfaces = surf;
		}
		else if (qglMTexCoord2fSGIS && !(surf->flags & SURF_DRAWTURB))
		{
			R_AddShowTrisSurface (surf);
			GL_RenderLightmappedPoly (surf);
		}
		else
		{
			// on its (animated) texture's chain
			image = R_TextureAnimation (surf->texinfo);
			surf->texturechain = image->texturechain;
			image->texturechain = surf;
		}
	}

	// then the far side
	R_RecursiveWorldNode (node->children[!side]);
}


/*
=============
R_ApplyHideFaces

Diagnostic: r_hidefaces "id id ..." hides faces by index into the world model's surface
array (the face lump order; inline models share it). Re-applied when the cvar changes or a map loads. Sky faces are refused (they
only feed the sky bounds); an id out of range or not a number is reported and ignored.
=============
*/
static cvar_t	*r_hidefaces;

qboolean R_HideFacesActive (void)
{
	return r_hidefaces && r_hidefaces->string && r_hidefaces->string[0] != 0;
}

void R_QueueDynamicWorldSurface (msurface_t *surf)
{
	image_t	*image;

	if (surf->flags & SURF_HIDDEN)
		return;

	if (R_SurfaceIsTranslucent (surf) || R_SurfaceIsAlphaMask (surf))
	{
		surf->alpha_entity = NULL;
		surf->texturechain = r_alpha_surfaces;
		r_alpha_surfaces = surf;
		return;
	}

	if (qglMTexCoord2fSGIS && !(surf->flags & SURF_DRAWTURB))
	{
		GL_EnableMultitexture (!r_fullbright->value);
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		GL_TexEnv (GL_REPLACE);
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		GL_TexEnv (gl_lightmap->value ? GL_REPLACE : R_LightmapTexEnv ());
		GL_RenderLightmappedPoly_ (surf, R_TextureAnimation (surf->texinfo));
		GL_EnableMultitexture (false);
		return;
	}

	image = R_TextureAnimation (surf->texinfo);
	surf->texturechain = image->texturechain;
	image->texturechain = surf;
}

void R_DrawChunkDlightOpaque (msurface_t *surf)
{
	image_t		*image = R_TextureAnimation (surf->texinfo);
	qboolean	is_dynamic = false;
	int			lm_page = GL_UpdateSurfaceLightmap (surf, true, &is_dynamic);

	c_brush_polys++;
	GL_DrawMultitexturedPolys (surf, image, lm_page);
}

void R_DrawChunkDlightAlpha (msurface_t *surf)
{
	entity_t	*saved_entity = currententity;
	entity_t	world_ent;

	memset (&world_ent, 0, sizeof(world_ent));
	world_ent.frame = (int)(r_newrefdef.time * 2);
	currententity = &world_ent;

	qglLoadMatrixf (r_world_matrix);
	alpha_multitexture = false;
	GL_EnableMultitexture (false);
	R_AlphaState ();
	R_DrawAlphaSurface (surf, gl_state.inverse_intensity);
	R_AlphaMultitexture (false);
	GL_TexEnv (GL_REPLACE);
	qglColor4f (1, 1, 1, 1);
	qglDisable (GL_BLEND);

	currententity = saved_entity;
}

void R_FlushChunkAlphaList (void)
{
}

void R_UpdateStyleRect (msurface_t *surf)
{
	unsigned		*block;
	int				lm_width, lm_height, saved_dlightframe;

	if (!surf->samples || surf->lightmaptexturenum <= 0)
		return;
	lm_width = (surf->extents[0] >> 4) + 1;
	lm_height = (surf->extents[1] >> 4) + 1;
	if (lm_width <= 0 || lm_height <= 0 || lm_width > lm_block_w || lm_height > lm_block_h)
		return;
	block = LM_Scratch (lm_width * lm_height);
	saved_dlightframe = surf->dlightframe;
	if (saved_dlightframe == r_framecount)
		surf->dlightframe = 0;
	R_BuildLightMap (surf, (void *)block, lm_width * 4);
	surf->dlightframe = saved_dlightframe;
	R_SetCacheState (surf);
	LM_UpdatePageCPURect (surf->lightmaptexturenum, surf->light_s, surf->light_t, lm_width, lm_height, (const byte *)block);
	if (gl_lms.page_evicted && surf->lightmaptexturenum < gl_lms.page_evicted_cap
		&& gl_lms.page_evicted[surf->lightmaptexturenum])
		return;
	GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (surf->lightmaptexturenum));
	qglTexSubImage2D (GL_TEXTURE_2D, 0, surf->light_s, surf->light_t, lm_width, lm_height, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, block);
}

static void R_ApplyHideFaces (void)
{
	static int		applied_seq = -1;
	static model_t	*applied_model;
	const char		*p;
	char			*end;
	long			id;
	int				i, n = 0;

	if (!r_hidefaces)
		r_hidefaces = ri.Cvar_Get ("r_hidefaces", "", 0);
	if (!r_worldmodel || (!r_hidefaces->modified && applied_seq == registration_sequence && applied_model == r_worldmodel))
		return;
	r_hidefaces->modified = false;
	applied_seq = registration_sequence;
	applied_model = r_worldmodel;

	for (i = 0; i < r_worldmodel->numsurfaces; i++)
		r_worldmodel->surfaces[i].flags &= ~SURF_HIDDEN_DIAG;

	for (p = r_hidefaces->string; *p; )
	{
		while (*p == ' ' || *p == ',')
			p++;
		if (!*p)
			break;
		id = strtol (p, &end, 10);
		if (end == p)
		{
			R_Printf (PRINT_ALL, "r_hidefaces: \"%s\" is not a face number (rest ignored)\n", p);
			break;
		}
		p = end;
		if (id < 0 || id >= r_worldmodel->numsurfaces)
		{
			R_Printf (PRINT_ALL, "r_hidefaces: face %ld out of range (0..%d)\n", id, r_worldmodel->numsurfaces - 1);
			continue;
		}
		if (r_worldmodel->surfaces[id].texinfo->flags & SURF_SKY)
		{
			R_Printf (PRINT_ALL, "r_hidefaces: face %ld is sky (not hidden)\n", id);
			continue;
		}
		r_worldmodel->surfaces[id].flags |= SURF_HIDDEN_DIAG;
		n++;
	}
	if (n)
		R_Printf (PRINT_ALL, "r_hidefaces: %d faces hidden\n", n);
}

/*
=============
R_DrawWorld
=============
*/
void R_DrawWorld (void)
{
	static entity_t	ent;
	entity_t		*saved_entity = currententity;

	r_merged_bmodels_count = 0;
	R_ApplyHideFaces ();
	OVL_Frame ();

	if (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA))
		return;

	// a world "entity" at the view origin whose frame cycles the animated textures; currententity stays on it
	// after the world
	memset (&ent, 0, sizeof (ent));
	ent.frame = (int)(r_newrefdef.time * 2);
	VectorCopy (r_newrefdef.vieworg, ent.origin);
	currententity = &ent;

	if (!r_drawworld->value)
		return;

	if (!R_FogOn ())
		qglDisable (GL_FOG);

	currentmodel = r_worldmodel;

	VectorCopy (r_newrefdef.vieworg, modelorg);
	refl_count = 0;
	AngleVectors (r_newrefdef.viewangles, forward, NULL, NULL);

	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;

	qglColor3f (1, 1, 1);
	r_showtris_count = 0;
	if (gl_lms.lightmap_surfaces)
		memset (gl_lms.lightmap_surfaces, 0, (size_t)gl_lms.lightmap_surfaces_cap * sizeof(msurface_t *));
	R_ClearSkyBox ();

	if (RC_DrawWorld ())
	{
		DrawTextureChains ();
		R_BlendLightmaps ();

		// the sky box is never fogged
		qglDisable (GL_FOG);
		R_DrawSkyBox ();
		if (R_FogOn ())
			qglEnable (GL_FOG);

		RC_FlushAlpha ();

		R_DrawTriangleOutlines ();
		currententity = saved_entity;
		return;
	}

	if (qglMTexCoord2fSGIS)
	{
		GL_EnableMultitexture (!r_fullbright->value);

		GL_SelectTexture (GL_TEXTURE0_SGIS);
		GL_TexEnv (GL_REPLACE);
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		GL_TexEnv (gl_lightmap->value ? GL_REPLACE : R_LightmapTexEnv ());

		RW_Begin ();
		R_RecursiveWorldNode (r_worldmodel->nodes);
		OVL_Draw ();
		R_DrawIdentityStaticBModels ();
		RW_Flush ();
		OVL_DrawRelief ();

		GL_EnableMultitexture (false);
	}
	else
	{
		R_RecursiveWorldNode (r_worldmodel->nodes);
	}

	// with multitexture these find little or nothing left to do
	DrawTextureChains ();
	R_BlendLightmaps ();

	// the sky box is never fogged
	qglDisable (GL_FOG);
	R_DrawSkyBox ();
	if (R_FogOn ())
		qglEnable (GL_FOG);

	RW_FlushAlpha ();

	R_DrawTriangleOutlines ();
	currententity = saved_entity;
}


/*
===============
R_MarkLeaves

Mark the leaves and nodes that are in the PVS for the current
cluster
===============
*/
void R_MarkLeaves (void)
{
	byte	*pvs;
	mnode_t	*node;
	int		i, numlongs, cluster;
	mleaf_t	*leaf;

	if (r_oldviewcluster == r_viewcluster && r_oldviewcluster2 == r_viewcluster2 && !r_novis->value && r_viewcluster != -1)
		return;

	// development aid: keep the current marking while moving around
	if (gl_lockpvs->value)
		return;

	r_visframecount++;
	r_oldviewcluster = r_viewcluster;
	r_oldviewcluster2 = r_viewcluster2;

	if (r_novis->value || r_viewcluster == -1 || !r_worldmodel->vis)
	{
		// everything is visible
		for (i = 0; i < r_worldmodel->numleafs; i++)
			r_worldmodel->leafs[i].visframe = r_visframecount;
		for (i = 0; i < r_worldmodel->numnodes; i++)
			r_worldmodel->nodes[i].visframe = r_visframecount;
		return;
	}

	pvs = Mod_ClusterPVS (r_viewcluster, r_worldmodel);

	// the view may straddle two clusters (at a water surface): see from both
	if (r_viewcluster2 != r_viewcluster)
	{
		int	need = ((r_worldmodel->numleafs + 31) >> 5) * 4;

		if (need < 4)
			need = 4;
		if (need > r_markleaves_fatvis_cap)
		{
			byte *p = (byte *)realloc (r_markleaves_fatvis, (size_t)need);
			if (!p)
				ri.Sys_Error (ERR_FATAL, "R_MarkLeaves: out of memory");
			r_markleaves_fatvis = p;
			r_markleaves_fatvis_cap = need;
		}
		memcpy (r_markleaves_fatvis, pvs, (r_worldmodel->numleafs + 7) / 8);
		pvs = Mod_ClusterPVS (r_viewcluster2, r_worldmodel);
		numlongs = (r_worldmodel->numleafs + 31) / 32;
		for (i = 0; i < numlongs; i++)
			((int *)r_markleaves_fatvis)[i] |= ((int *)pvs)[i];
		pvs = r_markleaves_fatvis;
	}

	if (r_worldmodel->cluster_leaf_offsets && r_worldmodel->cluster_leafs && r_worldmodel->num_vis_clusters > 0)
	{
		int		c, k, nclust = r_worldmodel->num_vis_clusters;

		for (c = 0; c < nclust; c++)
		{
			int		start, end;

			if (!(pvs[c >> 3] & (1 << (c & 7))))
				continue;
			start = r_worldmodel->cluster_leaf_offsets[c];
			end = r_worldmodel->cluster_leaf_offsets[c + 1];
			for (k = start; k < end; k++)
			{
				leaf = &r_worldmodel->leafs[r_worldmodel->cluster_leafs[k]];
				for (node = (mnode_t *)leaf; node && node->visframe != r_visframecount; node = node->parent)
					node->visframe = r_visframecount;
			}
		}
	}
	else
	{
		for (i = 0, leaf = r_worldmodel->leafs; i < r_worldmodel->numleafs; i++, leaf++)
		{
			cluster = leaf->cluster;
			if (cluster == -1)
				continue;
			if (!(pvs[cluster >> 3] & (1 << (cluster & 7))))
				continue;

			// the leaf and its parents, up to the first already marked
			for (node = (mnode_t *)leaf; node && node->visframe != r_visframecount; node = node->parent)
				node->visframe = r_visframecount;
		}
	}
}



/*
=============================================================================

  LIGHTMAP ALLOCATION

=============================================================================
*/

static void LM_InitBlock( void )
{
	if (gl_lms.allocated)
		memset( gl_lms.allocated, 0, (size_t)lm_block_w * sizeof(int) );
}

// pages 1 .. n-1 hold the static lightmaps of the loaded map
int LM_NumPages( void )
{
	return gl_lms.current_lightmap_texture;
}

int LM_InternalFormat( void )
{
	return gl_lms.internal_format;
}

static void LM_UploadBlock( qboolean dynamic )
{
	int texture;
	int height = 0;

	if ( dynamic )
	{
		texture = 0;
	}
	else
	{
		texture = gl_lms.current_lightmap_texture;
	}

	GL_Bind( LM_TexNum(texture) );
	qglTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

	if ( dynamic )
	{
		int i;

		for ( i = 0; i < lm_block_w; i++ )
		{
			if ( gl_lms.allocated[i] > height )
				height = gl_lms.allocated[i];
		}

		qglTexSubImage2D( GL_TEXTURE_2D, 
						  0,
						  0, 0,
						  lm_block_w, height,
						  GL_LIGHTMAP_FORMAT,
						  GL_LIGHTMAP_TYPE,
						  gl_lms.lightmap_buffer );
	}
	else
	{
		qglTexImage2D( GL_TEXTURE_2D, 
					   0, 
					   gl_lms.internal_format,
					   lm_block_w, lm_block_h, 
					   0, 
					   GL_LIGHTMAP_FORMAT, 
					   GL_LIGHTMAP_TYPE, 
					   gl_lms.lightmap_buffer );
		if (r_worldfast && r_worldfast->value && (!r_worldtexarray || r_worldtexarray->value != 0)
			&& glcaps.texture_2d_array && texture > 0)
		{
			size_t pbytes = (size_t)lm_block_w * lm_block_h * LIGHTMAP_BYTES;

			LM_EnsurePageCapacity (texture + 1);
			if (!gl_lms.cpu_pages[texture] || gl_lms.cpu_pages_w != lm_block_w || gl_lms.cpu_pages_h != lm_block_h)
			{
				free (gl_lms.cpu_pages[texture]);
				gl_lms.cpu_pages[texture] = (byte *)R_Malloc (pbytes, "LM_CpuPage");
			}
			memcpy (gl_lms.cpu_pages[texture], gl_lms.lightmap_buffer, pbytes);
			gl_lms.cpu_pages_w = lm_block_w;
			gl_lms.cpu_pages_h = lm_block_h;
		}
		++gl_lms.current_lightmap_texture;
		LM_EnsurePageCapacity (gl_lms.current_lightmap_texture + 1);
	}
}

// the position of a block of w by h luxels on the page being filled; false when the page has no room for it, or a page
// could never hold it
static qboolean LM_AllocBlock (int w, int h, int *x, int *y)
{
	int		i, j;
	int		best, best2;

	if (!GL_LightmapFits (w, h))
		return false;

	best = lm_block_h;

	for (i=0 ; i<lm_block_w-w ; i++)
	{
		best2 = 0;

		for (j=0 ; j<w ; j++)
		{
			if (gl_lms.allocated[i+j] >= best)
				break;
			if (gl_lms.allocated[i+j] > best2)
				best2 = gl_lms.allocated[i+j];
		}
		if (j == w)
		{	// this is a valid spot
			*x = i;
			*y = best = best2;
		}
	}

	if (best + h > lm_block_h)
		return false;

	for (i=0 ; i<w ; i++)
		gl_lms.allocated[*x + i] = best + h;

	return true;
}

/*
================
GL_BuildPolygonFromSurface
================
*/
void GL_BuildPolygonFromSurface(msurface_t *fa)
{
	int			i, lindex, lnumverts;
	medge_t		*pedges, *r_pedge;
	float		*vec;
	float		s, t;
	float		(*lmvecs)[4] = R_LightmapVecs (fa);
	glpoly_t	*poly;
	vec3_t		total;

// reconstruct the polygon
	pedges = currentmodel->edges;
	lnumverts = fa->numedges;

	VectorClear (total);
	//
	// draw texture
	//
	poly = Hunk_Alloc (sizeof(glpoly_t) + (lnumverts-4) * VERTEXSIZE*sizeof(float));
	poly->next = fa->polys;
	poly->flags = fa->flags;
	fa->polys = poly;
	poly->numverts = lnumverts;

	for (i=0 ; i<lnumverts ; i++)
	{
		lindex = currentmodel->surfedges[fa->firstedge + i];

		if (lindex > 0)
		{
			r_pedge = &pedges[lindex];
			vec = currentmodel->vertexes[r_pedge->v[0]].position;
		}
		else
		{
			r_pedge = &pedges[-lindex];
			vec = currentmodel->vertexes[r_pedge->v[1]].position;
		}
		s = DotProduct (vec, fa->texinfo->vecs[0]) + fa->texinfo->vecs[0][3];
		s /= fa->texinfo->image->width;

		t = DotProduct (vec, fa->texinfo->vecs[1]) + fa->texinfo->vecs[1][3];
		t /= fa->texinfo->image->height;

		VectorAdd (total, vec, total);
		VectorCopy (vec, poly->verts[i]);
		poly->verts[i][3] = s;
		poly->verts[i][4] = t;

		//
		// lightmap texture coordinates
		//
		s = DotProduct (vec, lmvecs[0]) + lmvecs[0][3];
		s -= fa->texturemins[0];
		s += fa->light_s*16;
		s += 8;
		s /= lm_block_w*16; //fa->texinfo->texture->width;

		t = DotProduct (vec, lmvecs[1]) + lmvecs[1][3];
		t -= fa->texturemins[1];
		t += fa->light_t*16;
		t += 8;
		t /= lm_block_h*16; //fa->texinfo->texture->height;

		poly->verts[i][5] = s;
		poly->verts[i][6] = t;
	}

	poly->numverts = lnumverts;

}

/*
========================
GL_LightmapFits

Whether a lightmap of w by h luxels can be given a place on a lightmap page (LM_AllocBlock)
========================
*/
qboolean GL_LightmapFits (int w, int h)
{
	return w > 0 && w < lm_block_w && h > 0 && h <= lm_block_h;
}

void GL_SetFineLightmapsActive (qboolean active)
{
	gl_lms.finelm_active = active;
}

/*
========================
GL_CreateSurfaceLightmap
========================
*/
void GL_CreateSurfaceLightmap (msurface_t *surf)
{
	int		smax, tmax;
	byte	*base;

	if (surf->flags & (SURF_DRAWSKY|SURF_DRAWTURB))
		return;

	smax = (surf->extents[0]>>4)+1;
	tmax = (surf->extents[1]>>4)+1;

	if ( !LM_AllocBlock( smax, tmax, &surf->light_s, &surf->light_t ) )
	{
		LM_UploadBlock( false );
		if ( gl_lms.current_lightmap_texture >= STOCK_MAX_LIGHTMAPS && !gl_lms.finelm_active && !(kp_extlimits_world && kp_extlimits_world->value != 0) )
		{
			ri.Sys_Error( ERR_DROP, "LM_UploadBlock() - MAX_LIGHTMAPS exceeded\n" );
			return;
		}
		LM_InitBlock();
		if ( !LM_AllocBlock( smax, tmax, &surf->light_s, &surf->light_t ) )
		{
			ri.Sys_Error( ERR_FATAL, "Consecutive calls to LM_AllocBlock(%d,%d) failed\n", smax, tmax );
			return;
		}
	}

	LM_EnsurePageCapacity (gl_lms.current_lightmap_texture + 1);
	surf->lightmaptexturenum = gl_lms.current_lightmap_texture;

	base = gl_lms.lightmap_buffer;
	base += (surf->light_t * lm_block_w + surf->light_s) * LIGHTMAP_BYTES;

	R_SetCacheState( surf );
	R_BuildLightMap (surf, base, lm_block_w*LIGHTMAP_BYTES);
}


// every light style at full
lightstyle_t *GL_NeutralStyles (void)
{
	static lightstyle_t		neutral_styles[MAX_LIGHTSTYLES];
	int						i;

	if (!neutral_styles[0].white)
		for (i = 0; i < MAX_LIGHTSTYLES; i++)
		{
			neutral_styles[i].rgb[0] = 1;
			neutral_styles[i].rgb[1] = 1;
			neutral_styles[i].rgb[2] = 1;
			neutral_styles[i].white = 3;
		}
	return neutral_styles;
}

/*
==================
GL_BeginBuildingLightmaps

==================
*/
void GL_BeginBuildingLightmaps (model_t *model)
{
	unsigned		*dummy;

	lm_block_w = lm_block_h = (kp_extlimits_world && kp_extlimits_world->value != 0) ? 1024 : 128;
	if (gl_lms.allocated_cap < lm_block_w)
	{
		free (gl_lms.allocated);
		gl_lms.allocated = (int *)calloc ((size_t)lm_block_w, sizeof(int));
		if (!gl_lms.allocated)
			ri.Sys_Error (ERR_FATAL, "GL_BeginBuildingLightmaps: out of memory");
		gl_lms.allocated_cap = lm_block_w;
	}
	if (gl_lms.lightmap_buffer_cap < 4 * lm_block_w * lm_block_h)
	{
		free (gl_lms.lightmap_buffer);
		gl_lms.lightmap_buffer_cap = 4 * lm_block_w * lm_block_h;
		gl_lms.lightmap_buffer = (byte *)calloc ((size_t)gl_lms.lightmap_buffer_cap, 1);
		if (!gl_lms.lightmap_buffer)
			ri.Sys_Error (ERR_FATAL, "GL_BeginBuildingLightmaps: out of memory");
	}
	LM_FreeCPUStaging ();
	gl_lms.finelm_active = false;
	LM_EnsurePageCapacity (STOCK_MAX_LIGHTMAPS);
	if (gl_lms.page_evicted)
		memset (gl_lms.page_evicted, 0, (size_t)gl_lms.page_evicted_cap * sizeof(byte));
	gl_lms.evicted_count = 0;

	dummy = (unsigned *)calloc ((size_t)lm_block_w * lm_block_h, sizeof(unsigned));
	if (!dummy)
		ri.Sys_Error (ERR_FATAL, "GL_BeginBuildingLightmaps: out of memory");
	memset (gl_lms.allocated, 0, (size_t)lm_block_w * sizeof(int));

	r_framecount = 1;		// no cached dynamic lights

	// the previous map's environment images are set again by SetSky / SetEnvironmentMap
	refl_window_image = NULL;
	env_spec_image = NULL;
	env_refl_image = NULL;
	env_model_image = NULL;
	fire_overlay_image = NULL;

	GL_EnableMultitexture (true);
	GL_SelectTexture (GL_TEXTURE1_SGIS);

	// neutral styles while the lightmaps are built, so they are not rebuilt when first seen
	r_newrefdef.lightstyles = GL_NeutralStyles ();

	if (!gl_state.lightmap_textures)
		gl_state.lightmap_textures = 1;

	gl_lms.current_lightmap_texture = 1;

	// the lightmaps' internal format follows gl_monolightmap
	switch (toupper (gl_monolightmap->string[0]))
	{
	case 'A':
	case 'C':
		gl_lms.internal_format = 4;
		break;
	case 'I':
		gl_lms.internal_format = GL_INTENSITY8;
		break;
	case 'L':
		gl_lms.internal_format = GL_LUMINANCE8;
		break;
	default:
		gl_lms.internal_format = 3;
		break;
	}

	// the dynamic lightmap page
	GL_Bind (LM_TexNum (0));
	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexImage2D (GL_TEXTURE_2D, 0, gl_lms.internal_format, lm_block_w, lm_block_h, 0, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, dummy);
	free (dummy);
}

/*
=======================
GL_EndBuildingLightmaps
=======================
*/
void GL_EndBuildingLightmaps (void)
{
	LM_UploadBlock( false );
	gl_lms.finelm_active = false;
	OVL_BuildPages (currentmodel);		// the map overlay's lightmap pages follow the BSP's
	GL_EnableMultitexture( false );
	RW_Build (currentmodel);
}

// the combined static texture of a map overlay's lightmap page, made as LM_UploadBlock makes a BSP page
void LM_UploadOverlayPage (int page, int w, int h, const byte *bgra)
{
	LM_EnsurePageCapacity (page + 1);
	GL_Bind( LM_TexNum(page) );
	qglTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexImage2D( GL_TEXTURE_2D, 0, gl_lms.internal_format, w, h, 0, GL_LIGHTMAP_FORMAT, GL_LIGHTMAP_TYPE, bgra );
}

