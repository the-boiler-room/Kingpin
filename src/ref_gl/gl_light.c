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
// r_light.c

#include "gl_local.h"
#include "gl_prof.h"
#include "gl_bspx.h"

int	r_dlightframecount;

#define	DLIGHT_CUTOFF	64

/*
=============================================================================

DYNAMIC LIGHTS BLEND RENDERING

=============================================================================
*/

void R_RenderDlight (dlight_t *light)
{
	int		i, j;
	float	a;
	vec3_t	v;
	float	rad;

	rad = light->intensity * 0.35;
	PROF_COUNT (PROFC_FLASHBLEND, 1);

	VectorSubtract (light->origin, r_origin, v);
#if 0
	// FIXME?
	if (VectorLength (v) < rad)
	{	// view is inside the dlight
		V_AddBlend (light->color[0], light->color[1], light->color[2], light->intensity * 0.0003, v_blend);
		return;
	}
#endif

	qglBegin (GL_TRIANGLE_FAN);
	qglColor3f (light->color[0]*0.2, light->color[1]*0.2, light->color[2]*0.2);
	for (i=0 ; i<3 ; i++)
		v[i] = light->origin[i] - vpn[i]*rad;
	qglVertex3fv (v);
	qglColor3f (0,0,0);
	for (i=16 ; i>=0 ; i--)
	{
		a = i/16.0 * M_PI*2;
		for (j=0 ; j<3 ; j++)
			v[j] = light->origin[j] + vright[j]*cos(a)*rad
				+ vup[j]*sin(a)*rad;
		qglVertex3fv (v);
	}
	qglEnd ();
}

/*
=============
R_RenderDlights
=============
*/
void R_RenderDlights (void)
{
	int		i;
	dlight_t	*l;

	if (!gl_flashblend->value)
		return;

	r_dlightframecount = r_framecount + 1;	// because the count hasn't
											//  advanced yet for this frame
	qglDepthMask (0);
	qglDisable (GL_TEXTURE_2D);
	qglShadeModel (GL_SMOOTH);
	qglEnable (GL_BLEND);
	qglBlendFunc (GL_ONE, GL_ONE);

	l = r_newrefdef.dlights;
	for (i=0 ; i<r_newrefdef.num_dlights ; i++, l++)
		R_RenderDlight (l);

	qglColor3f (1,1,1);
	qglDisable (GL_BLEND);
	qglEnable (GL_TEXTURE_2D);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	qglDepthMask (1);
}


/*
=============================================================================

DYNAMIC LIGHTS

=============================================================================
*/

// the brush entity whose surfaces are being lit: its surfaces are in its own space, so the lights are brought into it (NULL: the world)
const entity_t	*r_dlight_ent;

/*
=============
R_DlightOrigin

The light's origin in the space of the surfaces being lit: unchanged for the world, else in the brush entity's own space
=============
*/
void R_DlightOrigin (const dlight_t *dlight, vec3_t origin)
{
	if (r_dlight_ent)
		R_BrushEntitySpace (r_dlight_ent, dlight->origin, origin);
	else
		VectorCopy (dlight->origin, origin);
}

/*
=============
R_TexAxisScale

The reciprocal lengths of a surface's lightmap axes (R_LightmapVecs): a distance along an axis in its units, times
this, is the distance in world units (the axes are not unit length on a scaled texture)
=============
*/
void R_TexAxisScale (float (*vecs)[4], float *scale)
{
	vec3_t	axisVec;
	int		axis;
	float	length;

	for (axis = 0; axis < 2; axis++)
	{
		VectorCopy (vecs[axis], axisVec);
		length = VectorLength (axisVec);
		scale[axis] = length > 0 ? 1 / length : 1;
	}
}

#define TEXAXIS_FAR	(1 << 30)

/*
=============
R_TexAxisInt

A position or distance along a texture axis truncated to an int; one beyond the range of an int, or not a
number, gives TEXAXIS_FAR (with its sign), farther than any face's extents or any light's reach
=============
*/
int R_TexAxisInt (double value)
{
	if (value <= -TEXAXIS_FAR)
		return -TEXAXIS_FAR;
	if (!(value < TEXAXIS_FAR))
		return TEXAXIS_FAR;
	return (int)value;
}

/*
=============
R_LightReaches

Whether a light at origin (in the space of the surface) can light the surface: it is on the side the surface
faces (a translucent surface takes light from both sides), and the point of the surface nearest to it is
within the light's radius of the lightmap's rectangle, measured on the texture axes in world units
=============
*/
static qboolean R_LightReaches (const dlight_t *dlight, const vec3_t origin, const msurface_t *surf)
{
	const mtexinfo_t	*texinfo = surf->texinfo;
	float				(*vecs)[4] = R_LightmapVecs (surf);
	float				planeDist, reach, along, scale[2];
	int					axis;
	vec3_t				impact;

	planeDist = DotProduct (origin, surf->plane->normal) - surf->plane->dist;
	if (planeDist != 0 && !(texinfo->flags & (SURF_TRANS33|SURF_TRANS66)) && (planeDist < 0) != ((surf->flags & SURF_PLANEBACK) != 0))
		return false;

	reach = dlight->intensity - fabs (planeDist);
	if (reach <= 0)
		return false;

	for (axis = 0; axis < 3; axis++)
		impact[axis] = origin[axis] - planeDist * surf->plane->normal[axis];
	R_TexAxisScale (vecs, scale);
	for (axis = 0; axis < 2; axis++)
	{
		along = DotProduct (impact, vecs[axis]) + vecs[axis][3] - surf->texturemins[axis];
		if (along * scale[axis] <= -reach || (along - surf->extents[axis]) * scale[axis] >= reach)
			return false;
	}
	return true;
}

/*
=============
R_MarkLights

Flags the surfaces of the nodes the light reaches; origin is the light's origin in the space of the nodes
=============
*/
void R_MarkLights (dlight_t *dlight, const vec3_t origin, unsigned lightBit, mnode_t *node)
{
	cplane_t	*nodePlane;
	float		planeDist;
	msurface_t	*surf;
	int			surfNum;

	if (node->contents != -1)
		return;

	nodePlane = node->plane;
	planeDist = DotProduct (origin, nodePlane->normal) - nodePlane->dist;

	if (planeDist > dlight->intensity)
	{
		R_MarkLights (dlight, origin, lightBit, node->children[0]);
		return;
	}
	if (planeDist < -dlight->intensity)
	{
		R_MarkLights (dlight, origin, lightBit, node->children[1]);
		return;
	}

	// the light spans this node's plane: flag the surfaces on it that it reaches
	surf = r_worldmodel->surfaces + node->firstsurface;
	for (surfNum = 0; surfNum < node->numsurfaces; surfNum++, surf++)
	{
		if (!R_LightReaches (dlight, origin, surf))
			continue;
		if (surf->dlightframe != r_dlightframecount)
		{
			surf->dlightbits = 0;
			surf->dlightframe = r_dlightframecount;
		}
		surf->dlightbits |= lightBit;
	}

	R_MarkLights (dlight, origin, lightBit, node->children[0]);
	R_MarkLights (dlight, origin, lightBit, node->children[1]);
}


/*
=============
R_MarkSegment

Walks a segment through the tree and marks every lit surface on each
node plane it crosses with the given dynamic light bit
=============
*/
int R_MarkSegment (mnode_t *node, float *segStart, float *segEnd, unsigned lightBit, float lightRadius)
{
	float		startDist, endDist, crossFrac;
	int			nearSide;
	cplane_t	*nodePlane;
	vec3_t		crossPoint;
	msurface_t	*surf;
	int			surfNum;

	if (node->contents != -1)
		return -1;

	nodePlane = node->plane;
	startDist = DotProduct (segStart, nodePlane->normal) - nodePlane->dist;
	endDist = DotProduct (segEnd, nodePlane->normal) - nodePlane->dist;
	nearSide = startDist < 0;

	if ((endDist < 0) == nearSide)
		return R_MarkSegment (node->children[nearSide], segStart, segEnd, lightBit, lightRadius);

	crossFrac = startDist / (startDist - endDist);
	crossPoint[0] = segStart[0] + (segEnd[0] - segStart[0]) * crossFrac;
	crossPoint[1] = segStart[1] + (segEnd[1] - segStart[1]) * crossFrac;
	crossPoint[2] = segStart[2] + (segEnd[2] - segStart[2]) * crossFrac;

	// near side first
	R_MarkSegment (node->children[nearSide], segStart, crossPoint, lightBit, lightRadius);

	surf = r_worldmodel->surfaces + node->firstsurface;
	for (surfNum = 0; surfNum < node->numsurfaces; surfNum++, surf++)
	{
		if (surf->flags & (SURF_DRAWTURB|SURF_DRAWSKY))
			continue;
		if (!surf->samples)
			continue;

		if (surf->dlightframe != r_dlightframecount)
		{
			surf->dlightbits = 0;
			surf->dlightframe = r_dlightframecount;
		}
		surf->dlightbits |= lightBit;
	}

	// then the far side
	R_MarkSegment (node->children[!nearSide], crossPoint, segEnd, lightBit, lightRadius);
	return -1;
}

/*
=============
R_MarkLineLight

A line light: marks the surfaces along the line from the start point in
kp_ext[1..3] through the light origin, out to twice that distance
=============
*/
void R_MarkLineLight (dlight_t *dlight, unsigned lightBit)
{
	vec3_t	lineStart, lineEnd;
	int		axis;

	for (axis = 0; axis < 3; axis++)
	{
		lineStart[axis] = dlight->kp_ext[1+axis];
		lineEnd[axis] = lineStart[axis] + 2.0f * (dlight->origin[axis] - lineStart[axis]);
	}

	R_MarkSegment (r_worldmodel->nodes, lineStart, lineEnd, lightBit, dlight->intensity);
}


/*
=============
R_PushDlights
=============
*/
void R_PushDlights (void)
{
	int			lightNum;
	dlight_t	*dlight;

	if (gl_flashblend->value || !R_GLDynamicFull ())
		return;

	// the frame count is advanced only after this, so mark for the next one
	r_dlightframecount = r_framecount + 1;
	PROF_COUNT (PROFC_DLIGHTS, r_newrefdef.num_dlights);

	dlight = r_newrefdef.dlights;
	for (lightNum = 0; lightNum < r_newrefdef.num_dlights; lightNum++, dlight++)
	{
		if (*(int *)&dlight->kp_ext[0])
			R_MarkLineLight (dlight, 1u << lightNum);
		else
			R_MarkLights (dlight, dlight->origin, 1u << lightNum, r_worldmodel->nodes);
	}
}


/*
=============================================================================

LIGHT SAMPLING

=============================================================================
*/

vec3_t			pointcolor;
cplane_t		*lightplane;		// used as shadow plane
vec3_t			lightspot;

// Light paint changes surf->samples. The map's own light is the copy lightsize bytes on, which RecursiveLightPoint reads unless r_lp_paint is set:
// the light of what is seen (the drips' landing light), or what lights a props model (R_LightPoint of a model under models/props/)
int				r_lp_paint;

static byte *LightSamples (const msurface_t *surf)
{
	return r_lp_paint ? surf->samples : surf->samples + r_worldmodel->lightsize;
}

// R_LightPoint for the model being drawn
static int PropsModelDrawn (void)
{
	return currentmodel && !strncmp (currentmodel->name, "models/props/", 13);
}

int RecursiveLightPoint (mnode_t *node, vec3_t segStart, vec3_t segEnd)
{
	float		startDist, endDist, crossFrac;
	int			nearSide;
	cplane_t	*nodePlane;
	vec3_t		crossPoint;
	msurface_t	*surf;
	int			texS, texT, offsetS, offsetT;
	int			surfNum, channel;
	float		(*vecs)[4];
	byte		*sample;
	int			styleNum;
	int			result;

	if (node->contents != -1)
		return -1;		// reached a leaf without meeting a surface

	nodePlane = node->plane;
	startDist = DotProduct (segStart, nodePlane->normal) - nodePlane->dist;
	endDist = DotProduct (segEnd, nodePlane->normal) - nodePlane->dist;
	nearSide = startDist < 0;

	if ((endDist < 0) == nearSide)
		return RecursiveLightPoint (node->children[nearSide], segStart, segEnd);

	crossFrac = startDist / (startDist - endDist);
	crossPoint[0] = segStart[0] + (segEnd[0] - segStart[0]) * crossFrac;
	crossPoint[1] = segStart[1] + (segEnd[1] - segStart[1]) * crossFrac;
	crossPoint[2] = segStart[2] + (segEnd[2] - segStart[2]) * crossFrac;

	// the near side may already hold the answer
	result = RecursiveLightPoint (node->children[nearSide], segStart, crossPoint);
	if (result >= 0)
		return result;

	// otherwise try the surfaces on this node's plane at the crossing point
	VectorCopy (crossPoint, lightspot);
	lightplane = nodePlane;

	surf = r_worldmodel->surfaces + node->firstsurface;
	for (surfNum = 0; surfNum < node->numsurfaces; surfNum++, surf++)
	{
		if (surf->flags&(SURF_DRAWTURB|SURF_DRAWSKY))
			continue;	// these carry no lightmap

		vecs = R_LightmapVecs (surf);

		texS = R_TexAxisInt (DotProduct (crossPoint, vecs[0]) + vecs[0][3]);
		texT = R_TexAxisInt (DotProduct (crossPoint, vecs[1]) + vecs[1][3]);

		if (texS < surf->texturemins[0] || texT < surf->texturemins[1])
			continue;

		offsetS = texS - surf->texturemins[0];
		offsetT = texT - surf->texturemins[1];

		if (offsetS > surf->extents[0] || offsetT > surf->extents[1])
			continue;

		if (!surf->samples)
			return 0;

		offsetS >>= 4;
		offsetT >>= 4;

		VectorCopy (vec3_origin, pointcolor);

		sample = LightSamples (surf) + 3*(offsetT * ((surf->extents[0]>>4)+1) + offsetS);
		for (styleNum = 0; styleNum < MAXLIGHTMAPS && surf->styles[styleNum] != 255; styleNum++)
		{
			vec3_t		styleScale;
			const float	*style_rgb = r_newrefdef.lightstyles
				? r_newrefdef.lightstyles[surf->styles[styleNum]].rgb : NULL;

			for (channel = 0; channel < 3; channel++)
				styleScale[channel] = gl_modulate->value * (style_rgb ? style_rgb[channel] : 1.0f);

			pointcolor[0] += sample[0] * styleScale[0] * (1.0/255);
			pointcolor[1] += sample[1] * styleScale[1] * (1.0/255);
			pointcolor[2] += sample[2] * styleScale[2] * (1.0/255);
			sample += 3*((surf->extents[0]>>4)+1) * ((surf->extents[1]>>4)+1);
		}

		return 1;
	}

	// then the far side
	return RecursiveLightPoint (node->children[!nearSide], crossPoint, segEnd);
}

/*
===============
R_GridLight

The map's light grid at p (LGrid_Sample) for a model being drawn in a view of the world, with the light styles and
gl_modulate as RecursiveLightPoint applies them to a lightmap sample, replaces color; without a grid sample there,
color is left as it is. The light level R_SetLightLevel takes (no model being drawn) stays the floor's.
===============
*/
static void R_GridLight (const vec3_t p, vec3_t color)
{
	lgridlight_t		light;
	const lightstyle_t	*style;
	int					i, channel;

	if (!r_worldmodel || !r_worldmodel->lightgrid || !r_newrefdef.lightstyles || !currentmodel
		|| (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA))
		|| !LGrid_Sample (r_worldmodel->lightgrid, p, &light))
		return;
	VectorClear (color);
	for (i = 0; i < light.count; i++)
	{
		style = &r_newrefdef.lightstyles[light.style[i]];
		for (channel = 0; channel < 3; channel++)
			color[channel] += light.rgb[i][channel] * gl_modulate->value * style->rgb[channel] * (1.0f / 255.0f);
	}
}

/*
===============
R_LightPoint
===============
*/
// model property dlight response: R_DrawMeshModel sets these for a model whose value is not the default; 1 / 0 keep the 1999 formula
int		r_lp_dlights = 1;		// 0: no dynamic lights (the model adds them per vertex in its shader)
float	r_lp_dlscale = 0;		// origin linear N: (intensity - distance) / N instead of * (1.0/256)

void R_LightPoint (vec3_t p, vec3_t color)
{
	vec3_t		end;
	float		r;
	int			lnum;
	dlight_t	*dl;
	vec3_t		dist;
	float		add;
	
	if (!r_worldmodel || !r_worldmodel->lightdata || (r_newrefdef.rdflags & RDF_NOWORLDMODEL) || !r_newrefdef.lightstyles)
	{
		color[0] = color[1] = color[2] = 1.0;
		return;
	}
	
	end[0] = p[0];
	end[1] = p[1];
	end[2] = p[2] - 2048;
	
	r_lp_paint = PropsModelDrawn ();
	r = RecursiveLightPoint (r_worldmodel->nodes, p, end);
	r_lp_paint = 0;
	
	if (r == -1)
	{
		VectorCopy (vec3_origin, color);
	}
	else
	{
		VectorCopy (pointcolor, color);
	}
	R_GridLight (p, color);

	//
	// add dynamic lights
	//
	dl = r_newrefdef.dlights;
	for (lnum=0 ; lnum<((r_lp_dlights && R_GLDynamicFull ()) ? r_newrefdef.num_dlights : 0) ; lnum++, dl++)
	{
		VectorSubtract (p, dl->origin, dist);
		add = dl->intensity - VectorLength(dist);
		if (r_lp_dlscale)
			add /= r_lp_dlscale;
		else
			add *= (1.0/256);
		if (add > 0)
		{
			VectorMA (color, add, dl->color, color);
		}
	}

	VectorScale (color, gl_modulate->value, color);
}


/*
===============
R_LightPointGround

The world light colour under p: the lightmap sample (with its light styles) where a line straight down for depth units first
meets a lit surface, without dynamic lights. White when the map has no lighting, the line hits nothing, or the
view draws no world (a model on the HUD or in a menu, which has no light styles).
===============
*/
void R_LightPointGround (vec3_t p, float depth, vec3_t color)
{
	vec3_t		end, saved_spot;
	cplane_t	*saved_plane = lightplane;
	int			r;

	if (!r_worldmodel || !r_worldmodel->lightdata || (r_newrefdef.rdflags & (RDF_NOWORLDMODEL | RDF_NOWORLDMODELALPHA)) || !r_newrefdef.lightstyles)
	{
		color[0] = color[1] = color[2] = 1.0f;
		return;
	}
	VectorCopy (lightspot, saved_spot);
	VectorSet (end, p[0], p[1], p[2] - depth);
	r_lp_paint = PropsModelDrawn ();
	r = RecursiveLightPoint (r_worldmodel->nodes, p, end);
	r_lp_paint = 0;
	if (r == -1)
		color[0] = color[1] = color[2] = 1.0f;
	else
		VectorCopy (pointcolor, color);
	R_GridLight (p, color);
	VectorCopy (saved_spot, lightspot);		// the shadow's ground point belongs to R_LightPoint
	lightplane = saved_plane;
}


/*
=============================================================================

KPX EFFECT LIGHTING

Blood particles and decals, armor puffs and dollar bills take the light of the place they are in: the world lightmap
where a short line from the effect meets a surface (a decal's own wall / floor along its normal, else straight down),
plus the dynamic lights and the projected flashlights evaluated at the effect itself. Unlike R_LightPoint the dynamic
lights are never measured from currententity's origin, and the lightmap is sampled with currententity cleared.
=============================================================================
*/

#define FXL_FLOOR		0.10f		// ambient floor: an effect in a black corner stays readable
#define FXL_CAP			1.35f		// brightest channel after lights and flashlights
#define FXL_MISS		0.50f		// the line met nothing (open sky above the void): a neutral grey
#define FXL_CACHE		1024		// per-frame grid cache of the lightmap part for free-flying effects (16-unit cells)

typedef struct
{
	int		frame;
	int		key[3];
	vec3_t	rgb;
} fxl_cell_t;

static fxl_cell_t	fxl_cache[FXL_CACHE];

static qboolean R_FXWorldLit (void)
{
	return r_worldmodel && r_worldmodel->lightdata && r_worldmodel->nodes
		&& !(r_newrefdef.rdflags & RDF_NOWORLDMODEL) && r_newrefdef.lightstyles;
}

// one lightmap line: 1 and out set when it meets a lit (or sample-less) surface, 0 when it meets nothing
static int R_FXTraceLight (const vec3_t start, const vec3_t end, vec3_t out)
{
	vec3_t		s, e;
	int			r;

	VectorCopy (start, s);
	VectorCopy (end, e);
	r = RecursiveLightPoint (r_worldmodel->nodes, s, e);
	if (r < 0)
		return 0;
	if (r == 0)
		out[0] = out[1] = out[2] = 1.0f;	// a surface without samples (full-bright)
	else
		VectorCopy (pointcolor, out);
	return 1;
}

void R_LightPointFXStatic (const vec3_t pos, const vec3_t normal, vec3_t out_rgb)
{
	vec3_t		start, end, saved_spot;
	cplane_t	*saved_plane;
	entity_t	*saved_ent;
	int			hit = 0;

	if (!R_FXWorldLit ())
	{
		out_rgb[0] = out_rgb[1] = out_rgb[2] = 1.0f;
		return;
	}

	saved_ent = currententity;
	saved_plane = lightplane;
	VectorCopy (lightspot, saved_spot);
	currententity = NULL;

	if (normal && (normal[0] || normal[1] || normal[2]))
	{
		// the wall / floor the decal lies on: just in front of it, into it
		VectorMA ((float *)pos, 2.0f, (float *)normal, start);
		VectorMA ((float *)pos, -32.0f, (float *)normal, end);
		hit = R_FXTraceLight (start, end, out_rgb);
		if (!hit)
		{
			// the normal faces away from the surface it was given for
			VectorMA ((float *)pos, -2.0f, (float *)normal, start);
			VectorMA ((float *)pos, 32.0f, (float *)normal, end);
			hit = R_FXTraceLight (start, end, out_rgb);
		}
	}
	if (!hit)
	{
		VectorCopy (pos, start);
		VectorSet (end, pos[0], pos[1], pos[2] - 2048.0f);
		hit = R_FXTraceLight (start, end, out_rgb);
	}
	if (!hit)
		out_rgb[0] = out_rgb[1] = out_rgb[2] = FXL_MISS;

	currententity = saved_ent;
	VectorCopy (saved_spot, lightspot);
	lightplane = saved_plane;
}

void R_LightPointFXDynamic (const vec3_t pos, const vec3_t normal, vec3_t inout_rgb)
{
	vec3_t		fl;
	int			lnum;

	if (r_newrefdef.rdflags & RDF_NOWORLDMODEL)
		return;

	if (R_GLDynamicFull () && r_newrefdef.dlights)
	{
		dlight_t	*dl = r_newrefdef.dlights;

		for (lnum = 0; lnum < r_newrefdef.num_dlights; lnum++, dl++)
		{
			vec3_t	to_light;
			float	dist, add;

			VectorSubtract (dl->origin, pos, to_light);
			dist = VectorLength (to_light);
			add = (dl->intensity - dist) * (1.0f / 256.0f);
			if (add <= 0)
				continue;
			if (normal && dist > 0.5f)
			{
				// a decal facing away from the light gets less of it (never none: the light spills round)
				float	facing = DotProduct (to_light, normal) / dist;

				add *= 0.35f + 0.65f * (facing > 0 ? facing : 0);
			}
			add *= gl_modulate->value;
			VectorMA (inout_rgb, add, dl->color, inout_rgb);
		}
	}

	FL_EvalPointN (pos, normal, fl);
	VectorAdd (inout_rgb, fl, inout_rgb);
}

void R_LightFXFinish (vec3_t rgb)
{
	float	brightest;
	int		c;

	brightest = rgb[0];
	if (rgb[1] > brightest)
		brightest = rgb[1];
	if (rgb[2] > brightest)
		brightest = rgb[2];
	if (brightest > FXL_CAP)
		VectorScale (rgb, FXL_CAP / brightest, rgb);		// keeps the light's hue
	for (c = 0; c < 3; c++)
		if (rgb[c] < FXL_FLOOR)
			rgb[c] = FXL_FLOOR;
}

void R_LightPointFX (const vec3_t pos, const vec3_t normal, vec3_t out_rgb)
{
	if (!normal && R_FXWorldLit ())
	{
		// free-flying effects share the lightmap sample of their 16-unit cell for the frame
		int			key[3];
		unsigned	hash;
		fxl_cell_t	*cell;

		key[0] = (int)floor (pos[0] * (1.0f / 16.0f));
		key[1] = (int)floor (pos[1] * (1.0f / 16.0f));
		key[2] = (int)floor (pos[2] * (1.0f / 16.0f));
		hash = ((unsigned)key[0] * 73856093u ^ (unsigned)key[1] * 19349663u ^ (unsigned)key[2] * 83492791u) & (FXL_CACHE - 1);
		cell = &fxl_cache[hash];
		if (cell->frame != r_framecount || cell->key[0] != key[0] || cell->key[1] != key[1] || cell->key[2] != key[2])
		{
			R_LightPointFXStatic (pos, NULL, cell->rgb);
			cell->frame = r_framecount;
			cell->key[0] = key[0];
			cell->key[1] = key[1];
			cell->key[2] = key[2];
		}
		VectorCopy (cell->rgb, out_rgb);
	}
	else
		R_LightPointFXStatic (pos, normal, out_rgb);

	R_LightPointFXDynamic (pos, normal, out_rgb);
	R_LightFXFinish (out_rgb);
}


//===================================================================

static float	*s_blocklights;
static int		s_lightroom;		// luxels currently allocated (3 floats per luxel)

static float *R_LightBlock (int size)
{
	if (size > s_lightroom)
	{
		s_blocklights = (float *)R_Realloc (s_blocklights, (size_t)size * 3 * sizeof(float), "R_LightBlock");
		s_lightroom = size;
	}
	return s_blocklights;
}

void R_FreeLightBlock (void)
{
	free (s_blocklights);
	s_blocklights = NULL;
	s_lightroom = 0;
}

// a distance along a lightmap axis (R_LightmapVecs) in world units (scale from R_TexAxisScale), truncated; under 16
// units on the axis (one luxel) it is never made longer
static int DlightAxisDist (float dist, float scale)
{
	double	d = fabs (dist);

	if (d >= 16 || scale < 1)
		d *= scale;
	return R_TexAxisInt (d);
}

/*
===============
R_AddDynamicLights
===============
*/
void R_AddDynamicLights (msurface_t *surf)
{
	int			lightNum, channel;
	int			distS, distT;
	float		planeDist, planeRadius, sampleDist, falloff, sum;
	vec3_t		impact, impactST;
	int			sampleS, sampleT;
	int			axis;
	int			sampleW, sampleH;
	float		(*vecs)[4];
	dlight_t	*dlight;
	float		*block;
	float		posS, posT;
	float		axisScale[2];
	vec3_t		lightOrigin;
	qboolean	darkening;

	if (RW_NoDlights (surf->texinfo))
	{
		PROF_COUNT (PROFC_SPEC_SURFS, 1);
		return;
	}

	sampleW = (surf->extents[0]>>4)+1;
	sampleH = (surf->extents[1]>>4)+1;
	if (!s_blocklights || sampleW <= 0 || sampleH <= 0 || sampleW > s_lightroom / sampleH)
		return;
	vecs = R_LightmapVecs (surf);
	R_TexAxisScale (vecs, axisScale);

	for (lightNum = 0; lightNum < r_newrefdef.num_dlights; lightNum++)
	{
		if (!(surf->dlightbits & (1u << lightNum)))
			continue;		// this light was not marked on the surface

		dlight = &r_newrefdef.dlights[lightNum];
		R_DlightOrigin (dlight, lightOrigin);
		planeDist = DotProduct (lightOrigin, surf->plane->normal) - surf->plane->dist;
		// the light's remaining radius where it meets the plane
		planeRadius = dlight->intensity - fabs (planeDist);
		if (planeRadius < 0)
			continue;

		darkening = (dlight->color[0] < 0 || dlight->color[1] < 0 || dlight->color[2] < 0);

		for (axis = 0; axis < 3; axis++)
			impact[axis] = lightOrigin[axis] - surf->plane->normal[axis]*planeDist;

		impactST[0] = DotProduct (impact, vecs[0]) + vecs[0][3] - surf->texturemins[0];
		impactST[1] = DotProduct (impact, vecs[1]) + vecs[1][3] - surf->texturemins[1];

		block = s_blocklights;
		for (sampleT = 0, posT = 0; sampleT < sampleH; sampleT++, posT += 16)
		{
			distT = DlightAxisDist (impactST[1] - posT, axisScale[1]);

			for (sampleS = 0, posS = 0; sampleS < sampleW; sampleS++, posS += 16, block += 3)
			{
				distS = DlightAxisDist (impactST[0] - posS, axisScale[0]);

				// cheap distance estimate: the larger axis plus half the smaller
				if (distS > distT)
					sampleDist = distS + (distT>>1);
				else
					sampleDist = distT + (distS>>1);

				if (sampleDist >= planeRadius)
					continue;

				falloff = (planeRadius - sampleDist) / planeRadius;
				falloff *= falloff;

				if (!darkening)
				{
					for (channel = 0; channel < 3; channel++)
					{
						sum = block[channel] + falloff * dlight->color[channel] * 255;
						if (sum < 255)
							block[channel] = (float)(int)sum;
						else
							block[channel] = 255;
					}
				}
				else
				{
					// darkening light: take away a share of what is there,
					// keeping the low 8 bits of the truncated amount
					for (channel = 0; channel < 3; channel++)
					{
						byte	removed = (byte)(int)(-dlight->color[channel] * block[channel] * falloff);

						block[channel] -= removed;
					}
				}
			}
		}
	}
}


/*
** R_SetCacheState
*/
void R_SetCacheState( msurface_t *surf )
{
	int maps;

	for (maps = 0 ; maps < MAXLIGHTMAPS && surf->styles[maps] != 255 ;
		 maps++)
	{
		surf->cached_light[maps] = r_newrefdef.lightstyles[surf->styles[maps]].white;
	}
}

#define R_LIGHT_MAX		16777216.0f

/*
===============
R_LightValue

One channel of a combined light as an integer: negative, zero and NaN give 0, and a value past
R_LIGHT_MAX is held there, so that every platform draws it fully bright (past the int range the
conversion differs per platform)
===============
*/
static int R_LightValue (float v)
{
	if (!(v > 0))
		return 0;
	if (v > R_LIGHT_MAX)
		return (int)R_LIGHT_MAX;
	return Q_ftol (v);
}

/*
===============
R_BuildLightMap

Combine and scale multiple lightmaps into the floating format in blocklights
===============
*/
void R_BuildLightMap (msurface_t *surf, byte *dest, int stride)
{
	int			smax, tmax;
	int			r, g, b, a, max;
	int			i, j, size;
	byte		*lightmap;
	float		scale[4];
	int			nummaps;
	float		*bl;
	int monolightmap;

	if ( surf->texinfo->flags & SURF_NOLIGHTMAP )
		ri.Sys_Error (ERR_DROP, "R_BuildLightMap called for non-lit surface");

	smax = (surf->extents[0]>>4)+1;
	tmax = (surf->extents[1]>>4)+1;
	if (smax <= 0 || tmax <= 0 || !BSPX_CountFits (smax, tmax) || !BSPX_CountFits (smax * tmax, 12))
		ri.Sys_Error (ERR_DROP, "Bad s_blocklights size");
	size = smax*tmax;
	R_LightBlock (size);

// set to full bright if no light data
	if (!surf->samples)
	{
		for (i=0 ; i<size*3 ; i++)
			s_blocklights[i] = 255;
		goto store;
	}

	// count the # of maps
	for ( nummaps = 0 ; nummaps < MAXLIGHTMAPS && surf->styles[nummaps] != 255 ;
		 nummaps++)
		;

	lightmap = surf->samples;

	// add all the lightmaps
	if ( nummaps == 1 )
	{
		int maps;

		for (maps = 0 ; maps < MAXLIGHTMAPS && surf->styles[maps] != 255 ;
			 maps++)
		{
			bl = s_blocklights;

			for (i=0 ; i<3 ; i++)
				scale[i] = gl_modulate->value*r_newrefdef.lightstyles[surf->styles[maps]].rgb[i];

			if ( scale[0] == 1.0F &&
				 scale[1] == 1.0F &&
				 scale[2] == 1.0F )
			{
				for (i=0 ; i<size ; i++, bl+=3)
				{
					bl[0] = lightmap[i*3+0];
					bl[1] = lightmap[i*3+1];
					bl[2] = lightmap[i*3+2];
				}
			}
			else
			{
				for (i=0 ; i<size ; i++, bl+=3)
				{
					bl[0] = lightmap[i*3+0] * scale[0];
					bl[1] = lightmap[i*3+1] * scale[1];
					bl[2] = lightmap[i*3+2] * scale[2];
				}
			}
			lightmap += size*3;		// skip to next lightmap
		}
	}
	else
	{
		int maps;

		memset( s_blocklights, 0, sizeof( float ) * (size_t)size * 3 );

		for (maps = 0 ; maps < MAXLIGHTMAPS && surf->styles[maps] != 255 ;
			 maps++)
		{
			bl = s_blocklights;

			for (i=0 ; i<3 ; i++)
				scale[i] = gl_modulate->value*r_newrefdef.lightstyles[surf->styles[maps]].rgb[i];

			if ( scale[0] == 1.0F &&
				 scale[1] == 1.0F &&
				 scale[2] == 1.0F )
			{
				for (i=0 ; i<size ; i++, bl+=3 )
				{
					bl[0] += lightmap[i*3+0];
					bl[1] += lightmap[i*3+1];
					bl[2] += lightmap[i*3+2];
				}
			}
			else
			{
				for (i=0 ; i<size ; i++, bl+=3)
				{
					bl[0] += lightmap[i*3+0] * scale[0];
					bl[1] += lightmap[i*3+1] * scale[1];
					bl[2] += lightmap[i*3+2] * scale[2];
				}
			}
			lightmap += size*3;		// skip to next lightmap
		}
	}

// add all the dynamic lights
	if (surf->dlightframe == r_framecount && R_GLDynamicFull ())
		R_AddDynamicLights (surf);

// put into texture format (blue, green, red, alpha: GL_LIGHTMAP_FORMAT)
store:
	stride -= (smax<<2);
	bl = s_blocklights;

	monolightmap = gl_monolightmap->string[0];

	if ( monolightmap == '0' )
	{
		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = R_LightValue (bl[0]);
				g = R_LightValue (bl[1]);
				b = R_LightValue (bl[2]);

				/*
				** determine the brightest of the three color components
				*/
				if (r > g)
					max = r;
				else
					max = g;
				if (b > max)
					max = b;

				/*
				** alpha is ONLY used for the mono lightmap case.  For this reason
				** we set it to the brightest of the color components so that 
				** things don't get too dim.
				*/
				a = max;

				/*
				** rescale all the color components if the intensity of the greatest
				** channel exceeds 1.0
				*/
				if (max > 255)
				{
					float t = 255.0F / max;

					r = r*t;
					g = g*t;
					b = b*t;
					a = a*t;
				}

				dest[0] = b;
				dest[1] = g;
				dest[2] = r;
				dest[3] = a;

				bl += 3;
				dest += 4;
			}
		}
	}
	else
	{
		for (i=0 ; i<tmax ; i++, dest += stride)
		{
			for (j=0 ; j<smax ; j++)
			{
				r = R_LightValue (bl[0]);
				g = R_LightValue (bl[1]);
				b = R_LightValue (bl[2]);

				/*
				** determine the brightest of the three color components
				*/
				if (r > g)
					max = r;
				else
					max = g;
				if (b > max)
					max = b;

				/*
				** alpha is ONLY used for the mono lightmap case.  For this reason
				** we set it to the brightest of the color components so that 
				** things don't get too dim.
				*/
				a = max;

				/*
				** rescale all the color components if the intensity of the greatest
				** channel exceeds 1.0
				*/
				if (max > 255)
				{
					float t = 255.0F / max;

					r = r*t;
					g = g*t;
					b = b*t;
					a = a*t;
				}

				/*
				** So if we are doing alpha lightmaps we need to set the R, G, and B
				** components to 0 and we need to set alpha to 1-alpha.
				*/
				switch ( monolightmap )
				{
				case 'L':
				case 'I':
					r = a;
					g = b = 0;
					break;
				case 'C':
					// try faking colored lighting
					a = 255 - ((r+g+b)/3);
					r *= a/255.0;
					g *= a/255.0;
					b *= a/255.0;
					break;
				case 'A':
				default:
					r = g = b = 0;
					a = 255 - a;
					break;
				}

				dest[0] = b;
				dest[1] = g;
				dest[2] = r;
				dest[3] = a;

				bl += 3;
				dest += 4;
			}
		}
	}
}


/*
===============
R_BurnPickColor_f

Samples the lightmap colour of the world surface in front of the view and
stores it as the current paint colour
===============
*/
void R_BurnPickColor_f (void)
{
	vec3_t	viewForward, traceEnd;
	int		channel;

	AngleVectors (r_newrefdef.viewangles, viewForward, NULL, NULL);
	VectorMA (r_newrefdef.vieworg, 8000, viewForward, traceEnd);

	if (RecursiveLightPoint (r_worldmodel->nodes, r_newrefdef.vieworg, traceEnd) == -1)
	{
		ri.Con_Printf (PRINT_ALL, "Couldn't find a color\n");
		return;
	}

	for (channel = 0; channel < 3; channel++)
	{
		if (pointcolor[channel] < 0)
			pointcolor[channel] = 0;
		else if (pointcolor[channel] > 1)
			pointcolor[channel] = 1;
	}

	ri.Cvar_SetValue ("burn_r", pointcolor[0]);
	ri.Cvar_SetValue ("burn_g", pointcolor[1]);
	ri.Cvar_SetValue ("burn_b", pointcolor[2]);
}


/*
=============================================================================

MODEL VERTEX INTERPOLATION

=============================================================================
*/

void GL_LerpVerts (int numVerts, dtrivertx_t *curVert, dtrivertx_t *oldVert, dtrivertx_t *normalVerts, float *outXyz, float *translate, float *curScale, float *oldScale, int reserved1, int reserved2)
{
	int		vertNum;

	if (currententity->flags & RF_SHELL_MASK)
	{
		for (vertNum = 0; vertNum < numVerts; vertNum++, curVert++, oldVert++, outXyz += 4)
		{
			float	*normal = r_avertexnormals[normalVerts[vertNum].lightnormalindex];

			outXyz[0] = curVert->v[0]*curScale[0] + oldVert->v[0]*oldScale[0] + translate[0] + normal[0] * POWERSUIT_SCALE;
			outXyz[1] = curVert->v[1]*curScale[1] + oldVert->v[1]*oldScale[1] + translate[1] + normal[1] * POWERSUIT_SCALE;
			outXyz[2] = curVert->v[2]*curScale[2] + oldVert->v[2]*oldScale[2] + translate[2] + normal[2] * POWERSUIT_SCALE;
		}
	}
	else
	{
		for (vertNum = 0; vertNum < numVerts; vertNum++, curVert++, oldVert++, outXyz += 4)
		{
			outXyz[0] = curVert->v[0]*curScale[0] + oldVert->v[0]*oldScale[0] + translate[0];
			outXyz[1] = curVert->v[1]*curScale[1] + oldVert->v[1]*oldScale[1] + translate[1];
			outXyz[2] = curVert->v[2]*curScale[2] + oldVert->v[2]*oldScale[2] + translate[2];
		}
	}
}


void GL_LerpVerts_SameFrame (int numVerts, byte *frameVerts, float *outXyz, float *translate, float *frameScale, int reserved1, int reserved2)
{
	static const float	zero_normal[3] = { 0, 0, 0 };
	int			vertNum;
	byte		*vert;

	if (currententity->flags & RF_SHELL_MASK)
	{
		for (vertNum = 0, vert = frameVerts; vertNum < numVerts; vertNum++, vert += 4, outXyz += 4)
		{
			const float	*normal = zero_normal;
			int			normalVert = 2 * vertNum;

			// output vertex n is pushed out along the normal of frame vertex 2n
			if (normalVert < numVerts && frameVerts[normalVert * 4 + 3] < NUMVERTEXNORMALS)
				normal = r_avertexnormals[frameVerts[normalVert * 4 + 3]];

			outXyz[0] = vert[0]*frameScale[0] + translate[0] + normal[0] * POWERSUIT_SCALE;
			outXyz[1] = vert[1]*frameScale[1] + translate[1] + normal[1] * POWERSUIT_SCALE;
			outXyz[2] = vert[2]*frameScale[2] + translate[2] + normal[2] * POWERSUIT_SCALE;
		}
	}
	else
	{
		for (vertNum = 0, vert = frameVerts; vertNum < numVerts; vertNum++, vert += 4, outXyz += 4)
		{
			outXyz[0] = vert[0]*frameScale[0] + translate[0];
			outXyz[1] = vert[1]*frameScale[1] + translate[1];
			outXyz[2] = vert[2]*frameScale[2] + translate[2];
		}
	}
}
