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
// gl_mesh.c: triangle model functions

#include "gl_local.h"
#include "gl_prof.h"
#include "gl_fx.h"

/*
=============================================================

  ALIAS MODELS

=============================================================
*/

int		ml_shadows_ok = 1;		// model shadows allowed by the frame rate gate (R_DrawMeshModel)

float	r_avertexnormals[NUMVERTEXNORMALS][3] = {
#include "anorms.h"
};

vec3_t	shadevector;
float	shadelight[3];

// precalculated dot products for quantized angles
float	r_avertexnormal_dots[SHADEDOT_QUANT][256] =
#include "anormtab.h"
;

float	*shadedots = r_avertexnormal_dots[0];





/*
=================
R_DrawViewFlash

Draws the view weapon's muzzle flash once, if the weapon draw asked for one: a quad in the weapon's modelview matrix and projection.
=================
*/
void R_DrawViewFlash (void)
{
	int		left_handed;
	float	half_w, half_h, *center, *right, *up;
	image_t	*image;

	if (!view_flash.active)
		return;
	view_flash.active = 0;
	PROF_COUNT (PROFC_MUZZLE, 1);
	PROF_COUNT (PROFC_FX_OTHER_DRAWS, 1);

	left_handed = r_lefthand->value == 1;

	// the weapon's projection, near plane 4
	qglMatrixMode (GL_PROJECTION);
	qglPushMatrix ();
	qglLoadIdentity ();
	if (left_handed)
		qglScalef (-1, 1, 1);
	R_GunPerspective (4);
	qglMatrixMode (GL_MODELVIEW);
	if (left_handed)
		qglCullFace (GL_BACK);
	qglPushMatrix ();
	qglLoadMatrixf (view_flash.matrix);

	image = view_flash.image ? view_flash.image : r_notexture;
	FX_Begin ("muzzle");
	FX_Bind (image->texnum);
	FX_Disable (GL_ALPHA_TEST);
	FX_Disable (GL_CULL_FACE);
	FX_DepthMask (GL_FALSE);
	FX_DepthRange (gldepthmin, gldepthmin + 0.3 * (gldepthmax - gldepthmin));		// in front of the world, as the weapon is
	FX_Enable (GL_BLEND);
	FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	FX_TexEnv (GL_MODULATE);
	FX_Color4f (1, 1, 1, view_flash.alpha);

	if (view_flash_type >= 0 && view_flash_type <= 255 && fx_props[view_flash_type].differs)
	{
		const fx_props_t	*props = &fx_props[view_flash_type];

		FX_PropsCurrent (props);
		FX_BlendFromProps (props, 0, 0);
		FX_PropsShade (props);
		if (props->differs & FXD_SIZE)
		{
			view_flash.halfwidth *= props->size[0];
			view_flash.halfheight *= props->size[1];
		}
	}

	half_w = view_flash.halfwidth;
	half_h = view_flash.halfheight;
	center = view_flash.origin;
	right = view_flash.right;
	up = view_flash.up;
	FX_BeginPrim (FXP_QUADS, FXV_F);
	FX_TexCoord2f (1, 0);
	FX_Vertex3f (center[0] - right[0] * half_w - up[0] * half_h, center[1] - right[1] * half_w - up[1] * half_h, center[2] - right[2] * half_w - up[2] * half_h);
	FX_TexCoord2f (1, 1);
	FX_Vertex3f (center[0] + right[0] * half_w - up[0] * half_h, center[1] + right[1] * half_w - up[1] * half_h, center[2] + right[2] * half_w - up[2] * half_h);
	FX_TexCoord2f (0, 1);
	FX_Vertex3f (center[0] + right[0] * half_w + up[0] * half_h, center[1] + right[1] * half_w + up[1] * half_h, center[2] + right[2] * half_w + up[2] * half_h);
	FX_TexCoord2f (0, 0);
	FX_Vertex3f (center[0] - right[0] * half_w + up[0] * half_h, center[1] - right[1] * half_w + up[1] * half_h, center[2] - right[2] * half_w + up[2] * half_h);
	FX_EndPrim ();
	FX_DepthRange (gldepthmin, gldepthmax);
	FX_End ();					// drawn with the weapon matrix still in place

	qglPopMatrix ();
	qglMatrixMode (GL_PROJECTION);
	qglPopMatrix ();
	qglMatrixMode (GL_MODELVIEW);
	if (left_handed)
		qglCullFace (GL_FRONT);

	// the state the weapon draw expects afterwards
	qglEnable (GL_DEPTH_TEST);
	GL_TexEnv (GL_REPLACE);
	qglDisable (GL_BLEND);
	qglEnable (GL_CULL_FACE);
	qglDepthMask (GL_TRUE);
	qglColor4f (1, 1, 1, 1);
}

// view weapon muzzle flash
viewflash_t	view_flash;		// pending view weapon muzzle flash
int		view_flash_type = -1;	// the SFX type of view_flash.image (its effect's properties)

int		em_ray_per_vertex;			// line of sight per vertex (close to the viewer)
