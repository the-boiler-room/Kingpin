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
// gl_warp.c -- sky and water polygons

#include "gl_local.h"
#include "gl_prof.h"

extern	model_t	*loadmodel;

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

#if !id386
			s = os + r_turbsin[(int)((ot*0.125+r_newrefdef.time) * TURBSCALE) & 255];
#else
			s = os + r_turbsin[Q_ftol( ((ot*0.125+rdt) * TURBSCALE) ) & 255];
#endif
			s += scroll;
			s *= (1.0/64);

#if !id386
			t = ot + r_turbsin[(int)((os*0.125+rdt) * TURBSCALE) & 255];
#else
			t = ot + r_turbsin[Q_ftol( ((os*0.125+rdt) * TURBSCALE) ) & 255];
#endif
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
	float		dist = R_GetZFar () * (2300.0f / 4096.0f);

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
	int		i, face;
	char	path[MAX_QPATH];
	char	renderer[1000];

	strncpy (skyname, name, sizeof (skyname) - 1);

	for (face = 0; face < 6; face++)
	{
		if (qglColorTableEXT && gl_ext_palettedtexture->value)
		{
			Com_sprintf (path, sizeof (path), "env/%s%s.pcx", skyname, suf[face]);
			sky_images[face] = GL_FindImage (path, (imagetype_t)IT_SKY_PCX);
		}
		else
		{
			Com_sprintf (path, sizeof (path), "env/%s%s.tga", skyname, suf[face]);
			sky_images[face] = GL_FindImage (path, it_sky);
		}
		if (!sky_images[face])
			sky_images[face] = r_notexture;
	}

	sky_min = 1.0 / 512;
	sky_max = 511.0 / 512;

	// the window reflections of this sky; a Riva 128 draws none (the renderer string is compared in lower case)
	strncpy (renderer, gl_config.renderer_string ? gl_config.renderer_string : "", sizeof (renderer) - 1);
	renderer[sizeof (renderer) - 1] = 0;
	for (i = 0; renderer[i]; i++)
		renderer[i] = tolower ((unsigned char)renderer[i]);

	if (!strstr (renderer, "riva 128"))
	{
		Com_sprintf (path, sizeof (path), "env/%swinrefl.tga", skyname);
		refl_window_image = GL_FindImage (path, it_sky);
		if (!refl_window_image)
			refl_window_image = r_notexture;
	}
	else
		refl_window_image = NULL;
}
