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
// gl_warp.c -- sky and water polygons

#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_core.h"
#include "gl_prof.h"
#include "gl_flashlight.h"

char	skyname[MAX_QPATH];
float	skyrotate;
vec3_t	skyaxis;
image_t	*sky_images[6];

msurface_t	*warpface;

#define	SUBDIVIDE_SIZE	64
//#define	SUBDIVIDE_SIZE	1024

void BoundPoly (int numverts, float *verts, vec3_t mins, vec3_t maxs)
{
	int		i, j;
	float	*v;

	mins[0] = mins[1] = mins[2] = 9999;
	maxs[0] = maxs[1] = maxs[2] = -9999;
	v = verts;
	for (i=0 ; i<numverts ; i++)
		for (j=0 ; j<3 ; j++, v++)
		{
			if (*v < mins[j])
				mins[j] = *v;
			if (*v > maxs[j])
				maxs[j] = *v;
		}
}

void SubdividePolygon (int numverts, float *verts)
{
	int			axis, vertnum, c, nfront, nback;
	vec3_t		mins, maxs, front[64], back[64], centre;
	float		dist[64], split, frac, s, t, sum_s, sum_t;
	float		*vert;
	glpoly_t	*poly;

	if (numverts > 60)
		ri.Sys_Error (ERR_DROP, "numverts = %i", numverts);

	BoundPoly (numverts, verts, mins, maxs);

	for (axis = 0; axis < 3; axis++)
	{
		// the grid line nearest the middle of the polygon on this axis
		split = (mins[axis] + maxs[axis]) * 0.5;
		split = SUBDIVIDE_SIZE * floor (split / SUBDIVIDE_SIZE + 0.5);
		if (maxs[axis] - split < 8 || split - mins[axis] < 8)
			continue;

		for (vertnum = 0, vert = verts + axis; vertnum < numverts; vertnum++, vert += 3)
			dist[vertnum] = *vert - split;

		// close the loop: the first vertex again after the last
		dist[vertnum] = dist[0];
		VectorCopy (verts, (verts + numverts * 3));

		nfront = nback = 0;
		for (vertnum = 0, vert = verts; vertnum < numverts; vertnum++, vert += 3)
		{
			if (dist[vertnum] >= 0)
			{
				VectorCopy (vert, front[nfront]);
				nfront++;
			}
			if (dist[vertnum] <= 0)
			{
				VectorCopy (vert, back[nback]);
				nback++;
			}
			if (dist[vertnum] == 0 || dist[vertnum + 1] == 0)
				continue;
			if ((dist[vertnum] > 0) != (dist[vertnum + 1] > 0))
			{
				// the edge crosses the line: both halves get the crossing point
				frac = dist[vertnum] / (dist[vertnum] - dist[vertnum + 1]);
				for (c = 0; c < 3; c++)
					front[nfront][c] = back[nback][c] = vert[c] + frac * (vert[3 + c] - vert[c]);
				nfront++;
				nback++;
			}
		}

		SubdividePolygon (nfront, front[0]);
		SubdividePolygon (nback, back[0]);
		return;
	}

	// small enough: store it as a fan around an added centre vertex, closed by repeating the first rim vertex
	poly = Hunk_Alloc (sizeof (glpoly_t) + ((numverts - 4) + 2) * VERTEXSIZE * sizeof (float));
	poly->next = warpface->polys;
	warpface->polys = poly;
	poly->numverts = numverts + 2;

	VectorClear (centre);
	sum_s = sum_t = 0;
	for (vertnum = 0; vertnum < numverts; vertnum++, verts += 3)
	{
		VectorCopy (verts, poly->verts[vertnum + 1]);
		s = DotProduct (verts, warpface->texinfo->vecs[0]);
		t = DotProduct (verts, warpface->texinfo->vecs[1]);
		sum_s += s;
		sum_t += t;
		VectorAdd (centre, verts, centre);
		poly->verts[vertnum + 1][3] = s;
		poly->verts[vertnum + 1][4] = t;
	}

	VectorScale (centre, (1.0 / numverts), poly->verts[0]);
	poly->verts[0][3] = sum_s / numverts;
	poly->verts[0][4] = sum_t / numverts;

	memcpy (poly->verts[numverts + 1], poly->verts[1], sizeof (poly->verts[0]));
}

/*
================
GL_SubdivideSurface

Breaks a polygon up along axial 64 unit
boundaries so that turbulent and sky warps
can be done reasonably.
================
*/
void GL_SubdivideSurface (msurface_t *fa)
{
	vec3_t		verts[64];
	int			numverts;
	int			i;
	int			lindex;
	float		*vec;

	warpface = fa;

	//
	// convert edges back to a normal polygon
	//
	numverts = 0;
	for (i=0 ; i<fa->numedges ; i++)
	{
		lindex = loadmodel->surfedges[fa->firstedge + i];

		if (lindex > 0)
			vec = loadmodel->vertexes[loadmodel->edges[lindex].v[0]].position;
		else
			vec = loadmodel->vertexes[loadmodel->edges[-lindex].v[1]].position;
		VectorCopy (vec, verts[numverts]);
		numverts++;
	}

	SubdividePolygon (numverts, verts[0]);
}

//=========================================================



// speed up sin calculations - Ed
float	r_turbsin[] =
{
	#include "warpsin.h"
};
#define TURBSCALE (256.0 / (2 * M_PI))

/* ============================================================================
 * Static Water VBO + GPU Warp Shader + MultiDraw Water Batcher (Ablation 4b)
 * ============================================================================ */

typedef struct
{
	int	first_idx;
	int	num_idx;
} water_span_t;

static glbuf_t		water_vbo;
static glbuf_t		water_ibo;
static const void	*water_surfaces;
static int			water_num_surfaces;
static water_span_t	*water_spans;

static glprog_t		water_prog;
static int			water_prog_built;
static int			water_prog_ok;
static int			water_u_tex = -1;
static int			water_u_tint = -1;
static int			water_u_warp = -1;
static int			water_u_fogon = -1;
static int			water_u_xform = -1;
static fl_uniforms_t water_fl;

static GLsizei		*wb_counts;
static const void	**wb_offsets;
static int			wb_cap;
static int			wb_n;
static int			wb_tris;
static int			wb_surfs;
static int			wb_texnum;
static float		wb_scroll_uv;
static float		wb_tint[4];
static qboolean		wb_translucent;
static const entity_t *wb_ent;
static int			wb_is_flow;

static const char water_warp_vs[] =
	"uniform vec4 u_fl_xform[3];\n"
	"uniform vec4 u_warp;\n"		/* x: scroll/64, y: time */
	"varying vec2 v_st;\n"
	"varying vec3 v_wpos;\n"
	"void main ()\n"
	"{\n"
	"\tgl_Position = ftransform ();\n"
	"\tvec2 st = gl_MultiTexCoord0.xy;\n"
	"\tv_st = st + vec2 (0.0625) * sin (vec2 (st.y * 8.0, st.x * 8.0) + u_warp.y);\n"
	"\tv_st.x += u_warp.x;\n"
	"\tvec4 wp = vec4 (gl_Vertex.xyz, 1.0);\n"
	"\tv_wpos = vec3 (dot (u_fl_xform[0], wp), dot (u_fl_xform[1], wp), dot (u_fl_xform[2], wp));\n"
	"\tfog_vertex (gl_ModelViewMatrix * gl_Vertex);\n"
	"}\n";

static const char water_warp_fs[] =
	"uniform sampler2D u_tex;\n"
	"uniform vec4 u_tint;\n"
	"varying vec2 v_st;\n"
	"varying vec3 v_wpos;\n"
	"void main ()\n"
	"{\n"
	"\tvec4 base = texture2D (u_tex, v_st);\n"
	"\tvec3 lm = u_tint.rgb;\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t{\n"
	"\t\tvec3 fn = cross (dFdx (v_wpos), dFdy (v_wpos));\n"
	"\t\tfloat fnl = length (fn);\n"
	"\t\tvec3 wn = fnl > 1e-6 ? fn / fnl : vec3 (0.0, 0.0, 1.0);\n"
	"\t\tif (dot (wn, u_fl_eye - v_wpos) < 0.0)\n"
	"\t\t\twn = -wn;\n"
	"\t\tfloat base_luma = max (lm.r, max (lm.g, lm.b));\n"
	"\t\tfloat fl_headroom = clamp (1.05 - base_luma * 0.75, 0.22, 1.0);\n"
	"\t\tlm += fl_eval (v_wpos, wn, 1.0) * fl_headroom;\n"
	"\t\tfloat fl_cap = max (1.05, max (u_tint.r, max (u_tint.g, u_tint.b)) * 1.05);\n"
	"\t\tfloat fl_m = max (max (lm.r, lm.g), lm.b);\n"
	"\t\tif (fl_m > fl_cap)\n"
	"\t\t\tlm *= fl_cap / fl_m;\n"
	"\t}\n"
	"\tvec3 out_rgb = base.rgb * lm;\n"
	"\tif (u_fl_count > 0.5)\n"
	"\t\tout_rgb = fl_tonemap (out_rgb);\n"
	"\tgl_FragColor = fog_apply (vec4 (out_rgb, base.a * u_tint.a));\n"
	"}\n";

static qboolean R_WaterEnsureProgram (void)
{
	char vs[4096], fs[20480];

	if (water_prog_built)
		return water_prog_ok ? true : false;
	water_prog_built = 1;
	if (!glcaps.gpu_ok)
		return false;

	Com_sprintf (vs, sizeof(vs), "%s%s", glp_snip_fog_vs, water_warp_vs);
	Com_sprintf (fs, sizeof(fs), "%s%s%s", glp_snip_fog_fs, FL_SnipFS (), water_warp_fs);
	water_prog_ok = GLP_Build (&water_prog, "world_water_warp", vs, fs, "", NULL, 0);
	if (!water_prog_ok)
		return false;

	water_u_tex = GLP_Uniform (&water_prog, "u_tex");
	water_u_tint = GLP_Uniform (&water_prog, "u_tint");
	water_u_warp = GLP_Uniform (&water_prog, "u_warp");
	water_u_fogon = GLP_Uniform (&water_prog, "u_fogon");
	water_u_xform = GLP_Uniform (&water_prog, "u_fl_xform");
	FL_QueryUniforms (&water_prog, &water_fl);
	return true;
}

void R_FreeWaterVBO (void)
{
	GLB_Free (&water_vbo);
	GLB_Free (&water_ibo);
	free (water_spans);
	water_spans = NULL;
	water_surfaces = NULL;
	water_num_surfaces = 0;
	wb_n = 0;
	wb_tris = 0;
	wb_surfs = 0;
}

void R_ShutdownWaterVBO (void)
{
	R_FreeWaterVBO ();
	GLP_Free (&water_prog);
	memset (&water_prog, 0, sizeof(water_prog));
	water_prog_built = 0;
	water_prog_ok = 0;
	free (wb_counts);
	free ((void *)wb_offsets);
	wb_counts = NULL;
	wb_offsets = NULL;
	wb_cap = 0;
}

void R_BuildWaterVBO (model_t *m)
{
	int			i, j, total_verts = 0, total_idx = 0, nsurfs = 0;
	float		*vbuf;
	unsigned	*ibuf;
	int			vpos = 0, ipos = 0;

	R_FreeWaterVBO ();
	if (!m || !m->surfaces || m->numsurfaces <= 0 || !glcaps.gpu_ok)
		return;

	for (i = 0; i < m->numsurfaces; i++)
	{
		const msurface_t *s = &m->surfaces[i];
		const glpoly_t *bp;

		if (!(s->flags & SURF_DRAWTURB) || !s->polys)
			continue;
		for (bp = s->polys; bp; bp = bp->next)
		{
			if (bp->numverts >= 3)
			{
				total_verts += bp->numverts;
				total_idx += (bp->numverts - 2) * 3;
			}
		}
		nsurfs++;
	}

	if (total_verts <= 0 || total_idx <= 0)
		return;

	water_spans = (water_span_t *)R_Calloc ((size_t)m->numsurfaces, sizeof(water_span_t), "R_WaterSpans");
	vbuf = (float *)R_Malloc ((size_t)total_verts * 5u * sizeof(float), "R_WaterVBO");
	ibuf = (unsigned *)R_Malloc ((size_t)total_idx * sizeof(unsigned), "R_WaterIBO");

	for (i = 0; i < m->numsurfaces; i++)
	{
		const msurface_t *s = &m->surfaces[i];
		const glpoly_t *bp;
		int first_i = ipos;

		if (!(s->flags & SURF_DRAWTURB) || !s->polys)
			continue;
		for (bp = s->polys; bp; bp = bp->next)
		{
			const float *v;
			int vbase;

			if (bp->numverts < 3)
				continue;
			vbase = vpos;
			v = bp->verts[0];
			for (j = 0; j < bp->numverts; j++, v += VERTEXSIZE)
			{
				float *dst = vbuf + (size_t)vpos * 5u;
				dst[0] = v[0];
				dst[1] = v[1];
				dst[2] = v[2];
				dst[3] = v[3] * (1.0f / 64.0f);
				dst[4] = v[4] * (1.0f / 64.0f);
				vpos++;
			}
			for (j = 1; j < bp->numverts - 1; j++)
			{
				ibuf[ipos++] = (unsigned)vbase;
				ibuf[ipos++] = (unsigned)(vbase + j);
				ibuf[ipos++] = (unsigned)(vbase + j + 1);
			}
		}
		water_spans[i].first_idx = first_i;
		water_spans[i].num_idx = ipos - first_i;
	}

	GLB_CreateStatic (&water_vbo, GLC_ARRAY_BUFFER, vbuf, vpos * 20);
	GLB_CreateStatic (&water_ibo, GLC_ELEMENT_ARRAY_BUFFER, ibuf, ipos * 4);
	free (vbuf);
	free (ibuf);

	if (water_vbo.id && water_ibo.id)
	{
		water_surfaces = m->surfaces;
		water_num_surfaces = m->numsurfaces;
		R_Printf (PRINT_DEVELOPER, "water VBO: %d surfaces, %d verts, %d tris\n", nsurfs, vpos, ipos / 3);
	}
	else
	{
		R_FreeWaterVBO ();
	}
}

static const water_span_t *R_WaterSpanForSurf (const msurface_t *surf)
{
	int sidx;

	if (!surf || !water_spans || !water_vbo.id || !water_ibo.id)
		return NULL;
	if (!r_worldmodel || water_surfaces != r_worldmodel->surfaces)
		return NULL;
	sidx = (int)(surf - r_worldmodel->surfaces);
	if (sidx < 0 || sidx >= water_num_surfaces)
		return NULL;
	if (water_spans[sidx].num_idx <= 0)
		return NULL;
	return &water_spans[sidx];
}

int R_WaterSurfTris (const msurface_t *surf)
{
	const water_span_t *sp = R_WaterSpanForSurf (surf);

	if (sp)
		return sp->num_idx / 3;
	if (!prof_enabled || !surf)
		return 0;
	{
		const glpoly_t *tp;
		int tris = 0;
		for (tp = surf->polys; tp; tp = tp->next)
			if (tp->numverts >= 3)
				tris += tp->numverts - 2;
		return tris;
	}
}

qboolean R_WaterDrawSurfVBO (msurface_t *surf)
{
	const water_span_t *sp;

	if (r_watervbo && !r_watervbo->value)
		return false;
	sp = R_WaterSpanForSurf (surf);
	if (!sp)
		return false;

	GLV_BindBuffer (GLC_ARRAY_BUFFER, water_vbo.id);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, water_ibo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, 20, (const void *)0);
	if (qglClientActiveTextureARB)
		qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, 20, (const void *)12);
	qglDrawElements (GL_TRIANGLES, sp->num_idx, GL_UNSIGNED_INT, (const void *)(size_t)(sp->first_idx * 4));
	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	return true;
}

static float R_WaterScrollUV (const msurface_t *fa)
{
	if (fa->texinfo->wmat->differs & RMW_D_FLOW)
	{
		double cyc = (double)r_newrefdef.time * (double)fa->texinfo->wmat->flow / 64.0;
		return -(float)(cyc - floor (cyc));
	}
	if (fa->texinfo->wmat->flow != 0)
	{
		double cyc = (double)r_newrefdef.time * 0.5;
		return -(float)(cyc - floor (cyc));
	}
	return 0.0f;
}

void R_WaterBatchBegin (void)
{
	wb_n = 0;
	wb_tris = 0;
	wb_surfs = 0;
}

void R_WaterBatchFlush (void)
{
	float	xform[12];
	float	warp[4];

	if (wb_n <= 0)
		return;

	PROF_COUNT (wb_is_flow ? PROFC_FLOW_POLYS : PROFC_WATER_POLYS, wb_surfs);
	PROF_BEGIN (wb_is_flow ? PROF_FLOWING : PROF_WATER);
	PROF_COUNT (PROFC_WORLD_TRIS, wb_tris);

	FL_BuildBrushXform (wb_ent, xform);
	warp[0] = wb_scroll_uv;
	warp[1] = r_newrefdef.time;
	warp[2] = 0.0f;
	warp[3] = 0.0f;

	GL_SelectTexture (GL_TEXTURE0_SGIS);
	GL_Bind (wb_texnum);

	GLP_Use (&water_prog);
	GLP_Set1i (&water_prog, water_u_tex, 0);
	GLP_Set4fv (&water_prog, water_u_tint, wb_tint);
	GLP_Set4fv (&water_prog, water_u_warp, warp);
	GLP_Set1f (&water_prog, water_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
	GLP_Set4fvN (&water_prog, water_u_xform, 3, xform);
	FL_ApplyUniforms (&water_prog, &water_fl, !gl_lightmap->value ? 1 : 0);

	GLV_BindBuffer (GLC_ARRAY_BUFFER, water_vbo.id);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, water_ibo.id);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglVertexPointer (3, GL_FLOAT, 20, (const void *)0);
	if (qglClientActiveTextureARB)
		qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglTexCoordPointer (2, GL_FLOAT, 20, (const void *)12);

	if (wb_n > 1 && glcaps.multi_draw_elements && qglMultiDrawElements)
	{
		qglMultiDrawElements (GL_TRIANGLES, wb_counts, GL_UNSIGNED_INT, wb_offsets, wb_n);
	}
	else
	{
		int i;
		for (i = 0; i < wb_n; i++)
			qglDrawElements (GL_TRIANGLES, wb_counts[i], GL_UNSIGNED_INT, wb_offsets[i]);
	}

	qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
	qglDisableClientState (GL_VERTEX_ARRAY);
	GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	GLP_Use (NULL);

	PROF_END (wb_is_flow ? PROF_FLOWING : PROF_WATER);
	wb_n = 0;
	wb_tris = 0;
	wb_surfs = 0;
}

qboolean R_WaterBatchAdd (msurface_t *surf, image_t *image, const float tint[4], qboolean is_translucent, const entity_t *ent)
{
	const water_span_t	*sp;
	float				scroll_uv;
	int					is_flow;

	if (r_watervbo && !r_watervbo->value)
		return false;
	if (!surf || !image)
		return false;
	sp = R_WaterSpanForSurf (surf);
	if (!sp || !R_WaterEnsureProgram ())
		return false;

	scroll_uv = R_WaterScrollUV (surf);
	is_flow = (surf->texinfo->flags & SURF_FLOWING) != 0;

	if (wb_n > 0)
	{
		if (wb_texnum != image->texnum
			|| fabsf (wb_scroll_uv - scroll_uv) > 1e-6f
			|| wb_translucent != is_translucent
			|| wb_ent != ent
			|| wb_is_flow != is_flow
			|| wb_tint[0] != tint[0] || wb_tint[1] != tint[1]
			|| wb_tint[2] != tint[2] || wb_tint[3] != tint[3])
		{
			R_WaterBatchFlush ();
		}
	}

	if (wb_n == 0)
	{
		wb_texnum = image->texnum;
		wb_scroll_uv = scroll_uv;
		wb_tint[0] = tint[0];
		wb_tint[1] = tint[1];
		wb_tint[2] = tint[2];
		wb_tint[3] = tint[3];
		wb_translucent = is_translucent;
		wb_ent = ent;
		wb_is_flow = is_flow;
	}

	if (wb_n == wb_cap)
	{
		wb_cap = wb_cap ? wb_cap * 2 : 256;
		wb_counts = (GLsizei *)R_Realloc (wb_counts, (size_t)wb_cap * sizeof(GLsizei), "R_WaterBatchCnt");
		wb_offsets = (const void **)R_Realloc ((void *)wb_offsets, (size_t)wb_cap * sizeof(void *), "R_WaterBatchOff");
	}
	wb_counts[wb_n] = (GLsizei)sp->num_idx;
	wb_offsets[wb_n] = (const void *)(size_t)(sp->first_idx * 4);
	wb_n++;
	wb_tris += sp->num_idx / 3;
	wb_surfs++;
	return true;
}

/*
=============
EmitWaterPolys

Does a water warp on the pre-fragmented glpoly_t chain
=============
*/
static void EmitWaterPolys_ (msurface_t *fa);
void EmitWaterPolys (msurface_t *fa)
{
	int		flow = (fa->texinfo->flags & SURF_FLOWING) != 0;

	PROF_COUNT (flow ? PROFC_FLOW_POLYS : PROFC_WATER_POLYS, 1);
	PROF_BEGIN (flow ? PROF_FLOWING : PROF_WATER);
	EmitWaterPolys_ (fa);
	PROF_END (flow ? PROF_FLOWING : PROF_WATER);
}

static void EmitWaterPolys_ (msurface_t *fa)
{
	glpoly_t	*p, *bp;
	float		*v;
	int			i;
	float		s, t, os, ot;
	float		scroll;
	float		rdt = r_newrefdef.time;

	if ((!r_watervbo || r_watervbo->value != 0.0f) && !GLP_Current () && R_WaterSpanForSurf (fa) && R_WaterEnsureProgram ())
	{
		float tint[4] = { gl_state.inverse_intensity, gl_state.inverse_intensity, gl_state.inverse_intensity, 1.0f };
		float warp[4];
		float xform[12];
		const rm_wmat_t *mat = fa->texinfo->wmat;

		if (mat->differs & RMW_D_RGB)
		{
			tint[0] *= mat->rgb[0];
			tint[1] *= mat->rgb[1];
			tint[2] *= mat->rgb[2];
		}
		FL_BuildBrushXform (NULL, xform);
		warp[0] = R_WaterScrollUV (fa);
		warp[1] = rdt;
		warp[2] = 0.0f;
		warp[3] = 0.0f;

		GLP_Use (&water_prog);
		GLP_Set1i (&water_prog, water_u_tex, 0);
		GLP_Set4fv (&water_prog, water_u_tint, tint);
		GLP_Set4fv (&water_prog, water_u_warp, warp);
		GLP_Set1f (&water_prog, water_u_fogon, GLS_FogOn () ? 1.0f : 0.0f);
		GLP_Set4fvN (&water_prog, water_u_xform, 3, xform);
		FL_ApplyUniforms (&water_prog, &water_fl, !gl_lightmap->value ? 1 : 0);
		R_WaterDrawSurfVBO (fa);
		GLP_Use (NULL);
		return;
	}

	// flow speed: SURF_FLOWING scrolls 64 units every 2 s (32 units per second, the derived value); a texture's .props sets another
	if (fa->texinfo->wmat->differs & RMW_D_FLOW)
	{
		float	cyc = r_newrefdef.time * fa->texinfo->wmat->flow / 64.0f;

		scroll = -64 * (cyc - (int)cyc);
	}
	else if (fa->texinfo->wmat->flow != 0)
		scroll = -64 * ( (r_newrefdef.time*0.5) - (int)(r_newrefdef.time*0.5) );
	else
		scroll = 0;
	for (bp=fa->polys ; bp ; bp=bp->next)
	{
		p = bp;

		qglBegin (GL_TRIANGLE_FAN);
		for (i=0,v=p->verts[0] ; i<p->numverts ; i++, v+=VERTEXSIZE)
		{
			os = v[3];
			ot = v[4];

			// the wave table index is rounded to nearest on every build, as in the original game (not truncated)
			s = os + r_turbsin[Q_ftol( ((ot*0.125+rdt) * TURBSCALE) ) & 255];
			s += scroll;
			s *= (1.0/64);

			t = ot + r_turbsin[Q_ftol( ((os*0.125+rdt) * TURBSCALE) ) & 255];
			t *= (1.0/64);

			qglTexCoord2f (s, t);
			qglVertex3fv (v);
		}
		qglEnd ();
	}
}


//===================================================================


vec3_t	skyclip[6] = {
	{1,1,0},
	{1,-1,0},
	{0,-1,1},
	{0,1,1},
	{1,0,1},
	{-1,0,1} 
};
int	c_sky;

// 1 = s, 2 = t, 3 = 2048
int	st_to_vec[6][3] =
{
	{3,-1,2},
	{-3,1,2},

	{1,3,2},
	{-1,-3,2},

	{-2,-1,3},		// 0 degrees yaw, look straight up
	{2,-1,-3}		// look straight down

//	{-1,2,3},
//	{1,2,-3}
};

// s = [0]/[2], t = [1]/[2]
int	vec_to_st[6][3] =
{
	{-2,3,1},
	{2,3,-1},

	{1,3,2},
	{-1,3,-2},

	{-2,-1,3},
	{-2,1,-3}

//	{-1,2,3},
//	{1,2,-3}
};

float	skymins[2][6], skymaxs[2][6];
float	sky_min, sky_max;

// the component of vec named by a vec_to_st code (1-based axis, negative = negated)
static float SkyComponent (const float *vec, int code)
{
	return code < 0 ? -vec[-code - 1] : vec[code - 1];
}

void DrawSkyPolygon (int nump, vec3_t vecs)
{
	int		vertnum, face;
	vec3_t	dir, absdir;
	float	s, t, depth;
	float	*vert;

	c_sky++;

	// the cube face is the one the polygon's summed direction points at most
	VectorClear (dir);
	for (vertnum = 0, vert = vecs; vertnum < nump; vertnum++, vert += 3)
		VectorAdd (vert, dir, dir);
	absdir[0] = fabs (dir[0]);
	absdir[1] = fabs (dir[1]);
	absdir[2] = fabs (dir[2]);
	if (absdir[0] > absdir[1] && absdir[0] > absdir[2])
		face = dir[0] < 0 ? 1 : 0;
	else if (absdir[1] > absdir[2] && absdir[1] > absdir[0])
		face = dir[1] < 0 ? 3 : 2;
	else
		face = dir[2] < 0 ? 5 : 4;

	// project onto the face and widen its bounds
	for (vertnum = 0, vert = vecs; vertnum < nump; vertnum++, vert += 3)
	{
		depth = SkyComponent (vert, vec_to_st[face][2]);
		if (depth < 0.001)
			continue;
		s = SkyComponent (vert, vec_to_st[face][0]) / depth;
		t = SkyComponent (vert, vec_to_st[face][1]) / depth;

		if (s < skymins[0][face])
			skymins[0][face] = s;
		if (t < skymins[1][face])
			skymins[1][face] = t;
		if (s > skymaxs[0][face])
			skymaxs[0][face] = s;
		if (t > skymaxs[1][face])
			skymaxs[1][face] = t;
	}
}

#define	ON_EPSILON		0.1			// point on plane side epsilon
#define	MAX_CLIP_VERTS	64
void ClipSkyPolygon (int nump, vec3_t vecs, int stage)
{
	float		*plane, *vert;
	qboolean	any_front, any_back;
	float		dist, frac, coord;
	float		dists[MAX_CLIP_VERTS];
	int			sides[MAX_CLIP_VERTS];
	vec3_t		halves[2][MAX_CLIP_VERTS];
	int			half_count[2];
	int			vertnum, c;

	if (nump > MAX_CLIP_VERTS - 2)
		ri.Sys_Error (ERR_DROP, "ClipSkyPolygon: MAX_CLIP_VERTS");
	if (stage == 6)
	{
		// inside one cube face
		DrawSkyPolygon (nump, vecs);
		return;
	}

	any_front = any_back = false;
	plane = skyclip[stage];
	for (vertnum = 0, vert = vecs; vertnum < nump; vertnum++, vert += 3)
	{
		dist = DotProduct (vert, plane);
		if (dist > ON_EPSILON)
		{
			any_front = true;
			sides[vertnum] = SIDE_FRONT;
		}
		else if (dist < -ON_EPSILON)
		{
			any_back = true;
			sides[vertnum] = SIDE_BACK;
		}
		else
			sides[vertnum] = SIDE_ON;
		dists[vertnum] = dist;
	}

	if (!any_front || !any_back)
	{
		// entirely on one side of this plane
		ClipSkyPolygon (nump, vecs, stage + 1);
		return;
	}

	// split it; the first vertex is repeated after the last to close the loop
	sides[vertnum] = sides[0];
	dists[vertnum] = dists[0];
	VectorCopy (vecs, (vecs + (vertnum * 3)));
	half_count[0] = half_count[1] = 0;

	for (vertnum = 0, vert = vecs; vertnum < nump; vertnum++, vert += 3)
	{
		if (sides[vertnum] != SIDE_BACK)
		{
			VectorCopy (vert, halves[0][half_count[0]]);
			half_count[0]++;
		}
		if (sides[vertnum] != SIDE_FRONT)
		{
			VectorCopy (vert, halves[1][half_count[1]]);
			half_count[1]++;
		}

		if (sides[vertnum] == SIDE_ON || sides[vertnum + 1] == SIDE_ON || sides[vertnum + 1] == sides[vertnum])
			continue;

		// the edge crosses the plane: both halves get the crossing point
		frac = dists[vertnum] / (dists[vertnum] - dists[vertnum + 1]);
		for (c = 0; c < 3; c++)
		{
			coord = vert[c] + frac * (vert[c + 3] - vert[c]);
			halves[0][half_count[0]][c] = coord;
			halves[1][half_count[1]][c] = coord;
		}
		half_count[0]++;
		half_count[1]++;
	}

	ClipSkyPolygon (half_count[0], halves[0][0], stage + 1);
	ClipSkyPolygon (half_count[1], halves[1][0], stage + 1);
}

/*
=================
R_AddSkySurface
=================
*/
void R_AddSkySurface (msurface_t *fa)
{
	int			i;
	vec3_t		verts[MAX_CLIP_VERTS];
	glpoly_t	*p;

	// calculate vertex values for sky box
	for (p=fa->polys ; p ; p=p->next)
	{
		for (i=0 ; i<p->numverts ; i++)
		{
			VectorSubtract (p->verts[i], r_origin, verts[i]);
		}
		ClipSkyPolygon (p->numverts, verts[0], 0);
	}
}


/*
==============
R_ClearSkyBox
==============
*/
void R_ClearSkyBox (void)
{
	int		i;

	for (i=0 ; i<6 ; i++)
	{
		skymins[0][i] = skymins[1][i] = 9999;
		skymaxs[0][i] = skymaxs[1][i] = -9999;
	}
}


void MakeSkyVec (float s, float t, int axis)
{
	vec3_t		v, b;
	int			j, k;
	float		dist = R_GetZFar () * ((float)R_SKYSIZE / (float)R_ZFAR);

	b[0] = s * dist;
	b[1] = t * dist;
	b[2] = dist;

	for (j=0 ; j<3 ; j++)
	{
		k = st_to_vec[axis][j];
		if (k < 0)
			v[j] = -b[-k - 1];
		else
			v[j] = b[k - 1];
	}

	// avoid bilerp seam
	s = (s+1)*0.5;
	t = (t+1)*0.5;

	if (s < sky_min)
		s = sky_min;
	else if (s > sky_max)
		s = sky_max;
	if (t < sky_min)
		t = sky_min;
	else if (t > sky_max)
		t = sky_max;

	t = 1.0 - t;
	qglTexCoord2f (s, t);
	qglVertex3fv (v);
}

/*
==============
R_DrawSkyBox
==============
*/
int	skytexorder[6] = {0,2,1,3,4,5};
void R_DrawSkyBox (void)
{
	int		face;

	qglPushMatrix ();
	qglTranslatef (r_origin[0], r_origin[1], r_origin[2]);

	for (face = 0; face < 6; face++)
	{
		// no sky polygon touched this face
		if (skymins[0][face] >= skymaxs[0][face] || skymins[1][face] >= skymaxs[1][face])
			continue;

		GL_Bind (sky_images[skytexorder[face]]->texnum);

		qglBegin (GL_QUADS);
		MakeSkyVec (skymins[0][face], skymins[1][face], face);
		MakeSkyVec (skymins[0][face], skymaxs[1][face], face);
		MakeSkyVec (skymaxs[0][face], skymaxs[1][face], face);
		MakeSkyVec (skymaxs[0][face], skymins[1][face], face);
		qglEnd ();
	}

	qglPopMatrix ();
}


/*
============
R_SetSky
============
*/
// 3dstudio environment map names
char	*suf[6] = {"rt", "bk", "lf", "ft", "up", "dn"};

void R_SetSky (char *name, float rotate, vec3_t axis)
{
	int		face;
	char	path[MAX_QPATH];

	strncpy (skyname, name, sizeof (skyname) - 1);

	for (face = 0; face < 6; face++)
	{
		Com_sprintf (path, sizeof (path), "env/%s%s.tga", skyname, suf[face]);
		sky_images[face] = GL_FindImage (path, it_sky);
		if (!sky_images[face])
			sky_images[face] = r_notexture;
	}

	sky_min = 1.0 / 512;
	sky_max = 511.0 / 512;

	// the window reflections of this sky
	Com_sprintf (path, sizeof (path), "env/%swinrefl.tga", skyname);
	refl_window_image = GL_FindImage (path, it_sky);
	if (!refl_window_image)
		refl_window_image = r_notexture;
}
