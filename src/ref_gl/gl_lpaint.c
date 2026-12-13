/*
gl_lpaint.c -- light paint: patches of light painted into the world lightmaps

Copyright (C) 2026 The kp-refgl contributors

This program is free software; you can redistribute it and/or modify it under the terms of the GNU
General Public License as published by the Free Software Foundation; either version 2 of the License,
or (at your option) any later version. See LICENSE.
*/

#include "gl_local.h"
#include "gl_prof.h"
#include "gl_rmodel.h"
#include "gl_core.h"
#include "gl_rmgpu.h"

extern model_t	*loadmodel;		// the brush model being loaded (gl_model.c)

/*
===============
LP_PaintSurface

Paints light into (or out of) the stored lightmap of a surface around the
point of the source projected onto it
===============
*/
void LP_PaintSurface (lightpaint_t *paint, msurface_t *surf, float planeDist)
{
	int			sampleW, sampleH, styleSize;
	int			sampleS, sampleT, channel, styleNum;
	int			distS, distT, sampleDist;
	float		posS, posT, scaleS, scaleT;
	float		brightness, sum;
	vec3_t		impact, impactST;
	mtexinfo_t	*texinfo;
	byte		*styleMap, *texel, *origStyleMap, *origTexel;
	int			axis;

	if (!surf->samples)
		return;

	sampleW = (surf->extents[0]>>4)+1;
	sampleH = (surf->extents[1]>>4)+1;
	styleSize = sampleW*sampleH;
	texinfo = surf->texinfo;

	scaleS = VectorLength (texinfo->vecs[0]);
	scaleT = VectorLength (texinfo->vecs[1]);
	if (scaleS < 0.001f)
		scaleS = 1.0f;
	if (scaleT < 0.001f)
		scaleT = 1.0f;

	for (axis = 0; axis < 3; axis++)
		impact[axis] = paint->origin[axis] - surf->plane->normal[axis]*planeDist;

	impactST[0] = DotProduct (impact, texinfo->vecs[0]) + texinfo->vecs[0][3] - surf->texturemins[0];
	impactST[1] = DotProduct (impact, texinfo->vecs[1]) + texinfo->vecs[1][3] - surf->texturemins[1];

	styleMap = surf->samples;
	origStyleMap = surf->orig_samples;
	for (styleNum = 0; styleNum < MAXLIGHTMAPS && surf->styles[styleNum] != 255; styleNum++, styleMap += styleSize*3, origStyleMap = origStyleMap ? (origStyleMap + styleSize*3) : NULL)
	{
		texel = styleMap;
		origTexel = origStyleMap;
		for (sampleT = 0, posT = 0; sampleT < sampleH; sampleT++, posT += 16)
		{
			distT = (int)(fabsf (impactST[1] - posT) / scaleT);

			for (sampleS = 0, posS = 0; sampleS < sampleW; sampleS++, posS += 16, texel += 3, origTexel = origTexel ? (origTexel + 3) : NULL)
			{
				distS = (int)(fabsf (impactST[0] - posS) / scaleS);

				// cheap distance estimate: the larger axis plus half the smaller
				if (distS > distT)
					sampleDist = distS + (distT>>1);
				else
					sampleDist = distT + (distS>>1);

				if (sampleDist >= paint->radius)
					continue;

				if (!texel)
				{
					Com_Printf ("!!\nNULL pfBL\n!!\n");
					continue;
				}

				brightness = (paint->radius - sampleDist) / paint->radius * paint->kp_param[0];

				if (brightness > 0)
				{
					for (channel = 0; channel < 3; channel++)
					{
						sum = texel[channel] + brightness * paint->kp_param[1+channel] * 255.0f;
						if (sum > 255)
							sum = 255;
						texel[channel] = (byte)(int)sum;
					}
				}
				else
				{
					for (channel = 0; channel < 3; channel++)
					{
						int min_val = origTexel ? (origTexel[channel] >> 2) : 0;
						int nv = (int)texel[channel] + (int)(texel[channel] * paint->kp_param[1+channel] * brightness);
						if (nv < min_val)
							nv = min_val;
						if (nv > 255)
							nv = 255;
						texel[channel] = (byte)nv;
					}
				}
			}
		}
	}
}


/*
===============
LP_MarkSurfaces

Finds the surfaces within the radius of a paint source that face it and
paints them
===============
*/
void LP_MarkSurfaces (lightpaint_t *paint, mnode_t *node, model_t *model)
{
	cplane_t	*nodePlane;
	float		planeDist;
	msurface_t	*surf;
	int			surfNum;

	if (node->contents != -1)
		return;

	nodePlane = node->plane;
	planeDist = DotProduct (paint->origin, nodePlane->normal) - nodePlane->dist;

	if (planeDist > paint->radius)
	{
		LP_MarkSurfaces (paint, node->children[0], model);
		return;
	}
	if (planeDist < -paint->radius)
	{
		LP_MarkSurfaces (paint, node->children[1], model);
		return;
	}

	surf = model->surfaces + node->firstsurface;
	for (surfNum = 0; surfNum < node->numsurfaces; surfNum++, surf++)
	{
		// only the side that faces the source
		if (planeDist < 0)
		{
			if (!(surf->flags & SURF_PLANEBACK))
				continue;
		}
		else if (surf->flags & SURF_PLANEBACK)
			continue;

		// light-emitting surfaces keep their light
		if ((surf->texinfo->flags & SURF_LIGHT) || (surf->flags & SURF_LIGHT))
			continue;

		if (!R_SurfaceIsLit (surf))
			continue;

		LP_PaintSurface (paint, surf, planeDist);
		surf->flags |= 0x100;		// lightmap changed: rebuilt before the surface is next drawn
		WL_SurfaceChanged (surf);
		RC_InvalidateSurface (surf);
		OVL_LightPaint (paint, surf);
	}

	LP_MarkSurfaces (paint, node->children[0], model);
	LP_MarkSurfaces (paint, node->children[1], model);
}

void LP_ApplyFrame (void)
{
	int		paintNum;

	if (!gl_dynamic || gl_dynamic->value < 1)
		return;

	for (paintNum = 0; paintNum < r_newrefdef.num_lightpaints; paintNum++)
		LP_MarkSurfaces (&r_newrefdef.lightpaints[paintNum], r_worldmodel->nodes, r_worldmodel);
}

/*
=================
LP_LoadMapFile

The map's light paint file (maps/NAME.pnt): 18-byte records, each painting
light into the surfaces around a point
=================
*/
#define PNT_RECORD_SIZE		18

void LP_LoadMapFile (model_t *mod)
{
	char			pntName[MAX_QPATH];
	char			*extension;
	byte			*fileData, *record;
	int				fileLen, numRecords, recordNum, axis;
	lightpaint_t	paint;
	float			coord;

	strncpy (pntName, mod->name, sizeof(pntName) - 1);
	pntName[sizeof(pntName) - 1] = 0;

	extension = strstr (pntName, ".bsp");
	if (!extension || (extension - pntName) + 4 >= sizeof(pntName))
		return;
	strcpy (extension + 1, "pnt");

	fileLen = ri.FS_LoadFile (pntName, (void **)&fileData);
	if (!fileData)
		return;

	// each record: origin (3 floats), radius, one unused byte, colour (3 bytes), signed brightness
	numRecords = fileLen / PNT_RECORD_SIZE;
	for (recordNum = 0, record = fileData; recordNum < numRecords; recordNum++, record += PNT_RECORD_SIZE)
	{
		memset (&paint, 0, sizeof(paint));
		for (axis = 0; axis < 3; axis++)
		{
			memcpy (&coord, record + axis * 4, 4);
			paint.origin[axis] = LittleFloat (coord);
		}
		paint.radius = record[12];
		paint.kp_param[1] = record[14] * (1.0f / 255.0f);
		paint.kp_param[2] = record[15] * (1.0f / 255.0f);
		paint.kp_param[3] = record[16] * (1.0f / 255.0f);
		paint.kp_param[0] = (record[17] - 127.0f) * (1.0f / 127.0f);

		LP_MarkSurfaces (&paint, loadmodel->nodes, loadmodel);
	}

	ri.FS_FreeFile (fileData);
}
