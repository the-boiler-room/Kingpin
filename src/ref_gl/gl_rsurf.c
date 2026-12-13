/*
Copyright (C) 1997-2001 Id Software, Inc.
Copyright (C) 2026 The kp-refgl contributors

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
#include "gl_prof.h"
#include "gl_flashlight.h"

static vec3_t	modelorg;		// relative to viewpoint

// the view origin in the space of what is drawn (world: the view origin; a brush entity: in its own axes): the world shader's eye
const float *R_ModelOrg (void)
{
	return modelorg;
}

vec3_t		forward;		// the view direction, set by R_DrawWorld and R_BlendLightmaps

msurface_t	*r_alpha_surfaces;

typedef struct {
	msurface_t	*surf;
	entity_t	*ent;
} bmodel_alpha_t;

static bmodel_alpha_t	*r_bmodel_alpha_list;
static int				r_bmodel_alpha_count;
static int				r_bmodel_alpha_cap;

static void R_QueueBModelAlphaSurface (msurface_t *surf, entity_t *ent)
{
	if (r_bmodel_alpha_count >= r_bmodel_alpha_cap)
	{
		int				newcap = r_bmodel_alpha_cap ? r_bmodel_alpha_cap * 2 : 256;
		bmodel_alpha_t	*p = (bmodel_alpha_t *)realloc (r_bmodel_alpha_list, (size_t)newcap * sizeof(*p));
		if (!p)
			ri.Sys_Error (ERR_FATAL, "R_QueueBModelAlphaSurface: out of memory");
		r_bmodel_alpha_list = p;
		r_bmodel_alpha_cap = newcap;
	}
	r_bmodel_alpha_list[r_bmodel_alpha_count].surf = surf;
	r_bmodel_alpha_list[r_bmodel_alpha_count].ent = ent;
	r_bmodel_alpha_count++;
}

#define DYNAMIC_LIGHT_WIDTH  128
#define DYNAMIC_LIGHT_HEIGHT 128

#define LIGHTMAP_BYTES 4

#define	STOCK_MAX_LIGHTMAPS	128

static int	lm_block_w = 128;
static int	lm_block_h = 128;

int		c_visible_lightmaps;
int		c_visible_textures;

#define GL_LIGHTMAP_FORMAT GL_RGBA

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
} gllightmapstate_t;

static gllightmapstate_t gl_lms;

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
}

GLuint LM_TexNum (int page)
{
	if (page < 0)
		return 0;
	LM_EnsurePageCapacity (page + 1);
	if (!gl_lms.texnums[page])
		qglGenTextures (1, &gl_lms.texnums[page]);
	return gl_lms.texnums[page];
}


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
	free (gl_lms.lightmap_surfaces);
	gl_lms.lightmap_surfaces = NULL;
	gl_lms.lightmap_surfaces_cap = 0;
	free (gl_lms.allocated);
	gl_lms.allocated = NULL;
	gl_lms.allocated_cap = 0;
	free (gl_lms.lightmap_buffer);
	gl_lms.lightmap_buffer = NULL;
	gl_lms.lightmap_buffer_cap = 0;
	gl_lms.current_lightmap_texture = 0;
	gl_state.lightmap_textures = 0;

	free (r_bmodel_alpha_list);
	r_bmodel_alpha_list = NULL;
	r_bmodel_alpha_count = 0;
	r_bmodel_alpha_cap = 0;

	REFL_Shutdown ();
}
extern void R_SetCacheState( msurface_t *surf );
extern void R_BuildLightMap (msurface_t *surf, byte *dest, int stride);

/*
=============================================================

	BRUSH MODELS

=============================================================
*/

// lightmapped drawing with both texture units
static void GL_RenderLightmappedPoly( msurface_t *surf );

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
void R_DrawTriangleOutlines (void)
{
	int			page, vertnum;
	msurface_t	*surf;
	glpoly_t	*poly;

	if (!gl_showtris->value)
		return;

	qglDisable (GL_TEXTURE_2D);
	qglDisable (GL_DEPTH_TEST);
	qglColor4f (1, 1, 1, 1);

	for (page = 0; page < gl_lms.lightmap_surfaces_cap; page++)
	{
		for (surf = gl_lms.lightmap_surfaces[page]; surf; surf = surf->lightmapchain)
		{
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
	}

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
					ri.Sys_Error (ERR_FATAL, "Consecutive calls to LM_AllocBlock(%d,%d) failed (dynamic)\n", lm_width, lm_height);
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
// surface flag: rebuild the lightmap once on the next draw (cleared when used)
#define SURF_RECACHE	0x100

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
	int flags = surf->texinfo->flags;

	if (flags & (SURF_SKY | SURF_WARP))
		return false;
	if (flags & (SURF_TRANS33 | SURF_TRANS66 | SURF_ALPHA))
		return (flags & SURF_TRANSLIGHT) != 0 || (surf->samples != NULL && surf->styles[0] != 255);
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
	GL_Bind (image->texnum);

	if (surf->flags & SURF_DRAWTURB)
	{
		glpoly_t *tp;
		int tris = 0;
		qboolean fl_sh = false;
		float tint[4];

		// warped: no lightmap, tinted by the texture's lighting colour if it has one
		GL_TexEnv (GL_MODULATE);
		if (mat->differs & RMW_D_RGB)
		{
			tint[0] = inv_intensity * mat->rgb[0];
			tint[1] = inv_intensity * mat->rgb[1];
			tint[2] = inv_intensity * mat->rgb[2];
			tint[3] = 1.0f;
			qglColor4f (tint[0], tint[1], tint[2], 1.0F);
		}
		else
		{
			tint[0] = tint[1] = tint[2] = inv_intensity;
			tint[3] = 1.0f;
			qglColor4f (inv_intensity, inv_intensity, inv_intensity, 1.0F);
		}
		for (tp = surf->polys; tp; tp = tp->next)
			if (tp->numverts >= 3) tris += tp->numverts - 2;
		PROF_COUNT (PROFC_WORLD_TRIS, tris);
		if (!gl_lightmap->value && FL_ActiveCount () > 0)
			fl_sh = FL_BeginSurfShader (0, 0.0f, 0, 1.0f, tint, currententity);
		EmitWaterPolys (surf);
		if (fl_sh)
			FL_EndSurfShader ();
		GL_TexEnv (GL_REPLACE);
		return;
	}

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
		unsigned	block[34 * 34];
		int			lm_width, lm_height;

		lm_width = (surf->extents[0] >> 4) + 1;
		lm_height = (surf->extents[1] >> 4) + 1;

		R_BuildLightMap (surf, (void *)block, lm_width * 4);
		R_SetCacheState (surf);

		GL_Bind (LM_TexNum (surf->lightmaptexturenum));
		qglTexSubImage2D (GL_TEXTURE_2D, 0, surf->light_s, surf->light_t, lm_width, lm_height, GL_LIGHTMAP_FORMAT, GL_UNSIGNED_BYTE, block);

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
R_DrawAlphaSurfaces

Draw water surfaces and windows.
The BSP tree is waled front to back, so unwinding the chain
of alpha_surfaces will draw back to front, giving proper ordering.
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

	//
	// go back to the world matrix
	//
    qglLoadMatrixf (r_world_matrix);

	qglDisable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	qglEnable (GL_BLEND);
	GL_TexEnv( GL_MODULATE );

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
			R_DrawAlphaSurface (group[i], intens);
		qglDepthMask (1);
		qglColorMask (0, 0, 0, 0);
		for (i = 0; i < n; i++)
			for (p = group[i]->polys; p; p = p->chain)
				DrawGLPoly (p);
		qglColorMask (1, 1, 1, 1);
	}

	RC_FlushTrans ();

	for (s=r_alpha_surfaces ; s ; s=s->texturechain)
		R_DrawAlphaSurface (s, intens);

	if (r_bmodel_alpha_count > 0)
	{
		i = 0;
		while (i < r_bmodel_alpha_count)
		{
			entity_t *ent = r_bmodel_alpha_list[i].ent;
			qglPushMatrix ();
			ent->angles[0] = -ent->angles[0];
			ent->angles[2] = -ent->angles[2];
			R_RotateForEntity (ent);
			ent->angles[0] = -ent->angles[0];
			ent->angles[2] = -ent->angles[2];
			currententity = ent;
			while (i < r_bmodel_alpha_count && r_bmodel_alpha_list[i].ent == ent)
			{
				R_DrawAlphaSurface (r_bmodel_alpha_list[i].surf, intens);
				i++;
			}
			qglPopMatrix ();
		}
		r_bmodel_alpha_count = 0;
	}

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

	// the map overlay draws its own water, lit
	if ((surf->flags & SURF_OVERLAY) && OVL_DrawAlpha (surf))
	{
		c_brush_polys++;
		PROF_COUNT (PROFC_ALPHA_SURFS, 1);
		return;
	}

	lit = R_SurfaceIsLit (surf) && surf->lightmaptexturenum > 0 && !(surf->flags & SURF_DRAWTURB) && surf->polys && qglMTexCoord2fSGIS;
	image = R_TextureAnimation (surf->texinfo);

	if (lit)
	{
		int lm_page;
		qboolean is_dynamic = false;
		qboolean fl_sh = false;
		float tint[4];
		float cutoff = 0.0f;
		int cutoff_gequal = 0;

		GL_EnableMultitexture (true);
		lm_page = GL_UpdateSurfaceLightmap (surf, false, &is_dynamic);

		GL_SelectTexture (GL_TEXTURE0_SGIS);
		GL_TexEnv (GL_MODULATE);
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		if (gl_lightmap->value)
			GL_TexEnv (GL_REPLACE);
		else if (gl_lms.internal_format == 4 || gl_lms.internal_format == GL_INTENSITY8)
		{
			GL_TexEnv (GL_COMBINE);
			qglTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_RGB, GL_MODULATE);
			qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_RGB, GL_TEXTURE);
			qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND0_RGB, GL_SRC_COLOR);
			qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE1_RGB, GL_PREVIOUS);
			qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND1_RGB, GL_SRC_COLOR);
			qglTexEnvi (GL_TEXTURE_ENV, GL_COMBINE_ALPHA, GL_REPLACE);
			qglTexEnvi (GL_TEXTURE_ENV, GL_SOURCE0_ALPHA, GL_PREVIOUS);
			qglTexEnvi (GL_TEXTURE_ENV, GL_OPERAND0_ALPHA, GL_SRC_ALPHA);
		}
		else
			GL_TexEnv (GL_MODULATE);

		red = green = blue = 1.0f;
		if (mat->differs & RMW_D_RGB)
		{
			red *= mat->rgb[0];
			green *= mat->rgb[1];
			blue *= mat->rgb[2];
		}

		alpha_tested = (mat->alpha == RMW_ALPHA_MASK);
		if (alpha_tested)
		{
			qglDisable (GL_BLEND);
			qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			qglEnable (GL_BLEND);
			qglColor4f (red, green, blue, 1);
			qglEnable (GL_ALPHA_TEST);
			if (mat->differs & RMW_D_ALPHA)
			{
				qglAlphaFunc (GL_GEQUAL, mat->alpha_value);
				cutoff = mat->alpha_value;
				cutoff_gequal = 1;
			}
			else
				cutoff = 0.60f;
		}
		else
		{
			qglColor4f (red, green, blue, mat->alpha_value);
			qglDepthMask (0);
		}

		tint[0] = red;
		tint[1] = green;
		tint[2] = blue;
		tint[3] = alpha_tested ? 1.0f : mat->alpha_value;
		if (!gl_lightmap->value && FL_ActiveCount () > 0)
			fl_sh = FL_BeginSurfShader (1, cutoff, cutoff_gequal, 1.0f, tint, currententity);

		GL_DrawMultitexturedPolys (surf, image, lm_page);
		c_brush_polys++;
		PROF_COUNT (PROFC_ALPHA_SURFS, 1);
		PROF_COUNT (PROFC_ALPHA_DRAWS, 1);

		if (fl_sh)
			FL_EndSurfShader ();

		if (alpha_tested)
		{
			qglDisable (GL_ALPHA_TEST);
			if (mat->differs & RMW_D_ALPHA)
				qglAlphaFunc (GL_GREATER, 0.60f);
		}
		else
			qglDepthMask (1);
		GL_EnableMultitexture (false);
		GL_TexEnv (GL_MODULATE);
		return;
	}

	GL_Bind (image->texnum);
	c_brush_polys++;
	PROF_COUNT (PROFC_ALPHA_SURFS, 1);
	PROF_COUNT (PROFC_ALPHA_DRAWS, 1);

	red = green = blue = intensity;
	if (mat->differs & RMW_D_RGB)
	{
		red *= mat->rgb[0];
		green *= mat->rgb[1];
		blue *= mat->rgb[2];
	}

	// masked textures are alpha-tested at full opacity; the others blend with the texture's alpha
	alpha_tested = (mat->alpha == RMW_ALPHA_MASK);
	{
		qboolean fl_sh = false;
		float tint[4];
		float cutoff = 0.0f;
		int cutoff_gequal = 0;

		if (alpha_tested)
		{
			qglDisable (GL_BLEND);
			qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			qglEnable (GL_BLEND);
			qglColor4f (red, green, blue, 1);
			qglEnable (GL_ALPHA_TEST);
			if (mat->differs & RMW_D_ALPHA)
			{
				qglAlphaFunc (GL_GEQUAL, mat->alpha_value);
				cutoff = mat->alpha_value;
				cutoff_gequal = 1;
			}
			else
				cutoff = 0.60f;
		}
		else
		{
			qglColor4f (red, green, blue, mat->alpha_value);
			qglDepthMask (0);
		}

		{
			glpoly_t *tp;
			int tris = 0;
			for (tp = surf->polys; tp; tp = (surf->flags & SURF_DRAWTURB) ? tp->next : tp->chain)
				if (tp->numverts >= 3) tris += tp->numverts - 2;
			PROF_COUNT (PROFC_WORLD_TRIS, tris);
		}

		tint[0] = red;
		tint[1] = green;
		tint[2] = blue;
		tint[3] = alpha_tested ? 1.0f : mat->alpha_value;
		if (!gl_lightmap->value && FL_ActiveCount () > 0)
			fl_sh = FL_BeginSurfShader (0, cutoff, cutoff_gequal, 1.0f, tint, currententity);

		if (surf->flags & SURF_DRAWTURB)
			EmitWaterPolys (surf);
		else
			DrawGLPoly (surf->polys);

		if (fl_sh)
			FL_EndSurfShader ();

		if (alpha_tested)
		{
			qglDisable (GL_ALPHA_TEST);
			if (mat->differs & RMW_D_ALPHA)
				qglAlphaFunc (GL_GREATER, 0.60f);
		}
		else
			qglDepthMask (1);
	}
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
		for (texnum = 0, image = gltextures; texnum < numgltextures; texnum++, image++)
		{
			if (!image->registration_sequence || !image->texturechain)
				continue;
			c_visible_textures++;

			for (surf = image->texturechain; surf; surf = surf->texturechain)
				R_RenderBrushPoly (surf);

			image->texturechain = NULL;
		}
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

		for (texnum = 0, image = gltextures; texnum < numgltextures; texnum++, image++)
		{
			if (!image->registration_sequence || !image->texturechain)
				continue;

			for (surf = image->texturechain; surf; surf = surf->texturechain)
				if (surf->flags & SURF_DRAWTURB)
					R_RenderBrushPoly (surf);

			image->texturechain = NULL;
		}
	}

	GL_TexEnv (GL_REPLACE);
}

// goes on the translucent chain rather than being drawn now
qboolean R_SurfaceIsTranslucent (const msurface_t *surf)
{
	return (surf->texinfo->flags & (SURF_TRANS33 | SURF_TRANS66)) || surf->texinfo->wmat->alpha == RMW_ALPHA_BLEND;
}

qboolean R_SurfaceIsAlphaMask (const msurface_t *surf)
{
	return (surf->texinfo->wmat->alpha == RMW_ALPHA_MASK)
		&& !(surf->texinfo->flags & (SURF_SKY | SURF_WARP | SURF_TRANS66))
		&& !(surf->flags & (SURF_DRAWTURB | SURF_DRAWSKY | SURF_OVERLAY));
}

static void R_SubmitAlphaMaskSurface (msurface_t *surf)
{
	const rm_wmat_t	*mat = surf->texinfo->wmat;
	image_t			*image = R_TextureAnimation (surf->texinfo);

	if (!(mat->differs & (RMW_D_ALPHA | RMW_D_RGB | RMW_D_SHADER)) && surf->polys)
	{
		if (R_SurfaceIsLit (surf) && surf->lightmaptexturenum > 0 && !(surf->flags & SURF_DRAWTURB) && qglMTexCoord2fSGIS)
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
		else if (!R_SurfaceIsLit (surf) && !(surf->flags & SURF_DRAWTURB) && qglMTexCoord2fSGIS)
		{
			if (RW_AddAlphaMaskUnlit (surf, image))
			{
				c_brush_polys++;
				PROF_COUNT (PROFC_ALPHA_SURFS, 1);
				return;
			}
		}
	}

	surf->texturechain = r_alpha_surfaces;
	r_alpha_surfaces = surf;
}

static byte	*r_merged_bmodels;
static int	r_merged_bmodels_cap;
static int	r_merged_bmodels_count;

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

	if (!m || !r_worldmodel || m->type != mod_brush || !m->nummodelsurfaces || m->surfaces != r_worldmodel->surfaces)
		return false;
	if (ent->origin[0] || ent->origin[1] || ent->origin[2] ||
		ent->angles[0] || ent->angles[1] || ent->angles[2])
		return false;
	if (ent->flags & (RF_TRANSLUCENT | RF_BEAM | RF_REFL_MAP))
		return false;
	if (ent->renderfx2 & (0x200 | RF2_SURF_ALPHA | RF2_PASSALPHA))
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

		if (!gl_flashblend->value && gl_dynamic->value >= 2 && r_newrefdef.num_dlights > 0)
		{
			int nd = r_newrefdef.num_dlights > MAX_DLIGHTS ? MAX_DLIGHTS : r_newrefdef.num_dlights;

			for (lightnum = 0, light = r_newrefdef.dlights; lightnum < nd; lightnum++, light++)
				R_MarkLights (light, 1 << lightnum, mod->nodes + mod->firstnode);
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
				surf->texturechain = r_alpha_surfaces;
				r_alpha_surfaces = surf;
			}
			else if (qglMTexCoord2fSGIS && !(surf->flags & SURF_DRAWTURB))
			{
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
	qboolean	unlit = (currententity->renderfx2 & 0x200) != 0;
	vec3_t		saved_dlight_org[MAX_DLIGHTS];
	int			saved_dlights = 0;

	// dynamic lights on the model (transformed into bmodel local space, then restored below)
	if (!gl_flashblend->value && gl_dynamic->value >= 2 && r_newrefdef.num_dlights > 0)
	{
		qboolean rotated = (currententity->angles[0] || currententity->angles[1] || currententity->angles[2]);
		vec3_t fwd, right, up, tmp;

		if (rotated)
			AngleVectors (currententity->angles, fwd, right, up);
		saved_dlights = r_newrefdef.num_dlights;
		if (saved_dlights > MAX_DLIGHTS)
			saved_dlights = MAX_DLIGHTS;
		for (lightnum = 0, light = r_newrefdef.dlights; lightnum < saved_dlights; lightnum++, light++)
		{
			VectorCopy (light->origin, saved_dlight_org[lightnum]);
			VectorSubtract (light->origin, currententity->origin, tmp);
			if (rotated)
			{
				light->origin[0] = DotProduct (tmp, fwd);
				light->origin[1] = -DotProduct (tmp, right);
				light->origin[2] = DotProduct (tmp, up);
			}
			else
			{
				VectorCopy (tmp, light->origin);
			}
			R_MarkLights (light, 1 << lightnum, currentmodel->nodes + currentmodel->firstnode);
		}
	}

	surf = &currentmodel->surfaces[currentmodel->firstmodelsurface];

	if (currententity->flags & RF_TRANSLUCENT)
	{
		qglEnable (GL_BLEND);
		qglColor4f (1, 1, 1, 0.25);
		GL_TexEnv (GL_MODULATE);
	}

	if (unlit)
	{
		qglDisable (GL_BLEND);
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		qglEnable (GL_BLEND);
		qglColor4f (gl_state.inverse_intensity, gl_state.inverse_intensity, gl_state.inverse_intensity, 1);
	}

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
				if (currententity->origin[0] || currententity->origin[1] || currententity->origin[2] ||
					currententity->angles[0] || currententity->angles[1] || currententity->angles[2])
				{
					R_QueueBModelAlphaSurface (surf, currententity);
				}
				else
				{
					surf->texturechain = r_alpha_surfaces;
					r_alpha_surfaces = surf;
				}
			}
			else if (qglMTexCoord2fSGIS && !(surf->flags & SURF_DRAWTURB))
			{
				GL_RenderLightmappedPoly (surf);
			}
			else
			{
				GL_EnableMultitexture (false);
				R_RenderBrushPoly (surf);
				GL_EnableMultitexture (true);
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

	for (lightnum = 0; lightnum < saved_dlights; lightnum++)
		VectorCopy (saved_dlight_org[lightnum], r_newrefdef.dlights[lightnum].origin);
}


// the profiled entry point and the drawing it wraps
static void GL_RenderLightmappedPoly( msurface_t *surf );
static void GL_RenderLightmappedPoly_( msurface_t *surf );

// a visible map overlay surface (gl_rovl.c OVL_Draw) takes the branch R_RecursiveWorldNode gives an opaque or blended BSP face
void R_DrawOverlaySurface (msurface_t *surf)
{
	if ( surf->texinfo->wmat->alpha == RMW_ALPHA_BLEND )
	{
		// the overlay's translucent group (sorted, no depth writes); the map's chain only if the group cannot take it
		if ( !OVL_QueueAlpha( surf ) )
		{
			surf->texturechain = r_alpha_surfaces;
			r_alpha_surfaces = surf;
		}
	}
	else
		GL_RenderLightmappedPoly( surf );
}

static void GL_RenderLightmappedPoly( msurface_t *surf )
{
	PROF_BEGIN (PROF_LMPOLY);
	GL_RenderLightmappedPoly_ (surf);
	PROF_END (PROF_LMPOLY);
}

// both texture units: the texture from floats 3-4, the lightmap from floats 5-6; every polygon uses the first one's vertex count
static void GL_DrawMultitexturedPolys (msurface_t *surf, image_t *image, int lm_page)
{
	int			vertnum, numverts = surf->polys->numverts;
	float		*vert;
	glpoly_t	*poly;
	qboolean	fl_sh = false;

	GL_MBind (GL_TEXTURE0_SGIS, image->texnum);
	GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (lm_page));

	if (!GLP_Current () && !gl_lightmap->value && FL_ActiveCount () > 0)
	{
		int use_lm = (R_SurfaceIsLit (surf) && lm_page >= 0 && surf->lightmaptexturenum > 0) ? 1 : 0;
		float alpha = (currententity && (currententity->flags & RF_TRANSLUCENT)) ? 0.25f : 1.0f;
		float twosided = ((surf->texinfo->flags & (SURF_ALPHA | SURF_TRANS33 | SURF_TRANS66))
			|| (currententity && (currententity->flags & RF_TRANSLUCENT))) ? 1.0f : 0.0f;
		float c = use_lm ? 1.0f : gl_state.inverse_intensity;
		float tint[4];

		tint[0] = tint[1] = tint[2] = c;
		tint[3] = alpha;
		fl_sh = FL_BeginSurfShader (use_lm, 0.0f, 0, twosided, tint, currententity);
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
}

// how many dynamic lights touch the surface, for the profiler
static void GL_CountDlights (const msurface_t *surf)
{
	unsigned	lightbits = (unsigned)surf->dlightbits;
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
	static unsigned	block[128 * 128];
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

	style = R_StyleAt (surf, slot);
	if ((style >= 32 || style == 0) && surf->dlightframe != r_framecount)
	{
		// a switched or constant style: refresh the surface's part of its own page
		PROF_BEGIN (PROF_LMBUILD);
		R_BuildLightMap (surf, (void *)block, lm_width * 4);
		R_SetCacheState (surf);
		GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (surf->lightmaptexturenum));
		qglTexSubImage2D (GL_TEXTURE_2D, 0, surf->light_s, surf->light_t, lm_width, lm_height, GL_LIGHTMAP_FORMAT, GL_UNSIGNED_BYTE, block);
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
	qglTexSubImage2D (GL_TEXTURE_2D, 0, surf->light_s, surf->light_t, lm_width, lm_height, GL_LIGHTMAP_FORMAT, GL_UNSIGNED_BYTE, block);
	PROF_END (PROF_LMBUILD);
	PROF_COUNT (PROFC_LM_UPLOADS, 1);
	PROF_COUNT (PROFC_LM_BYTES, lm_width * lm_height * 4);
	return 0;
}

static void GL_RenderLightmappedPoly_( msurface_t *surf )
{
	image_t			*image = R_TextureAnimation (surf->texinfo);
	qboolean		is_dynamic = false;
	int				lm_page;

	// the world shader takes it?
	if (WL_Queue (surf, image))
		return;
	// too large for the CPU lightmap: only the static page can show it
	if ((surf->flags & SURF_OVL_GPU) && (surf->dlightframe == r_framecount || !RW_Plain (surf)))
		return;

	lm_page = GL_UpdateSurfaceLightmap (surf, true, &is_dynamic);

	if (!is_dynamic)
	{
		c_brush_polys++;
		if (RW_Add (surf, image, lm_page))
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

	qglColor3f (1, 1, 1);
	if (gl_lms.lightmap_surfaces)
		memset (gl_lms.lightmap_surfaces, 0, (size_t)gl_lms.lightmap_surfaces_cap * sizeof(msurface_t *));

	// the view origin in the model's own space
	VectorSubtract (r_newrefdef.vieworg, ent->origin, modelorg);
	if (rotated)
	{
		vec3_t	world_org, fwd, right, up;

		VectorCopy (modelorg, world_org);
		AngleVectors (ent->angles, fwd, right, up);
		modelorg[0] = DotProduct (world_org, fwd);
		modelorg[1] = -DotProduct (world_org, right);
		modelorg[2] = DotProduct (world_org, up);
	}

	qglPushMatrix ();
	// R_RotateForEntity turns pitch and roll the other way round for brush models
	ent->angles[0] = -ent->angles[0];
	ent->angles[2] = -ent->angles[2];
	R_RotateForEntity (ent);
	ent->angles[0] = -ent->angles[0];
	ent->angles[2] = -ent->angles[2];

	GL_EnableMultitexture (true);
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	GL_TexEnv (GL_REPLACE);
	GL_SelectTexture (GL_TEXTURE1_SGIS);
	GL_TexEnv (GL_MODULATE);

	R_DrawInlineBModel ();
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
			surf->texturechain = r_alpha_surfaces;
			r_alpha_surfaces = surf;
		}
		else if (qglMTexCoord2fSGIS && !(surf->flags & SURF_DRAWTURB))
		{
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
R_DrawWorld
=============
*/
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
		surf->texturechain = r_alpha_surfaces;
		r_alpha_surfaces = surf;
		return;
	}

	if (qglMTexCoord2fSGIS && !(surf->flags & SURF_DRAWTURB))
	{
		GL_EnableMultitexture (true);
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		GL_TexEnv (GL_REPLACE);
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		GL_TexEnv (gl_lightmap->value ? GL_REPLACE : GL_MODULATE);
		GL_RenderLightmappedPoly_ (surf);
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
	GL_EnableMultitexture (false);
	R_DrawAlphaSurface (surf, gl_state.inverse_intensity);

	currententity = saved_entity;
}

void R_FlushChunkAlphaList (void)
{
}

void R_UpdateStyleRect (msurface_t *surf)
{
	unsigned	block[128 * 128];
	int			lm_width, lm_height, saved_dlightframe;

	if (!surf->samples || surf->lightmaptexturenum <= 0)
		return;
	lm_width = (surf->extents[0] >> 4) + 1;
	lm_height = (surf->extents[1] >> 4) + 1;
	saved_dlightframe = surf->dlightframe;
	if (saved_dlightframe == r_framecount)
		surf->dlightframe = 0;
	R_BuildLightMap (surf, (void *)block, lm_width * 4);
	surf->dlightframe = saved_dlightframe;
	R_SetCacheState (surf);
	GL_MBind (GL_TEXTURE1_SGIS, LM_TexNum (surf->lightmaptexturenum));
	qglTexSubImage2D (GL_TEXTURE_2D, 0, surf->light_s, surf->light_t, lm_width, lm_height, GL_LIGHTMAP_FORMAT, GL_UNSIGNED_BYTE, block);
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

void R_DrawWorld (void)
{
	entity_t	ent;
	entity_t	*saved_entity = currententity;

	r_bmodel_alpha_count = 0;
	r_merged_bmodels_count = 0;
	R_ApplyHideFaces ();
	OVL_Frame ();

	if (!r_drawworld->value)
		return;

	if (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA))
		return;

	if (!R_FogOn ())
		qglDisable (GL_FOG);

	currentmodel = r_worldmodel;

	VectorCopy (r_newrefdef.vieworg, modelorg);
	refl_count = 0;
	AngleVectors (r_newrefdef.viewangles, forward, NULL, NULL);

	// a world "entity" whose frame cycles the animated textures
	memset (&ent, 0, sizeof (ent));
	ent.frame = (int)(r_newrefdef.time * 2);
	currententity = &ent;

	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;

	qglColor3f (1, 1, 1);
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
		GL_EnableMultitexture (true);

		GL_SelectTexture (GL_TEXTURE0_SGIS);
		GL_TexEnv (GL_REPLACE);
		GL_SelectTexture (GL_TEXTURE1_SGIS);
		if (gl_lightmap->value)
			GL_TexEnv (GL_REPLACE);
		else
			GL_TexEnv (GL_MODULATE);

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
	static byte	*fatvis;
	static int	fatvis_cap;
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
		if (need > fatvis_cap)
		{
			byte *p = (byte *)realloc (fatvis, (size_t)need);
			if (!p)
				ri.Sys_Error (ERR_FATAL, "R_MarkLeaves: out of memory");
			fatvis = p;
			fatvis_cap = need;
		}
		memcpy (fatvis, pvs, (r_worldmodel->numleafs + 7) / 8);
		pvs = Mod_ClusterPVS (r_viewcluster2, r_worldmodel);
		numlongs = (r_worldmodel->numleafs + 31) / 32;
		for (i = 0; i < numlongs; i++)
			((int *)fatvis)[i] |= ((int *)pvs)[i];
		pvs = fatvis;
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
						  GL_UNSIGNED_BYTE,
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
					   GL_UNSIGNED_BYTE, 
					   gl_lms.lightmap_buffer );
		if ( ++gl_lms.current_lightmap_texture == STOCK_MAX_LIGHTMAPS && !(kp_extlimits_world && kp_extlimits_world->value != 0) )
			ri.Sys_Error( ERR_DROP, "LM_UploadBlock() - MAX_LIGHTMAPS exceeded\n" );
		LM_EnsurePageCapacity (gl_lms.current_lightmap_texture + 1);
	}
}

// returns a texture number and the position inside it
static qboolean LM_AllocBlock (int w, int h, int *x, int *y)
{
	int		i, j;
	int		best, best2;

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
	int			vertpage;
	float		*vec;
	float		s, t;
	glpoly_t	*poly;
	vec3_t		total;

// reconstruct the polygon
	pedges = currentmodel->edges;
	lnumverts = fa->numedges;
	vertpage = 0;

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
		s = DotProduct (vec, fa->texinfo->vecs[0]) + fa->texinfo->vecs[0][3];
		s -= fa->texturemins[0];
		s += fa->light_s*16;
		s += 8;
		s /= lm_block_w*16; //fa->texinfo->texture->width;

		t = DotProduct (vec, fa->texinfo->vecs[1]) + fa->texinfo->vecs[1][3];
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
		LM_InitBlock();
		if ( !LM_AllocBlock( smax, tmax, &surf->light_s, &surf->light_t ) )
		{
			ri.Sys_Error( ERR_FATAL, "Consecutive calls to LM_AllocBlock(%d,%d) failed\n", smax, tmax );
		}
	}

	LM_EnsurePageCapacity (gl_lms.current_lightmap_texture + 1);
	surf->lightmaptexturenum = gl_lms.current_lightmap_texture;

	base = gl_lms.lightmap_buffer;
	base += (surf->light_t * lm_block_w + surf->light_s) * LIGHTMAP_BYTES;

	R_SetCacheState( surf );
	R_BuildLightMap (surf, base, lm_block_w*LIGHTMAP_BYTES);
}


/*
==================
GL_BeginBuildingLightmaps

==================
*/
void GL_BeginBuildingLightmaps (model_t *model)
{
	static lightstyle_t	neutral_styles[MAX_LIGHTSTYLES];
	int				i;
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
	LM_EnsurePageCapacity (STOCK_MAX_LIGHTMAPS);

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

	GL_EnableMultitexture (true);
	GL_SelectTexture (GL_TEXTURE1_SGIS);

	// neutral styles while the lightmaps are built, so they are not rebuilt when first seen
	for (i = 0; i < MAX_LIGHTSTYLES; i++)
	{
		neutral_styles[i].rgb[0] = 1;
		neutral_styles[i].rgb[1] = 1;
		neutral_styles[i].rgb[2] = 1;
		neutral_styles[i].white = 3;
	}
	r_newrefdef.lightstyles = neutral_styles;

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
	qglTexImage2D (GL_TEXTURE_2D, 0, gl_lms.internal_format, lm_block_w, lm_block_h, 0, GL_LIGHTMAP_FORMAT, GL_UNSIGNED_BYTE, dummy);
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
	OVL_BuildPages (currentmodel);		// the map overlay's lightmap pages follow the BSP's
	GL_EnableMultitexture( false );
	RW_Build (currentmodel);
}

// the combined static texture of a map overlay's lightmap page, made as LM_UploadBlock makes a BSP page
void LM_UploadOverlayPage (int page, int w, int h, const byte *rgba)
{
	LM_EnsurePageCapacity (page + 1);
	GL_Bind( LM_TexNum(page) );
	qglTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	qglTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	qglTexImage2D( GL_TEXTURE_2D, 0, gl_lms.internal_format, w, h, 0, GL_LIGHTMAP_FORMAT, GL_UNSIGNED_BYTE, rgba );
}

