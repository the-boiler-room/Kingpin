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
 * gl_rmdraw.c: the draw path for MD2 / MDX models over rmodel_t.
 *
 * One function, R_DrawMeshModel, replaces R_DrawAliasModel, both frame-lerp functions, both shadow functions and both cull
 * functions of gl_mesh.c. Everything that decides the picture is carried over unchanged: the order of the steps, the
 * lighting (including retail's quirks: vertex-3 colour for directional MD2, the light vectors of the last static light, the
 * normal index of the current frame only), the posing expressions, the Q_rand () sequence of the emitters. Submission is the
 * only change: strips and fans go out as glDrawElements over arrays of render vertices (same vertices in the same order as
 * the immediate-mode loops sent them).
 */
#define R_LOG_AREA	LA_MODEL		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_prof.h"
#include "gl_rmodel.h"
#include "gl_core.h"
#include "gl_rmgpu.h"
#include "gl_flashlight.h"
#include "gl_vr.h"
#ifdef KP_OPTIONAL_RAGDOLL
#include "rd_renderer_bridge.h"
#endif

static float	(*s_lerped)[4] = NULL;		// RM_PoseVert's output (the few vertices the CPU still needs posed)
extern byte		*LightVertsDone;
int				rm_pose_scratch_cap = 0;
int				rm_pose_cur_verts = 0;

void RM_EnsurePoseScratch (int num_poseverts)
{
	int		newcap;

	rm_pose_cur_verts = num_poseverts;
	if (num_poseverts <= rm_pose_scratch_cap && s_lerped)
		return;
	newcap = rm_pose_scratch_cap > 0 ? rm_pose_scratch_cap : RM_MAX_POSEVERTS;
	while (newcap < num_poseverts)
		newcap *= 2;
	s_lerped = (float (*)[4])realloc (s_lerped, (size_t)newcap * sizeof(*s_lerped));
	LightVertsDone = (byte *)realloc (LightVertsDone, (size_t)newcap * sizeof(*LightVertsDone));
	OutVertexColors = (vec3_t *)realloc (OutVertexColors, (size_t)newcap * sizeof(*OutVertexColors));
	if (!s_lerped || !LightVertsDone || !OutVertexColors)
		ri.Sys_Error (ERR_FATAL, "RM_EnsurePoseScratch: out of memory (%i verts)", newcap);
	if (newcap > rm_pose_scratch_cap)
	{
		size_t	tail = (size_t)(newcap - rm_pose_scratch_cap);

		memset (s_lerped + rm_pose_scratch_cap, 0, tail * sizeof(*s_lerped));
		memset (LightVertsDone + rm_pose_scratch_cap, 0, tail * sizeof(*LightVertsDone));
		memset (OutVertexColors + rm_pose_scratch_cap, 0, tail * sizeof(*OutVertexColors));
	}
	rm_pose_scratch_cap = newcap;
}

void RM_FreePoseScratch (void)
{
	free (s_lerped);
	s_lerped = NULL;
	free (LightVertsDone);
	LightVertsDone = NULL;
	free (OutVertexColors);
	OutVertexColors = NULL;
	rm_pose_scratch_cap = 0;
	rm_pose_cur_verts = 0;
}
static int			rm_dl_vertex;					// dlight response = vertex / world for this draw: the dynamic lights go to the shader

//=============================================================================
// culling (was R_CullAliasModel / R_CullAliasModel_MDX)

// a frame number outside 0..num_frames-1: wrapped with RF2_MODULUS_FRAME (negative ones into range too), else reported with the model's name and 0
static int RM_CullFrame (const char *caller, const char *model, const char *what, int frame, int num_frames, int renderfx2)
{
	if (frame >= 0 && frame < num_frames)
		return frame;
	if (renderfx2 & RF2_MODULUS_FRAME)
	{
		frame %= num_frames;
		if (frame < 0)
			frame += num_frames;
		return frame;
	}
	R_Printf (PRINT_ALL, "%s %s: no such %s %d\n", caller, model, what, frame);
	return 0;
}

// grows mins / maxs to take in the box of a frame
static void RM_BoxUnion (const rm_frame_t *frame, float *mins, float *maxs)
{
	int		axis;

	for (axis = 0; axis < 3; axis++)
	{
		if (frame->mins[axis] < mins[axis])
			mins[axis] = frame->mins[axis];
		if (frame->maxs[axis] > maxs[axis])
			maxs[axis] = frame->maxs[axis];
	}
}

static qboolean RM_Cull (rmodel_t *rm, entity_t *ent)
{
	const char			*caller = rm->source == RM_SRC_MDX ? "R_CullAliasModel_MDX" : "R_CullAliasModel";
	const int			num_frames = rm->num_frames;
	const ranim_req_t	*req;
	float				mins[3], maxs[3], corners[8][3], axes[3][3], angles[3];
	int					i, corner, plane, aggregatemask = ~0;

	if (num_frames <= 0)
		return true;				// nothing to draw
	ent->frame = RM_CullFrame (caller, currentmodel->name, "frame", ent->frame, num_frames, ent->renderfx2);
	ent->oldframe = RM_CullFrame (caller, currentmodel->name, "oldframe", ent->oldframe, num_frames, ent->renderfx2);

#ifdef KP_OPTIONAL_RAGDOLL
	if (rd_renderer_world_bounds (ent, corners))
		goto rd_cull_test;
#endif

	// the box of the frame, with the old frame's added when the two differ
	VectorCopy (rm->frames[ent->frame].mins, mins);
	VectorCopy (rm->frames[ent->frame].maxs, maxs);
	if (ent->oldframe != ent->frame)
		RM_BoxUnion (&rm->frames[ent->oldframe], mins, maxs);

	// every frame an animation request poses from
	req = RM_AnimRequest (ent);
	if (req && req->num_samples > 0)
	{
		int		touched[2 * RANIM_MAX_SAMPLES + 2], num_touched;

		num_touched = RM_AnimTouched (rm, req, touched, 2 * RANIM_MAX_SAMPLES + 2);
		for (i = 0; i < num_touched; i++)
			RM_BoxUnion (&rm->frames[touched[i]], mins, maxs);
	}

	if (ent->scale != 0.0f)
	{
		float	grow = ent->scale + 1.0f;
		float	zoff = (ent->renderfx2 & RF2_SCALE_NO_ZOFF) ? 0.0f : (ent->scale * 24.0f);

		if (grow < 0.01f)
			grow = 0.01f;
		mins[0] *= grow;
		mins[1] *= grow;
		mins[2] = (mins[2] + zoff) * grow;
		maxs[0] *= grow;
		maxs[1] *= grow;
		maxs[2] = (maxs[2] + zoff) * grow;
	}

	for (corner = 0; corner < 8; corner++)
	{
		corners[corner][0] = (corner & 1) ? mins[0] : maxs[0];
		corners[corner][1] = (corner & 2) ? mins[1] : maxs[1];
		corners[corner][2] = (corner & 4) ? mins[2] : maxs[2];
	}

	// into the world: the entity's axes (yaw negated) and origin
	VectorCopy (ent->angles, angles);
	angles[YAW] = -angles[YAW];
	AngleVectors (angles, axes[0], axes[1], axes[2]);
	for (corner = 0; corner < 8; corner++)
	{
		vec3_t	local;

		VectorCopy (corners[corner], local);
		corners[corner][0] = DotProduct (axes[0], local);
		corners[corner][1] = -DotProduct (axes[1], local);
		corners[corner][2] = DotProduct (axes[2], local);
		VectorAdd (ent->origin, corners[corner], corners[corner]);
	}

#ifdef KP_OPTIONAL_RAGDOLL
rd_cull_test:
#endif
	// culled when every corner is behind the same side plane
	for (corner = 0; corner < 8; corner++)
	{
		int		outside = 0;

		for (plane = 0; plane < 4; plane++)
			if (DotProduct (frustum[plane].normal, corners[corner]) - frustum[plane].dist < 0)
				outside |= 1 << plane;
		aggregatemask &= outside;
	}
#ifdef KP_OPTIONAL_RAGDOLL
	if (aggregatemask != 0 && rm->raw_mdx && currentmodel && rd_renderer_capture_pending (ent, currentmodel->name))
		rd_renderer_capture_culled_mdx (ent, currentmodel->name, rm, ent->backlerp);
#endif
	return aggregatemask != 0;
}


//=============================================================================
// rigid layers: a translation and rotation of the whole model, applied to the model matrix after the entity's own (so the
// light sample point and with it r_lightlevel, which the client reports to the server, do not move). The same transform is kept as a point
// transform for the emitters that are not attached through the matrix. Lighting (directional lights, reflection) is computed for the unoffset
// model: the offsets are a few units and a fraction of a degree.

static int		rm_rg_on;
static float	rm_rg_r[9], rm_rg_t[3];			// model-space point p goes to r * p + t

static void RM_RigidApply (const ranim_req_t *rq)
{
	float	yaw, pitch, roll, cy, sy, cp, sp, cr, sr;

	rm_rg_on = 0;
	if (!rq || !rq->has_rigid)
		return;
	qglTranslatef (rq->offset[0], rq->offset[1], rq->offset[2]);
	if (rq->angles[0] != 0 || rq->angles[1] != 0 || rq->angles[2] != 0)
	{
		// the sequence R_RotateForEntity ends up with (net of the pitch sign flip of its call site): yaw about z, pitch about y, minus roll about x
		qglRotatef (rq->angles[YAW], 0, 0, 1);
		qglRotatef (rq->angles[PITCH], 0, 1, 0);
		qglRotatef (-rq->angles[ROLL], 1, 0, 0);
	}
	yaw = rq->angles[YAW] * (float)(M_PI / 180.0);
	pitch = rq->angles[PITCH] * (float)(M_PI / 180.0);
	roll = -rq->angles[ROLL] * (float)(M_PI / 180.0);
	cy = (float)cos (yaw);  sy = (float)sin (yaw);
	cp = (float)cos (pitch); sp = (float)sin (pitch);
	cr = (float)cos (roll);  sr = (float)sin (roll);
	// R = Rz (yaw) * Ry (pitch) * Rx (-roll), row-major
	rm_rg_r[0] = cy * cp;	rm_rg_r[1] = cy * sp * sr - sy * cr;	rm_rg_r[2] = cy * sp * cr + sy * sr;
	rm_rg_r[3] = sy * cp;	rm_rg_r[4] = sy * sp * sr + cy * cr;	rm_rg_r[5] = sy * sp * cr - cy * sr;
	rm_rg_r[6] = -sp;		rm_rg_r[7] = cp * sr;					rm_rg_r[8] = cp * cr;
	VectorCopy (rq->offset, rm_rg_t);
	rm_rg_on = 1;
}

// the point as the matrix puts it: for emitters positioned in model space (the muzzle flash reads the matrix itself)
static const float *RM_RigidPoint (const float *p, float *tmp)
{
	if (!rm_rg_on)
		return p;
	tmp[0] = rm_rg_r[0] * p[0] + rm_rg_r[1] * p[1] + rm_rg_r[2] * p[2] + rm_rg_t[0];
	tmp[1] = rm_rg_r[3] * p[0] + rm_rg_r[4] * p[1] + rm_rg_r[5] * p[2] + rm_rg_t[1];
	tmp[2] = rm_rg_r[6] * p[0] + rm_rg_r[7] * p[1] + rm_rg_r[8] * p[2] + rm_rg_t[2];
	return tmp;
}

//=============================================================================
// the pose parameters of the current model draw. The vertex shader poses every vertex (gl_rmgpu.c); the CPU poses only the few
// vertices it still needs, with the same expressions GL_LerpVerts / GL_LerpVerts_SameFrame / the float pose used for all of them.

typedef struct
{
	rmodel_t	*rm;
	entity_t	*e;
	int			frame, oldframe;				// the frames the pose is made of: the entity's, or what an animation request resolved to (gl_rmanim.c)
	int			blend3, frame3;				// a third frame (a pose fading into two others) and its scale
	float		sc[3];
	int			same;						// current frame only: v*sa + move (sa = frame scale), else v*sa + ov*sb + move
	float		move[3], sa[3], sb[3];
} rmpose_t;

static rmpose_t		rm_pose;
static const ranim_req_t	*rm_cur_req;		// the animation request of the model draw in progress (r_animdebug)
static rmg_draw_t	rm_gd;					// the pose and set-up of the last model draw: the shadow of the same entity reuses it
static float		rm_mats[RM_MAX_JOINTS * 12];	// skeletal replacements: the joint matrices of the last model draw (RM_SkelPose)
static float		*rm_shellnormals;		// [num_verts][3] scratch for the same-frame shell (retail's U6)
static int			rm_shellcap;

// r_modeltest record mode (gl_rmtest.c): when set, the draws are reported here instead of going to the GPU.
// what: 0 = model draw begins (g valid), 1 = shadow draw begins (g valid), 2 = run of indexes (a = first, b = count), 3 = draw ends
void		(*rm_test_hook) (int what, const rmg_draw_t *g, int a, int b);

static const float	zero_normal[3] = {0, 0, 0};

// one pose vertex into s_lerped[pv] (16-byte stride, w untouched); returns it. This is the CPU posing of one
// vertex: the only vertices the CPU still needs posed are those an emitter or the muzzle flash reads (and r_modeltest's dump).
float *RM_PoseVert (int pv)
{
	const rmodel_t		*rm = rm_pose.rm;
	const entity_t		*e = rm_pose.e;
	const int			n = rm->num_poseverts;
	const dtrivertx_t	*cv = rm->vframes + (size_t)rm_pose.frame * n, *ov = rm->vframes + (size_t)rm_pose.oldframe * n;
	const float			*sa = rm_pose.sa, *sb = rm_pose.sb, *add = rm_pose.move;
	float				t3[3] = {0, 0, 0};
	const float			*nm = zero_normal;
	float				c[3], o[3], *dst;
	int					shell = (e->flags & RF_SHELL_MASK) != 0, k;
	const float			so = rm->props.shell_offset;		// shell offset: 4.0f by default, the value the literal 4 had

	if (pv >= rm_pose_scratch_cap)
		RM_EnsurePoseScratch (pv + 1);
	dst = s_lerped[pv];
#ifdef KP_OPTIONAL_RAGDOLL
	if (rm_gd.rd_override && rm_gd.rd_points)
		return s_lerped[pv];
#endif

	if (rm->skel)
	{
		// skeletal replacement: the same skinning the shader does, on the matrices of the current draw
		float	p[3], nn[3], l;

		RM_SkelSkinVert (&rm->skel->verts[pv], rm_mats, p, shell ? nn : NULL);
		for (k = 0; k < 3; k++)
			dst[k] = p[k] + add[k];
		if (shell)
		{
			l = (float)sqrt ((double)nn[0] * nn[0] + (double)nn[1] * nn[1] + (double)nn[2] * nn[2]);
			if (l > 1e-12f)
				for (k = 0; k < 3; k++)
					dst[k] += nn[k] / l * so;
		}
		return dst;
	}

	if (rm->fpos)
	{
		const float	*cp = rm->fpos + ((size_t)rm_pose.frame * n + pv) * 3, *op = rm->fpos + ((size_t)rm_pose.oldframe * n + pv) * 3;

		for (k = 0; k < 3; k++) { c[k] = cp[k]; o[k] = op[k]; }
		if (rm_pose.blend3)
		{
			const float	*tp = rm->fpos + ((size_t)rm_pose.frame3 * n + pv) * 3;

			for (k = 0; k < 3; k++)
				t3[k] = tp[k];
		}
	}
	else
	{
		for (k = 0; k < 3; k++) { c[k] = cv[pv].v[k]; o[k] = ov[pv].v[k]; }
		if (rm_pose.blend3)
		{
			const dtrivertx_t	*tv = rm->vframes + (size_t)rm_pose.frame3 * n;

			for (k = 0; k < 3; k++)
				t3[k] = tv[pv].v[k];
		}
	}

	if (rm_pose.blend3)
	{
		// three frames (a pose fading into two others): the weighted sum of the three, as the BLEND3 shader does
		if (shell && cv[pv].lightnormalindex <= 161)
			nm = r_avertexnormals[cv[pv].lightnormalindex];
		for (k = 0; k < 3; k++)
			dst[k] = (shell ? nm[k]*so : 0) + c[k]*sa[k] + o[k]*sb[k] + t3[k]*rm_pose.sc[k] + add[k];
		return dst;
	}

	if (rm_pose.same)
	{
		if (shell)
		{
			// shell normals = retail (U6, as GL_LerpVerts_SameFrame): the normal index of vertex 2*pv of the frame, bounded; own: the vertex's own
			if (rm->props.shell_normals != RMP_SHELL_RETAIL)
			{
				if (cv[pv].lightnormalindex <= 161)
					nm = r_avertexnormals[cv[pv].lightnormalindex];
			}
			else if (2 * pv < n && cv[2 * pv].lightnormalindex <= 161)
				nm = r_avertexnormals[cv[2 * pv].lightnormalindex];
			for (k = 0; k < 3; k++)
				dst[k] = c[k]*sa[k] + nm[k]*so + add[k];
		}
		else
			for (k = 0; k < 3; k++)
				dst[k] = c[k]*sa[k] + add[k];
	}
	else if (shell)
	{
		if (cv[pv].lightnormalindex <= 161)
			nm = r_avertexnormals[cv[pv].lightnormalindex];
		for (k = 0; k < 3; k++)
			dst[k] = nm[k]*so + c[k]*sa[k] + o[k]*sb[k] + add[k];
	}
	else
		for (k = 0; k < 3; k++)
			dst[k] = c[k]*sa[k] + o[k]*sb[k] + add[k];
	return dst;
}

// the shell offset of a same-frame pose uses the normal of vertex 2*i (retail's U6): per render vertex, for the shader's normal stream
static const float *RM_ShellNormalsU6 (const rmodel_t *rm, int frame)
{
	const int			n = rm->num_poseverts;
	const dtrivertx_t	*cv = rm->vframes + (size_t)frame * n;
	int					rv;

	if (rm_shellcap < rm->num_verts)
	{
		free (rm_shellnormals);
		rm_shellcap = rm->num_verts < 4096 ? 4096 : rm->num_verts;
		rm_shellnormals = (float *)R_Malloc ((size_t)rm_shellcap * 3 * sizeof(float), "RM_ShellNormalsU6");
	}
	for (rv = 0; rv < rm->num_verts; rv++)
	{
		int			pv = rm->verts[rv].posevert;
		const float	*nm = zero_normal;

		if (2 * pv < n && cv[2 * pv].lightnormalindex <= 161)
			nm = r_avertexnormals[cv[2 * pv].lightnormalindex];
		rm_shellnormals[rv * 3] = nm[0]; rm_shellnormals[rv * 3 + 1] = nm[1]; rm_shellnormals[rv * 3 + 2] = nm[2];
	}
	return rm_shellnormals;
}

// R_Shutdown: the scratch memory of the model draws
void RM_DrawShutdown (void)
{
	free (rm_shellnormals);
	rm_shellnormals = NULL;
	rm_shellcap = 0;
}

// the skin of a sub-object of an entity with has_parts: skinnum_parts[object] for 0..7, the bytes
// that follow it in the entity for 8 and up (what retail reads), above 63 or outside the entity: skins[0]
// the model-space direction of the light a shadedots row was made for: (cos a, sin a, 1) / sqrt 2 with a = -row * 22.5 degrees
// (the table is 1 + dot for dot >= 0, 1 + 0.3 dot below, rounded to two decimals: checked against anormtab.h)
static void RM_RowLightDir (const float *row, float *out)
{
	int		r = (int)((row - &r_avertexnormal_dots[0][0]) / 256) & (SHADEDOT_QUANT - 1);
	float	a = -r * (2.0f * 3.14159265f / SHADEDOT_QUANT);

	out[0] = (float)cos (a) * 0.70710678f;
	out[1] = (float)sin (a) * 0.70710678f;
	out[2] = 0.70710678f;
}

static image_t	*rm_base_skin;			// the image R_DrawMeshModel bound for this draw (the entity's skin)
static int		rm_ent_skinidx;			// the skin number the entity selects (skinnum; -1 with a custom skin): skin N = PATH looks it up
static int		rm_warm;				// a dry draw at load (RM_WarmModel): programs are built, nothing is drawn

// the skin number a sub-object of an entity with has_parts selects (what RM_SkinForPart indexes skins[] with; above 63: 0)
static int RM_PartSkinIndex (entity_t *e, int object)
{
	int		idx = (object >= 0 && object <= 158 && object != 9 && object != 10) ? ((const byte *)e->skinnum_parts)[object] : 0;

	return idx >= MAX_MD2SKINS ? 0 : idx;
}

// skin N = PATH of a material for skin number idx, or NULL
static image_t *RM_SkinVar (const rm_matprops_t *m, int idx)
{
	int		k;

	for (k = 0; k < m->num_skinvars; k++)
		if (m->skinvars[k].num == idx && m->skinvars[k].image)
			return m->skinvars[k].image;
	return NULL;
}

static image_t *RM_FallbackActorSkin (model_t *mod)
{
	if (rm_warm || !mod || strncmp (mod->name, "models/actors/", 14) != 0)
		return NULL;
	if (!mod->fallback_skin || (mod->fallback_skin != r_notexture && !mod->fallback_skin->registration_sequence))
	{
		mod->fallback_skin = Mod_FindActorSkin (mod, "001");
		if (!mod->fallback_skin)
			mod->fallback_skin = r_notexture;
	}
	if (mod->fallback_skin && mod->fallback_skin != r_notexture)
		mod->fallback_skin->registration_sequence = registration_sequence;
	return mod->fallback_skin;
}

// the image of a sub-object: its skin, else the model's first skin, else actor fallback, else the missing-texture image
static image_t *RM_SkinForPart (entity_t *ent, int object)
{
	int		idx = RM_PartSkinIndex (ent, object);
	image_t	*skin;

#ifdef KP_OPTIONAL_RAGDOLL
	if (ent->skin)
	{
		if (idx == 1 || idx == 2)
			return GL_GetPainSkin ((image_t *)ent->skin, idx);
		return (image_t *)ent->skin;
	}
#endif
	skin = currentmodel->skins[idx];
	if (skin && skin->name[0] == '*'
		&& (!(r_painskins && r_painskins->value > 0.0f)
			|| !(r_painskins_fallback && r_painskins_fallback->value > 0.0f)))
	{
		image_t *base = R_PainSkinBaseImage (skin);
		if (base)
			skin = base;
	}
	if (!skin)
		skin = currentmodel->skins[0];
	if (!skin || skin == r_notexture)
	{
		image_t *fb = RM_FallbackActorSkin (currentmodel);
		if (fb && fb != r_notexture)
			skin = fb;
	}
	if (!skin)
		skin = r_notexture;
	return skin;
}


//=============================================================================
// emitters (was R_Spawn_SFX_Sprites): logic and Q_rand () sequence copied

// Q_rand () as about -1..1 and 0..1
static double RM_SRand (void)
{
	return Q_rand () * (2.0 / Q_RAND_MAX) - 1.0;
}

static double RM_URand (void)
{
	return Q_rand () * (1.0 / Q_RAND_MAX);
}

// base varied by up to the given fraction of itself, either way
static float RM_Varied (float base, float fraction)
{
	return (float)(RM_SRand () * (fraction * base) + base);
}

// pose vertex pose_vert of the current draw in world space (rigid layers, then the entity's rotation rot and origin)
static void RM_EmitterPoint (int pose_vert, const float *rot, float *out)
{
	float		scratch[3];
	const float	*local = RM_RigidPoint (RM_PoseVert (pose_vert), scratch);
	int			axis;

	for (axis = 0; axis < 3; axis++)
		out[axis] = rot[3 * axis] * local[0] + rot[3 * axis + 1] * local[1] + rot[3 * axis + 2] * local[2] + currententity->origin[axis];
}

static int RM_StrContainsI (const char *hay, const char *needle)
{
	size_t		nlen;
	const char	*p;

	if (!hay || !needle || !needle[0])
		return 0;
	nlen = strlen (needle);
	for (p = hay; *p; p++)
	{
		size_t k = 0;
		while (k < nlen && p[k])
		{
			unsigned char a = (unsigned char)p[k];
			unsigned char b = (unsigned char)needle[k];
			if (a >= 'A' && a <= 'Z') a = (unsigned char)(a + ('a' - 'A'));
			if (b >= 'A' && b <= 'Z') b = (unsigned char)(b + ('a' - 'A'));
			if (a != b)
				break;
			k++;
		}
		if (k == nlen)
			return 1;
	}
	return 0;
}

static qboolean RM_IsTeamGrenade (const entity_t *ent, const model_t *mod)
{
	if (!kpx_team_grenades || !ent || !mod)
		return false;
	if (!(ent->renderfx2 & (RF2_TEAM1 | RF2_TEAM2)))
		return false;
	if (ent->flags & (RF_WEAPONMODEL | RF_SHELL_RED | RF_SHELL_GREEN | RF_SHELL_BLUE))
		return false;
	if (ent->has_parts)
		return false;
	if (RM_StrContainsI (mod->name, "players/") || RM_StrContainsI (mod->name, "players\\")
		|| RM_StrContainsI (mod->name, "pu_icon/") || RM_StrContainsI (mod->name, "pu_icon\\"))
		return false;
	return true;
}

static void RM_Emit (rmodel_t *rm, unsigned hidden_mask, const dtrivertx_t *frame_verts)
{
	float	rot[9];
	int		have_rot = 0, frame = currententity->frame, index, c;
	int		is_hmg_view = 0;

	if (kpx_hmg_muzzle && (currententity->flags & RF_WEAPONMODEL) && currentmodel && RM_StrContainsI (currentmodel->name, "v_hmg"))
		is_hmg_view = 1;

	if (!is_hmg_view && (frame < 0 || frame >= 8 * (int)sizeof(rm->emitters[0].framemask)))
		return;

	for (index = 0; index < rm->num_emitters; index++)
	{
		const rm_emitter_t	*emitter = &rm->emitters[index];
		const sfxdef_t		*def;
		float				spawn_org[3], motion[3] = {0, 0, 0}, normal[3] = {0, 0, 0};
		float				height_end, height_start, width_end, width_start, fade_time, life;
		int					offset_bits;

		if (emitter->define < 0 || emitter->define >= rm->num_emitterdefs)
			continue;
		def = &rm->emitterdefs[emitter->define];
		if (emitter->hidemask & hidden_mask)
			continue;

		if (is_hmg_view && emitter->kind == 0 && def->type >= 99 && def->type <= 109)
		{
			/* KPX: shot-locked ~55ms HMG muzzle flash (works even on clip-empty final shot) */
			if (!R_KPXHmgFlashActive ())
				continue;
		}
		else
		{
			if (frame < 0 || frame >= 8 * (int)sizeof(rm->emitters[0].framemask))
				continue;
			if (!(emitter->framemask[frame >> 3] & (0x80 >> (frame & 7))))
				continue;
		}

		if (emitter->kind == 0)
		{
			// from one vertex
			int		pose_vert = emitter->posevert[0];

			if ((currententity->flags & RF_WEAPONMODEL) && def->type >= 99 && def->type <= 109)
			{
				// muzzle flash: armed for R_DrawViewFlash, in model space under the current modelview matrix
				static const int	flash_types[3] = {0x66, 0x6b, 0x6c};
				const float			*vert = RM_PoseVert (pose_vert);
				int					flash_type = def->type;

				VectorCopy (vert, view_flash.origin);
				view_flash.halfwidth = RM_Varied (def->h0, def->life_var);
				view_flash.halfheight = RM_Varied (def->w0, def->life_var);
				view_flash.alpha = def->alpha0;
				if ((currententity->flags & (RF_WEAPONMODEL | RF_TRANSLUCENT)) == (RF_WEAPONMODEL | RF_TRANSLUCENT))
					view_flash.alpha *= currententity->alpha;		// a see-through weapon (cl_gunalpha) has a see-through flash
				if (flash_type == 0x66)
					flash_type = flash_types[Q_rand () % 3];
				view_flash.image = spr_images[flash_type];
				memcpy (view_flash.matrix, GLS_Matrix (GL_MODELVIEW), sizeof(view_flash.matrix));
				VectorSet (view_flash.right, 0, 0, 1);
				VectorSet (view_flash.up, 0, -1, 0);
				view_flash.active = 1;
				view_flash_type = flash_type;
				if (rm_cur_req && RM_AnimDebug ())
					R_Printf (PRINT_ALL, "animflash vertex=%.5f,%.5f,%.5f frame=%i\n", view_flash.origin[0], view_flash.origin[1], view_flash.origin[2], frame);
				PROF_FEATURE (PROFF_MUZZLE);
				continue;
			}
			if (def->timing && !(spr_ticks & def->timing))
				continue;
			if (!(def->chance > RM_URand ()))
				continue;

			if (!have_rot)
			{
				ML_EntityMatrix (rot);
				have_rot = 1;
			}
			RM_EmitterPoint (pose_vert, rot, spawn_org);
			if (def->mode == 0)
				motion[2] = (float)def->speed;
			else if (def->mode == 1)
			{
				int		normal_index = frame_verts[pose_vert].lightnormalindex;

				if (normal_index < NUMVERTEXNORMALS)
					VectorCopy (r_avertexnormals[normal_index], normal);
				VectorScale (normal, (float)def->speed, motion);
			}
			if (!(def->flags & SFX_FLAG_GRAVITY) && def->offset > 0)
			{
				if (def->mode == 0)
					spawn_org[2] += def->offset;
				else if (def->mode == 1)
					VectorMA (spawn_org, def->offset, normal, spawn_org);
			}
			// one draw per argument, in this order
			height_end = (float)((RM_SRand () * def->size_var * 0.3 + 1.0) * def->h1);
			height_start = (float)((RM_SRand () * def->size_var * 0.3 + 1.0) * def->h0);
			width_end = (float)((RM_SRand () * def->size_var * 0.3 + 1.0) * def->w1);
			width_start = (float)((RM_SRand () * def->size_var * 0.3 + 1.0) * def->w0);
		}
		else if (emitter->kind == 1)
		{
			// from the centre of a triangle of three vertices
			float	tri[3][3], edge_a[3], edge_b[3];

			if (def->timing && !(spr_ticks & def->timing))
				continue;
			if (!have_rot)
			{
				ML_EntityMatrix (rot);
				have_rot = 1;
			}
			for (c = 0; c < 3; c++)
				RM_EmitterPoint (emitter->posevert[c], rot, tri[c]);
			if (def->mode == 0)
				motion[2] = (float)def->speed;
			else if (def->mode == 1)
			{
				VectorSubtract (tri[1], tri[0], edge_a);
				VectorNormalize (edge_a);
				VectorSubtract (tri[2], tri[0], edge_b);
				VectorNormalize (edge_b);
				CrossProduct (edge_a, edge_b, normal);
				VectorNormalize (normal);
				VectorNegate (normal, normal);
				VectorScale (normal, (float)def->speed, motion);
			}
			for (c = 0; c < 3; c++)
				spawn_org[c] = (tri[0][c] + tri[1][c] + tri[2][c]) * 0.33333334f;
			if (!(def->flags & SFX_FLAG_GRAVITY) && def->offset > 0)
			{
				if (def->mode == 0)
					spawn_org[2] += def->offset;
				else if (def->mode == 1)
					VectorMA (spawn_org, def->offset, normal, spawn_org);
			}
			height_end = RM_Varied (def->h1, def->size_var);
			height_start = RM_Varied (def->h0, def->size_var);
			width_end = RM_Varied (def->w1, def->size_var);
			width_start = RM_Varied (def->w0, def->size_var);
		}
		else
			continue;

		fade_time = RM_Varied (def->fade, def->life_var);
		life = RM_Varied (def->life, def->life_var);
		memcpy (&offset_bits, &def->offset, sizeof(offset_bits));
		SPR_Spawn (def->type, def->flags, spawn_org, motion, offset_bits, life, def->alpha0, def->alpha1, fade_time, width_start, width_end, height_start, height_end);
		PROF_FEATURE (PROFF_EMITTER_SPAWN);
	}
}

//=============================================================================
// the mesh draw (was GL_DrawAliasFrameLerpKP / GL_DrawAliasFrameLerp_MDX)

// One glDrawElements (GL_TRIANGLES) per run of consecutive visible meshes that use the same image; the index buffer is in the
// file's order of strips and fans (translucent models draw without depth writes, so the order shows). has_parts: each run binds
// the skin of its sub-object. shadow: no skins, one run per stretch of visible meshes.
static void RM_DrawRun (const rmodel_t *rm, int first, int n)
{
	if (rm_test_hook)
		rm_test_hook (2, NULL, first, n);
	else
		RMG_DrawRun (rm, first, n);
}

static int		rm_skin_missing;		// the engine found no skin for this draw (the fallback image was chosen): a glTF material's image takes over
static image_t	*rm_env_engine;			// env = engine: the engine's reflection map when the draw can bind it (set per specular draw)
static float	rm_spec_col[3], rm_spec_max;	// the dominant light's colour and its strongest component (the highlight colour is made per material)
static int		rm_props_base;			// the model draw needs the PROPS variant whatever the material (RM_PropsDraw)

// the specular parameters of material `mat` (index into rm->mats, -1 = no specular material) into the draw
static void RM_SetSpec (const rmodel_t *rm, rmg_draw_t *g, int mat, int spec_ok)
{
	g->props = rm_props_base;
	g->penv = 1.4f;
	if (mat < 0 || !spec_ok || !rm->mats[mat].spec)
	{
		g->spec = 0;
		return;
	}
	{
		const rm_matprops_t	*m = &rm->mats[mat];
		float				a = m->roughness < 0.05f ? 0.05f : m->roughness;
		float				n, mx = rm_spec_max;
		int					i;

		// env = engine (the reflection map) / PATH (the material's image) / none
		if (m->env == RMP_ENV_ENGINE)
			g->env = rm_env_engine;
		else if (m->env == RMP_ENV_PATH && m->env_image && qglSelectTextureSGIS && !rm_test_hook)
			g->env = m->env_image;
		else
			g->env = NULL;
		// the highlight shows the light source, not the (dim) irradiance of the spot: the colour is kept but never darker than
		// `specular floor` (0.35) at its strongest component
		if (!(m->differs & RMP_MD_SPECFLOOR))
		{
			for (i = 0; i < 3; i++)
				g->scol[i] = mx > 1e-4f ? rm_spec_col[i] * (0.35f + 0.65f * (mx > 1.0f ? 1.0f : mx)) / mx : 0.35f;
		}
		else
		{
			for (i = 0; i < 3; i++)
				g->scol[i] = mx > 1e-4f ? rm_spec_col[i] * (m->spec_floor + (1.0f - m->spec_floor) * (mx > 1.0f ? 1.0f : mx)) / mx : m->spec_floor;
		}
		a *= a;
		n = 2.0f / (a * a) - 2.0f;			// Blinn-Phong exponent of roughness^2 (the usual mapping)
		if (n < 2.0f)
			n = 2.0f;
		if (n > 1024.0f)
			n = 1024.0f;
		g->spec = g->env ? 2 : 1;
		g->spec_mat[0] = m->metallic;
		g->spec_mat[1] = n;
		g->spec_mat[2] = 1.0f;
		g->spec_mat[3] = g->env ? m->env_strength * m->metallic : 0;		// env strength: how much of the environment replaces the lit skin
		g->mr = (m->mr_image && qglSelectTextureSGIS) ? m->mr_image : NULL;
		g->mr_rough = m->roughness;
		if (g->mr)
			g->spec_mat[3] = g->env ? m->env_strength : 0;				// the shader multiplies by the pixel's metallic
		if (g->env && (m->differs & RMP_MD_ENVGAIN))
		{
			g->props = 1;					// env gain: a uniform in the PROPS variant (the default keeps the literal 1.4)
			g->penv = m->env_gain;
		}
	}
}

static int		rm_ent_tint_on;
static vec3_t	rm_ent_tint = { 1.0f, 1.0f, 1.0f };

// the model's property values the shader would otherwise have as literals; the PROPS variant is used only by a model whose
// values differ (rm_props_base), so an unmodified model runs the identical programs
static void RM_PropsDraw (const rmodel_t *rm, rmg_draw_t *g, int pass)
{
	const rm_props_t	*p = &rm->props;
	int					i, need = 0;

	for (i = 0; i < 3; i++)
		g->pvec[i] = p->ambient * p->rgb[i] * (rm_ent_tint_on ? rm_ent_tint[i] : 1.0f);
	g->pvec[3] = 0;
	g->pvec[4] = p->shell_offset;
	g->pvec[5] = rm->num_mats > 0 ? rm->mats[0].refl_strength : 1.0f;
	g->pvec[6] = p->dlight_scale;
	g->pvec[7] = 0;
	g->penv = 1.4f;
	if (((p->differs & (RMP_D_AMBIENT | RMP_D_RGB)) || rm_ent_tint_on) && g->light == RMG_LIGHT_DIR)
		need = 1;
	if ((p->differs & RMP_D_SHELLOFS) && g->shell)
		need = 1;
	if (pass && rm->num_mats > 0 && (rm->mats[0].differs & RMP_MD_REFLSTR))
		need = 1;
	g->dlights = 0;
	if (rm_dl_vertex && !g->shell)
	{
		// dlight response = vertex / world: up to 8 dynamic lights in model space for the shader (DLIGHTS), colour as R_LightPoint adds it
		const dlight_t	*dl = r_newrefdef.dlights;
		int				j, n = 0;

		for (j = 0; j < r_newrefdef.num_dlights && n < 8; j++, dl++)
		{
			float	d[3];

			VectorSubtract (dl->origin, em_trans, d);
			for (i = 0; i < 3; i++)
			{
				g->dlpos[n][i] = em_rot[i] * d[0] + em_rot[3 + i] * d[1] + em_rot[6 + i] * d[2];
				g->dlcol[n][i] = dl->color[i] * gl_modulate->value * p->rgb[i] * (rm_ent_tint_on ? rm_ent_tint[i] : 1.0f);
			}
			g->dlpos[n][3] = dl->intensity;
			g->dlcol[n][3] = p->dlight == RMP_DLIGHT_WORLD ? 2.0f : 1.0f;
			n++;
		}
		g->dlights = 1;
		need = 1;
	}
	rm_props_base = need;
	g->props = need;
}


//=============================================================================
// materials with shading = pbr

static int		rm_pbr_draw;			// this model draw has pbr materials to draw (pass 0, not a shell): RM_PbrLights ran for it
rm_lightforce_t	rm_lightforce;			// development (r_pbrtest, gl_rmtest.c): the light point and the light set forced for a test tile

static float RM_Lin (float x)
{
	return RM_SrgbToLinear (x);			// the sRGB decode, continued above 1 by its power segment
}

/*
The light mapping: the 1999 light values of this draw, decoded to linear light, anchored so a white
rough dielectric shows the 1999 value where 1999 is defined unambiguously. Everything in model space. s = shadelight after every entity flag,
gl_modulate, lighting rgb, minlight and glow, without dynamic lights (RM_DrawEntity_ took them out: r_lp_dlights = 0).
- table lighting (1999: s (1 + n.l) facing, s (1 + 0.3 n.l) behind, clamped at 1): peak = min (2 s, 1); ambient per pixel A (n) = lin (0.5 peak
  (1 + 0.3 min (n.l, 0))) (the shader); one light from the world direction (1, 0, 1) / sqrt 2 turned into model space with the entity's exact
  angles, radiance R = lin (peak) - lin (0.5 peak); A_side = lin (0.5 peak);
- directional lighting (up to 12, ML_Gather): A = A_side = lin (ambient), R_j = lin (min (ambient + c_j, 1)) - lin (ambient);
- lighting = flat: A = A_side = lin (min (s, 1)), no light.
*/
static cvar_t	*r_pbrlightalt;			// development: 1 = "decode every light and add", no ceiling

static void RM_PbrLights (const rmodel_t *rm, rmg_draw_t *g)
{
	int		i, k, alt;
	float	d[3];

	if (!r_pbrlightalt)
		r_pbrlightalt = ri.Cvar_Get ("r_pbrlightalt", "0", 0);
	alt = r_pbrlightalt->value != 0;
	g->pbr_noceil = alt;

	memset (g->pbr_ld, 0, sizeof(g->pbr_ld));
	memset (g->pbr_lr, 0, sizeof(g->pbr_lr));
	VectorClear (g->pbr_peak);
	VectorClear (g->pbr_amb);
	VectorClear (g->pbr_ldir0);
	if (g->light == RMG_LIGHT_DIR)
	{
		float	amb[3];

		g->pbr_lmode = 1;
		for (k = 0; k < 3; k++)
		{
			amb[k] = (rm->props.differs & (RMP_D_AMBIENT | RMP_D_RGB)) ? rm->props.ambient * rm->props.rgb[k] : 0.05f;
			if (rm_ent_tint_on)
				amb[k] *= rm_ent_tint[k];
			g->pbr_amb[k] = g->pbr_aside[k] = RM_Lin (amb[k]);
		}
		for (i = 0; i < ml_count && i < RMG_NUM_LIGHTS; i++)
		{
			VectorCopy (g->lightvec[i], g->pbr_ld[i]);
			for (k = 0; k < 3; k++)
			{
				float	c = amb[k] + g->lightcol[i][k];

				g->pbr_lr[i][k] = alt ? RM_Lin (g->lightcol[i][k]) : RM_Lin (c > 1 ? 1 : c) - g->pbr_amb[k];
			}
		}
	}
	else if (rm->props.lighting == RMP_LIGHT_FLAT && !ml_directional)
	{
		g->pbr_lmode = 2;
		for (k = 0; k < 3; k++)
			g->pbr_amb[k] = g->pbr_aside[k] = RM_Lin (shadelight[k] > 1 ? 1 : shadelight[k]);
	}
	else
	{
		static const float	w[3] = { 0.70710678f, 0, 0.70710678f };

		g->pbr_lmode = 0;
		for (k = 0; k < 3; k++)
		{
			g->pbr_peak[k] = 2 * shadelight[k] > 1 ? 1 : 2 * shadelight[k];
			g->pbr_aside[k] = RM_Lin (0.5f * g->pbr_peak[k]);
			g->pbr_lr[0][k] = RM_Lin (g->pbr_peak[k]) - g->pbr_aside[k];
			g->pbr_ldir0[k] = em_rot[k] * w[0] + em_rot[3 + k] * w[1] + em_rot[6 + k] * w[2];		// world -> model
			if (alt)
			{
				// development: A = lin (s) everywhere, one light R = lin (s) from the same direction
				g->pbr_amb[k] = g->pbr_aside[k] = g->pbr_lr[0][k] = RM_Lin (shadelight[k] > 1 ? 1 : shadelight[k]);
			}
		}
		if (alt)
			g->pbr_lmode = 1;
		VectorCopy (g->pbr_ldir0, g->pbr_ld[0]);
	}
	memcpy (g->rot, em_rot, sizeof(g->rot));		// model -> world (the reflection vector of the environment term)
	// the eye in model space (the entity transform is orthonormal)
	VectorSubtract (em_vieworg, em_trans, d);
	for (i = 0; i < 3; i++)
		g->eye[i] = em_rot[i] * d[0] + em_rot[3 + i] * d[1] + em_rot[6 + i] * d[2];
}

// a colour factor of a pbr material: the vid_gamma curve in display space, then linear; above 1 (emissive strength) scaled
static float RM_PbrColour (float f)
{
	float	c = f > 1 ? 1 : f < 0 ? 0 : f;

	if (c <= 0)
		return 0;			// a factor of 0 stays 0 (the curve lifts black to 6 / 255: no emission must not glow)
	return RM_Lin (GL_GammaCurve (RM_LinearToSrgb (c))) * (f > 1 ? f : 1);
}

// the material uniforms of a pbr run (material index `mat` into rm->mats)
static void RM_SetPbr (const rmodel_t *rm, rmg_draw_t *g, int mat, int cull_mode)
{
	static const float	ident[6] = { 1, 0, 0, 0, 1, 0 };
	const rm_matprops_t	*m = &rm->mats[mat];
	const rm_material_t	*gm = (mat > 0 && mat <= rm->num_materials) ? &rm->materials[mat - 1] : NULL;
	int					k, own = gm && m->skin != RMP_SKIN_PATH;

	g->pbr = 1;
	g->spec = 0;
	g->matx = 0;
	g->props = 0;
	for (k = 0; k < 3; k++)
		g->pbr_basef[k] = own ? RM_PbrColour (gm->base[k]) : 1.0f;		// skin = PATH: that image is the base colour, no factor (as the retail rule)
	g->pbr_basef[3] = own ? gm->base[3] : 1.0f;
	g->pbr_mrf[0] = m->metallic;
	g->pbr_mrf[1] = m->roughness;
	g->pbr_mrf[2] = gm ? gm->nrm_scale : 1.0f;
	g->pbr_mr = m->pbr_mr;
	g->pbr_nrm = gm && gm->has_nrm ? gm->pbr_nrm : NULL;
	g->pbr_nmap = g->pbr_nrm && rm->ftan && RMG_HasTangents (rm);
	g->pbr_emis = gm ? gm->pbr_emis : NULL;
	for (k = 0; k < 3; k++)
		g->pbr_emisf[k] = gm ? RM_PbrColour (gm->emis[k]) : 0.0f;
	// own implies gm; the test repeats it so GCC's fortified memcpy does not see a path through a NULL gm (-Warray-bounds)
	memcpy (g->pbr_xf[0], own && gm ? gm->xf[RM_TEX_BASE] : ident, sizeof(ident));
	memcpy (g->pbr_xf[1], gm && m->mr == RMP_MR_EMBEDDED ? gm->xf[RM_TEX_MR] : ident, sizeof(ident));
	memcpy (g->pbr_xf[2], gm ? gm->xf[RM_TEX_NORMAL] : ident, sizeof(ident));
	memcpy (g->pbr_xf[3], gm ? gm->xf[RM_TEX_EMIS] : ident, sizeof(ident));
	memcpy (g->pbr_xf[4], gm ? gm->xf[RM_TEX_OCCL] : ident, sizeof(ident));
	// the ambient terms: occlusion, the environment (env = engine / PATH: its image and mean; none: uniform)
	g->pbr_occ = gm && gm->has_occ ? gm->pbr_occ : NULL;
	g->pbr_env = m->pbr_env ? m->pbr_env : m->pbr_base;
	g->pbr_envp[0] = m->env_strength;
	g->pbr_envp[1] = m->pbr_env && m->pbr_env->lin_mean > 0 ? 1.0f / m->pbr_env->lin_mean : 0.0f;
	g->pbr_envp[2] = m->pbr_env ? (float)(m->pbr_env->levels - 1) : 0.0f;
	g->pbr_envp[3] = gm ? gm->occ_strength : 1.0f;
	g->ffront = cull_mode < 0 ? 2 : cull_mode == GL_BACK;		// 2: a single-sided run, every drawn face is a front face
}

// One glDrawElements (GL_TRIANGLES) per run of consecutive visible meshes that use the same image and the same specular
// material; the index buffer is in the file's order of strips and fans (translucent models draw without depth writes, so the
// order shows). has_parts: each run binds the skin of its sub-object. use_mat: glTF materials (specular term; their image as the
// skin when the engine has none). shadow draws: no skins, no materials. The program is set up (RMG_Begin) when the first run
// comes and again whenever the material's specular state changes.
typedef struct
{
	const rmodel_t	*rm;
	rmg_draw_t		*g;
	int				spec_ok, begun, begun_mat, ok;
	int				first, n, mat, pal, pal_set;
	image_t			*skin;
	int				rebind;					// a run bound another image than the entity's skin: a later run without one binds rm_base_skin again
	float			am, am_set;				// alpha = mask: the run's cutoff and the alpha test state set (-1: off, the default state)
	int				gx, begun_gx;			// the glTF material whose extras (MATX) the run draws with: 1 + index, 0 none
	int				own;					// the run shows the material's own base colour image (its texture transform applies)
	int				ds, ds_set;				// the run is double-sided (no culling) / the culling state set for it
	int				cull_was, cull_mode;	// GL_CULL_FACE and its mode before the first double-sided run
	int				cull_known;				// the two above were read
	int				begun_ds;				// the double-sidedness the program was set up for
	int				pbr, begun_pbr;			// the run is a pbr material's (the pbr program)
} rm_runs_t;

static float	rm_default_cutoff = -1;	// the alpha test cutoff of a run whose material sets none (-1: no alpha test)

// the MATX uniforms of glTF material gx (1 + index) for the run; gx 0: the variant is not used
static void RM_SetMatx (const rmodel_t *rm, rmg_draw_t *g, int gx, int own, int cull_mode)
{
	static const float	ident[6] = { 1, 0, 0, 0, 1, 0 };
	const rm_material_t	*gm;
	int					k;

	g->matx = gx > 0;
	if (!g->matx)
		return;
	gm = &rm->materials[gx - 1];
	memcpy (g->xf[0], own ? gm->xf[RM_TEX_BASE] : ident, sizeof(ident));
	memcpy (g->xf[1], gm->xf[RM_TEX_MR], sizeof(ident));
	memcpy (g->xf[2], gm->xf[RM_TEX_EMIS], sizeof(ident));
	// emission: the image holds texture x factor x strength (Mod_PropsImages); without multitexture there is no emission
	g->emis_tex = (gm->emis_image && qglSelectTextureSGIS && !rm_test_hook) ? gm->emis_image : NULL;
	for (k = 0; k < 3; k++)
		g->emis[k] = g->emis_tex ? 1.0f : 0.0f;
	g->ffront = cull_mode < 0 ? 2 : cull_mode == GL_BACK;		// 2: a single-sided run, every drawn face is a front face
}

static void RM_FlushRun (rm_runs_t *r)
{
	if (!r->n)
		return;
	if (r->ds != r->ds_set && !r->g->shadow && !rm_test_hook)
	{
		// doubleSided (glTF 2.0 3.9.5): no back-face culling for the run. The cull state is read once per draw, and only by a draw that has a
		// double-sided run (a model without one makes no query: no pipeline stall, the state as it was)
		if (!r->cull_known)
		{
			r->cull_was = qglIsEnabled (GL_CULL_FACE);
			qglGetIntegerv (GL_CULL_FACE_MODE, &r->cull_mode);
			r->cull_known = 1;
		}
		if (r->ds)
			qglDisable (GL_CULL_FACE);
		else if (r->cull_was)
			qglEnable (GL_CULL_FACE);
		r->ds_set = r->ds;
	}
	if (!r->begun || r->begun_mat != r->mat || r->begun_gx != r->gx || (r->gx && r->begun_ds != r->ds) || r->begun_pbr != r->pbr || (r->pbr && r->begun_ds != r->ds))
	{
		if (r->pbr)
			RM_SetPbr (r->rm, r->g, r->mat, r->ds ? r->cull_mode : -1);
		else
		{
			r->g->pbr = 0;
			RM_SetSpec (r->rm, r->g, r->mat, r->spec_ok);
			RM_SetMatx (r->rm, r->g, r->gx, r->own, r->ds ? r->cull_mode : -1);
		}
		r->begun_gx = r->gx;
		r->begun_ds = r->ds;
		r->begun_pbr = r->pbr;
		if (rm_test_hook)
			rm_test_hook (r->g->shadow ? 1 : 0, r->g, 0, 0);
		else if (rm_warm)
		{
			RMG_Warm (r->g);			// the program this run selects, built at load; nothing drawn
			r->ok = 0;
		}
		else
			r->ok = RMG_Begin (r->g);
		r->begun = 1;
		r->begun_mat = r->mat;
		r->pal_set = -1;
	}
	if (r->am != r->am_set && !r->g->shadow)
	{
		// alpha = mask CUTOFF: the fixed-function alpha test applies to the program's output
		if (r->am >= 0)
		{
			qglEnable (GL_ALPHA_TEST);
			qglAlphaFunc (GL_GEQUAL, r->am);
		}
		else
		{
			qglDisable (GL_ALPHA_TEST);
			qglAlphaFunc (GL_GREATER, 0.666f);
		}
		r->am_set = r->am;
	}
	if (r->ok && r->g->skin && !rm_test_hook && r->pal_set != r->pal)
	{
		RMG_SetPalette (r->g, r->pal);
		r->pal_set = r->pal;
	}
	if (r->ok)
		RM_DrawRun (r->rm, r->first, r->n);
	r->n = 0;
}

static void RM_SubmitRuns (const rmodel_t *rm, entity_t *e, rmg_draw_t *g, int has_parts, int objects, unsigned mask, int use_mat, int spec_ok)
{
	rm_runs_t	r;
	int			c;

	if (!(e->renderfx2 & RF2_KPX_EXACT_INVIS))
		mask &= ~(unsigned)rm->dismember_block_mask;

	memset (&r, 0, sizeof(r));
	r.rm = rm;
	r.g = g;
	r.spec_ok = spec_ok;
	r.ok = 1;
	r.begun_mat = -2;
	r.pal_set = -1;
	r.am = r.am_set = -1;
	r.ds_set = 0;				// 0: culling as the draw found it
	r.begun_ds = -1;
	r.cull_mode = GL_FRONT;

	for (c = 0; c < rm->num_meshes; c++)
	{
		const rm_mesh_t	*mesh = &rm->meshes[c];
		image_t			*skin = NULL;
		int				mat = -1, own_img = 0, gx = 0, ds = 0, own = 0, pbr = 0;
		float			am = rm_default_cutoff;
		const rm_material_t	*gm = mesh->material > 0 ? &rm->materials[mesh->material - 1] : NULL;

		if (objects && RM_ObjectHidden (mesh->object, mask))
		{
			// sub-object hidden: ends the run
			RM_FlushRun (&r);
			continue;
		}
		if (use_mat)
		{
			const rm_matprops_t	*m = &rm->mats[mesh->mat];

			if (m->spec)
				mat = mesh->mat;
			own_img = m->image && m->skin != RMP_SKIN_ENGINE;
			if (m->image && (rm_skin_missing || own_img))
				skin = m->image;				// skin = embedded / PATH: the model's own image wins over the original's skin, entity skins and part skins
			if (m->num_skinvars)
			{
				// skin N = PATH: the image for skin number N (the entity's skinnum, or the part skin of the sub-object, pain-skin slots included)
				image_t	*v = RM_SkinVar (m, has_parts ? RM_PartSkinIndex (e, mesh->object) : rm_ent_skinidx);

				if (v)
				{
					skin = v;
					own_img = 1;
				}
			}
			if (m->alpha == RMP_ALPHA_MASK)
				am = m->alpha_value;
		}
		if (use_mat && rm_pbr_draw && !g->shell && !g->shadow && !g->refl && !g->notex && rm->mats[mesh->mat].shading == RMP_SHADING_PBR && rm->mats[mesh->mat].pbr_done)
		{
			// a pbr material: its own base colour (skin N = PATH for the entity's skin number), the pbr program
			const rm_matprops_t	*m = &rm->mats[mesh->mat];
			image_t				*v = m->num_skinvars ? RM_SkinVar (m, has_parts ? RM_PartSkinIndex (e, mesh->object) : rm_ent_skinidx) : NULL;

			pbr = 1;
			mat = mesh->mat;
			skin = v ? v : m->pbr_base;
			own_img = 1;
		}
		if (has_parts && !own_img)
			skin = RM_SkinForPart (e, mesh->object);
		if (pbr)
			ds = gm ? gm->double_sided : 0;
		else if (gm)
		{
			// glTF material extras. Double-sided in every draw but the shadow; the MATX variant (back-face lighting, emission,
			// texture transforms) in lit pass-0 draws
			ds = gm->double_sided;
			own = skin && skin == gm->image;
			if (use_mat && !g->shell && !g->shadow && !g->refl && (gm->double_sided || gm->emis[0] > 0 || gm->emis[1] > 0 || gm->emis[2] > 0 || gm->has_xf))
				gx = mesh->material;
		}
		if (r.n && (skin != r.skin || mat != r.mat || mesh->palette != r.pal || am != r.am || gx != r.gx || ds != r.ds || own != r.own || pbr != r.pbr))
			RM_FlushRun (&r);
		if (!r.n)
		{
			r.first = mesh->first_index;
			r.skin = skin;
			r.mat = mat;
			r.pal = mesh->palette;
			r.am = am;
			r.gx = gx;
			r.ds = ds;
			r.own = own;
			r.pbr = pbr;
			if (skin)
			{
				GL_Bind (skin->texnum);
				r.rebind = skin != rm_base_skin;
			}
			else if (r.rebind && rm_base_skin)
			{
				GL_Bind (rm_base_skin->texnum);
				r.rebind = 0;
			}
		}
		r.n += mesh->num_indexes;
	}
	RM_FlushRun (&r);
	if (r.ds_set > 0 && r.cull_was)
		qglEnable (GL_CULL_FACE);			// (a later single-sided run already put it back otherwise)
	if (r.am_set >= 0)
	{
		qglDisable (GL_ALPHA_TEST);
		qglAlphaFunc (GL_GREATER, 0.666f);
	}
	if (r.begun)
	{
		if (rm_test_hook)
			rm_test_hook (3, g, 0, 0);
		else if (r.ok && !rm_warm)
			RMG_End ();
	}
}

// a normal of the table, or a zero vector for an index past it
static const float *RM_TableNormal (int normal_index)
{
	return normal_index < NUMVERTEXNORMALS ? r_avertexnormals[normal_index] : zero_normal;
}

// a pose vertex of a frame as stored (floats of a replacement, else the compressed bytes)
static void RM_FrameVert (const rmodel_t *rm, int frame, int pose_vert, float *out)
{
	const size_t	offset = (size_t)frame * rm->num_poseverts + pose_vert;
	int				axis;

	for (axis = 0; axis < 3; axis++)
		out[axis] = rm->fpos ? rm->fpos[offset * 3 + axis] : rm->vframes[offset].v[axis];
}

// r_animdebug 2: the three-frame pose of the first vertices from the shader's streams, the CPU pose and the frame data, compared
static void RM_Blend3Check (const rmodel_t *rm, const entity_t *ent, const int *frames, const float *weights, float ent_backlerp, const float *move_delta)
{
	const rmg_draw_t	*draw = &rm_gd;
	int					count = rm->num_poseverts < 16 ? rm->num_poseverts : 16, cpu_posed = !(ent->flags & RF_SHELL_MASK), pose_vert, axis, f;
	double				max_diff = 0;

	for (pose_vert = 0; pose_vert < count; pose_vert++)
	{
		float		stored[3][3], shader_pos[3], expected[3];
		const float	*cpu_pos = cpu_posed ? RM_PoseVert (pose_vert) : NULL;

		for (f = 0; f < 3; f++)
			RM_FrameVert (rm, frames[f], pose_vert, stored[f]);
		for (axis = 0; axis < 3; axis++)
		{
			shader_pos[axis] = stored[0][axis] * draw->frontv[axis] + stored[1][axis] * draw->backv[axis] + stored[2][axis] * draw->thirdv[axis] + draw->move[axis];
			expected[axis] = ent_backlerp * move_delta[axis];
			for (f = 0; f < 3; f++)
				expected[axis] += weights[f] * (stored[f][axis] * rm->frames[frames[f]].scale[axis] + rm->frames[frames[f]].translate[axis]);
			if (fabs (shader_pos[axis] - expected[axis]) > max_diff)
				max_diff = fabs (shader_pos[axis] - expected[axis]);
			if (cpu_pos)
			{
				if (fabs (shader_pos[axis] - cpu_pos[axis]) > max_diff)
					max_diff = fabs (shader_pos[axis] - cpu_pos[axis]);
				if (fabs (cpu_pos[axis] - expected[axis]) > max_diff)
					max_diff = fabs (cpu_pos[axis] - expected[axis]);
			}
		}
	}
	R_Printf (PRINT_ALL, "animcheck h=%i frames=%i,%i,%i weights=%.5f,%.5f,%.5f: pose of the first %i vertices (streams / CPU / frame data) differs by at most %g\n",
		ent->anim, frames[0], frames[1], frames[2], weights[0], weights[1], weights[2], count, max_diff);
}

// r_showbbox: the boxes of the sub-objects in this frame, as translucent quads
static void RM_DrawObjectBoxes (const rmodel_t *rm, const entity_t *ent)
{
	int		object;

	GL_Bind (r_particletexture->texnum);
	GL_TexEnv (GL_MODULATE);
	for (object = 0; object < rm->num_objects; object++)
	{
		const dmdxbbox_t	*box = &rm->object_bounds[(size_t)rm->num_frames * object + ent->frame];
		float				x0 = box->mins[0], y0 = box->mins[1], z0 = box->mins[2], x1 = box->maxs[0], y1 = box->maxs[1], z1 = box->maxs[2];

		qglDisable (GL_BLEND);
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		qglEnable (GL_BLEND);
		qglColor4f (0.5f, 0.5f, 0.5f, 0.3f);
		qglBegin (GL_QUADS);
		qglTexCoord2f (0.4f, 0.4f);
		qglVertex3f (x0, y0, z0); qglVertex3f (x1, y0, z0); qglVertex3f (x1, y0, z1); qglVertex3f (x0, y0, z1);
		qglVertex3f (x0, y1, z0); qglVertex3f (x0, y0, z0); qglVertex3f (x0, y0, z1); qglVertex3f (x0, y1, z1);
		qglVertex3f (x1, y1, z0); qglVertex3f (x0, y1, z0); qglVertex3f (x0, y1, z1); qglVertex3f (x1, y1, z1);
		qglVertex3f (x1, y0, z0); qglVertex3f (x1, y1, z0); qglVertex3f (x1, y1, z1); qglVertex3f (x1, y0, z1);
		qglVertex3f (x0, y0, z1); qglVertex3f (x1, y0, z1); qglVertex3f (x1, y1, z1); qglVertex3f (x0, y1, z1);
		qglVertex3f (x0, y0, z0); qglVertex3f (x0, y1, z0); qglVertex3f (x1, y1, z0); qglVertex3f (x1, y0, z0);
		qglEnd ();
	}
}

// An RF2_SURF_ALPHA model with an alpha skin (RF_REFL_MAP) is blended without depth writes, so its far faces could draw over
// its near ones. Drawing its depth first prevents that. A fading entity (RF_TRANSLUCENT) is left out: what is behind it must show.
static int RM_DrawsDepthFirst (const entity_t *ent, int pass)
{
	return pass == 0 && (ent->renderfx2 & RF2_SURF_ALPHA) && (ent->flags & RF_REFL_MAP) && !(ent->flags & RF_TRANSLUCENT);
}

// draws only the model's depth, where its skin is at least as opaque as alpha = mask's default cutoff
static void RM_SubmitDepthFirst (const rmodel_t *rm, entity_t *ent, rmg_draw_t *draw, int has_parts, unsigned hidden_mask, int spec_ok)
{
	GLboolean	depth_write;

	qglGetBooleanv (GL_DEPTH_WRITEMASK, &depth_write);
	qglColorMask (GL_FALSE, GL_FALSE, GL_FALSE, GL_FALSE);
	qglDepthMask (GL_TRUE);
	rm_default_cutoff = RMP_MASK_CUTOFF;
	RM_SubmitRuns (rm, ent, draw, has_parts, rm->has_objects, hidden_mask, 1, spec_ok);
	rm_default_cutoff = -1;
	if (rm_base_skin)
		GL_Bind (rm_base_skin->texnum);
	qglColorMask (GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
	qglDepthMask (depth_write);
}

static void RM_SubmitMesh (rmodel_t *rm, entity_t *ent, int pass, float backlerp, unsigned hidden_mask)
{
	rmg_draw_t			*draw = &rm_gd;
	const ranim_req_t	*req = RM_AnimRequest (ent);
	const int			num_verts = rm->num_poseverts;
	const dtrivertx_t	*frame_verts = rm->vframes + (size_t)ent->frame * num_verts;
	const dtrivertx_t	*oldframe_verts = rm->vframes + (size_t)ent->oldframe * num_verts;
	const rm_matprops_t	*first_mat = RM_FirstMat (rm);
	const rm_props_t	*props = &rm->props;
	const rm_frame_t	*frame_data, *oldframe_data, *frame3_data;
	const float			ent_backlerp = backlerp;
	float				weights[3] = {1, 0, 0}, frontlerp, delta[3], forward[3], right[3], up[3], move_delta[3];
	int					anim_frames[3], frame = ent->frame, oldframe = ent->oldframe, frame3 = 0, blend3 = 0, same, num_lights, spec_ok = 0, i, c;

	if (req && req->num_samples <= 0)
		req = NULL;

	// 1. the pose: the entity's frames, or what its animation request resolves to
	same = ent->frame == ent->oldframe || (ent->renderfx2 & RF2_8);
	if (req && !rm->skel)
	{
		int		count = RM_AnimFrames (rm, req, glcaps.max_vertex_attribs >= GLA_COUNT ? 3 : 2, anim_frames, weights);

		if (count == 1)
		{
			frame = oldframe = anim_frames[0];
			backlerp = 0;
		}
		else if (count == 2)
		{
			frame = anim_frames[0];
			oldframe = anim_frames[1];
			backlerp = weights[1];
		}
		else if (count == 3)
		{
			frame = anim_frames[0];
			oldframe = anim_frames[1];
			frame3 = anim_frames[2];
			blend3 = 1;
		}
		if (count > 0)
			same = frame == oldframe;
	}
	frontlerp = 1.0f - backlerp;
	frame_data = &rm->frames[frame];
	oldframe_data = &rm->frames[oldframe];
	frame3_data = &rm->frames[frame3];

	// 2. the entity's move in its own axes, the frame translates and the vertex scales
	VectorSubtract (ent->oldorigin, ent->origin, delta);
	AngleVectors (ent->angles, forward, right, up);
	move_delta[0] = DotProduct (delta, forward);
	move_delta[1] = -DotProduct (delta, right);
	move_delta[2] = DotProduct (delta, up);

	memset (draw, 0, sizeof(*draw));
	draw->rm = rm;
	draw->frame = frame;
	draw->oldframe = oldframe;
	if (blend3)
	{
		for (c = 0; c < 3; c++)
		{
			draw->move[c] = ent_backlerp * move_delta[c] + weights[0] * frame_data->translate[c] + weights[1] * oldframe_data->translate[c] + weights[2] * frame3_data->translate[c];
			draw->frontv[c] = weights[0] * frame_data->scale[c];
			draw->backv[c] = weights[1] * oldframe_data->scale[c];
			draw->thirdv[c] = weights[2] * frame3_data->scale[c];
			draw->nw[c] = weights[c];
		}
		draw->blend3 = 1;
		draw->frame3 = frame3;
	}
	else
	{
		for (c = 0; c < 3; c++)
		{
			draw->move[c] = backlerp * (move_delta[c] + oldframe_data->translate[c]) + frontlerp * frame_data->translate[c];
			if (same)
				draw->frontv[c] = frame_data->scale[c];
			else
			{
				draw->frontv[c] = frontlerp * frame_data->scale[c];
				draw->backv[c] = backlerp * oldframe_data->scale[c];
			}
		}
	}
	draw->backlerp = backlerp;

	// the same pose for the vertices the CPU reads
	memset (&rm_pose, 0, sizeof(rm_pose));
	rm_pose.rm = rm;
	rm_pose.e = ent;
	rm_pose.frame = frame;
	rm_pose.oldframe = oldframe;
	rm_pose.same = same;
	rm_pose.blend3 = blend3;
	rm_pose.frame3 = frame3;
	VectorCopy (draw->move, rm_pose.move);
	if (same && !blend3)
	{
		VectorCopy (frame_data->scale, rm_pose.sa);
		VectorCopy (oldframe_data->scale, rm_pose.sb);
	}
	else
	{
		VectorCopy (draw->frontv, rm_pose.sa);
		VectorCopy (draw->backv, rm_pose.sb);
		if (blend3)
			VectorCopy (draw->thirdv, rm_pose.sc);
	}

#ifdef KP_OPTIONAL_RAGDOLL
	if (pass == 0 && rm->raw_mdx && !rm->skel && currentmodel)
	{
		rd_scene_binding rd_b;
		if (rd_renderer_binding (ent, &rd_b))
		{
			for (i = 0; i < rm->num_poseverts; i++)
				RM_PoseVert (i);
			if (rd_renderer_process_mesh (ent, currentmodel->name, rm->raw_mdx, rm->raw_mdx_bytes, (uint32_t)rm->num_poseverts, s_lerped))
			{
				draw->rd_override = 1;
				draw->rd_points = (const float (*)[4])s_lerped;
				draw->rd_normals = rd_renderer_normals (ent);
				VectorSet (draw->frontv, 1.0f, 1.0f, 1.0f);
				VectorClear (draw->backv);
				VectorClear (draw->move);
				backlerp = 0.0f;
				blend3 = 0;
				draw->blend3 = 0;
			}
		}
	}
#endif

	// skeletal replacements: the joint matrices
	if (rm->skel)
	{
		if (req)
			RM_SkelPoseReq (rm->skel, rm->num_frames, req, rm_mats);
		else
			RM_SkelPose (rm->skel, ent->frame, ent->oldframe, backlerp, same, rm_mats);
		draw->skin = 1;
		draw->mats = rm_mats;
	}

	rm_cur_req = req;
	if (req && RM_AnimDebug ())
	{
		float	modelview[16];
		char	text[512];
		int		used = 0;

		qglGetFloatv (GL_MODELVIEW_MATRIX, modelview);
		text[0] = 0;
		for (i = 0; i < 16 && used < (int)sizeof(text) - 32; i++)
		{
			Com_sprintf (text + used, sizeof(text) - used, i ? ",%.5f" : "%.5f", modelview[i]);
			used += (int)strlen (text + used);
		}
		R_Printf (PRINT_ALL, "animdraw h=%i frames=%i,%i,%i b3=%i aw=%.5f,%.5f,%.5f bl=%.5f drops=%i samples=%i s0=%.4f/%.4f off=%.5f,%.5f,%.5f ang=%.5f,%.5f,%.5f mv=%s\n",
			ent->anim, frame, oldframe, frame3, blend3, weights[0], weights[1], weights[2], backlerp, RM_AnimFrameDrops (), req->num_samples,
			req->samples[0].pos, req->samples[0].weight, req->offset[0], req->offset[1], req->offset[2], req->angles[0], req->angles[1], req->angles[2], text);
	}

	// 3. alpha, debug
	draw->alpha = (ent->flags & RF_TRANSLUCENT) ? ent->alpha : 1.0f;
	if (first_mat && first_mat->alpha == RMP_ALPHA_BLEND && first_mat->alpha_value != 1)
		draw->alpha *= first_mat->alpha_value;
	draw->notex = r_debug_lighting->value != 0;

	// 4. lighting
	num_lights = ml_count < RMG_NUM_LIGHTS ? ml_count : RMG_NUM_LIGHTS;
	if (pass == 2)
	{
		draw->light = RMG_LIGHT_CONST;
		VectorCopy (shadelight, draw->shade);
		draw->alpha = r_outline_mask_mode ? 2.0f : 1.0f;
		draw->shell = 2;
		draw->refl = 0;
		draw->notex = 1;
		draw->no_flashlight = 1;
	}
	else if (ent->flags & RF_SHELL_MASK)
	{
		draw->light = RMG_LIGHT_CONST;
		VectorCopy (shadelight, draw->shade);
		draw->shell = 1;
		if (same && props->shell_normals == RMP_SHELL_RETAIL)
			draw->shell_normals = RM_ShellNormalsU6 (rm, frame);
	}
	else
	{
		if (ml_directional)
		{
			if (props->directional == RMP_DIR_LIGHTS)
			{
				draw->light = RMG_LIGHT_DIR;
				for (i = 0; i < num_lights; i++)
				{
					VectorCopy (ml_dirs[i], draw->lightvec[i]);
					VectorCopy (ml_shade[i], draw->lightcol[i]);
					if (props->differs & RMP_D_RGB)
						for (c = 0; c < 3; c++)
							draw->lightcol[i][c] *= props->rgb[c];
					if (rm_ent_tint_on)
						for (c = 0; c < 3; c++)
							draw->lightcol[i][c] *= rm_ent_tint[c];
				}
				VectorCopy (ml_post.floor_color, draw->post_floor);
				draw->post_floor[3] = ml_post.floor_k;
				VectorCopy (ml_post.dlight, draw->post_dlight);
				if (rm_ent_tint_on)
				{
					for (c = 0; c < 3; c++)
					{
						draw->post_floor[c] *= rm_ent_tint[c];
						draw->post_dlight[c] *= rm_ent_tint[c];
					}
				}
				draw->post_opt[0] = ml_post.keep_hue ? 1.0f : 0.0f;
				draw->post_opt[1] = ml_post.glow ? 1.0f : 0.0f;
				draw->post_opt[2] = ml_post.glow_pulse;
				draw->post_opt[3] = ml_post.glow_floor;
			}
			else if (num_verts > 0)
			{
				// one colour for the whole model: vertex 3 lit by the model lights
				const int	lit_vert = num_verts > 3 ? 3 : 0;
				const int	normal_a = frame_verts[lit_vert].lightnormalindex, normal_b = oldframe_verts[lit_vert].lightnormalindex;

				ML_VertexLight (lit_vert, normal_a, normal_b, backlerp);
				VectorCopy (OutVertexColors[lit_vert], shadelight);
				if (props->differs & RMP_D_RGB)
					for (c = 0; c < 3; c++)
						shadelight[c] *= props->rgb[c];
				if (rm_ent_tint_on)
					for (c = 0; c < 3; c++)
						shadelight[c] *= rm_ent_tint[c];
				draw->light = RMG_LIGHT_CONST;
				VectorCopy (shadelight, draw->shade);

				if (rm->num_materials > 0)
				{
					// back faces of double-sided materials: the same vertex lit with the normal reversed
					const float	*dir_a = RM_TableNormal (normal_a), *dir_b = RM_TableNormal (normal_b);
					float		back_normal[3];
					int			light;

					for (c = 0; c < 3; c++)
					{
						back_normal[c] = -(dir_a[c] * (1.0f - backlerp) + dir_b[c] * backlerp);
						draw->shade_b[c] = rm_lfv_ambient;
					}
					VectorNormalize (back_normal);
					for (light = 0; light < ml_count && light < 12; light++)
					{
						float	facing = DotProduct (ml_dirs[light], back_normal);

						if (facing < 0)
							continue;
						if (facing > 1)
							facing = 1;
						for (c = 0; c < 3; c++)
							draw->shade_b[c] += facing * ml_shade[light][c];
					}
					ML_PostFloor (draw->shade_b, back_normal[2]);
					for (c = 0; c < 3; c++)
						if (draw->shade_b[c] > 1)
							draw->shade_b[c] = 1;
					ML_PostFinish (draw->shade_b);
					for (c = 0; c < 3; c++)
					{
						if (props->differs & RMP_D_RGB)
							draw->shade_b[c] *= props->rgb[c];
						if (rm_ent_tint_on)
							draw->shade_b[c] *= rm_ent_tint[c];
					}
				}
			}
			else
			{
				draw->light = RMG_LIGHT_CONST;
				VectorCopy (shadelight, draw->shade);
			}
		}
		else
		{
			draw->light = RMG_LIGHT_BASE;
			VectorCopy (shadelight, draw->shade);
			draw->dots = shadedots;
			if (rm->num_materials > 0)
				RM_RowLightDir (shadedots, draw->ldir);
			if (props->lighting == RMP_LIGHT_FLAT || (ent->flags & RF_FULLBRIGHT))
				draw->light = RMG_LIGHT_CONST;
			if (draw->light == RMG_LIGHT_BASE && props->normals != RMP_NORMALS_TABLE)
			{
				draw->light = RMG_LIGHT_SMOOTH;
				RM_RowLightDir (shadedots, draw->ldir);
			}
#ifdef KP_OPTIONAL_RAGDOLL
			if (draw->rd_override && draw->rd_normals && draw->light == RMG_LIGHT_BASE)
			{
				draw->light = RMG_LIGHT_SMOOTH;
				RM_RowLightDir (shadedots, draw->ldir);
			}
#endif
		}

		draw->refl = (pass == 1);
		draw->refl_vlos = em_ray_per_vertex != 0;

		// specular: the dominant light in model space
		if (props->spec_any && pass == 0)
		{
			float	light_dir[3] = {0, 0, 0}, light_col[3] = {0, 0, 0}, length;

			if (draw->light == RMG_LIGHT_DIR)
			{
				for (i = 0; i < num_lights; i++)
				{
					float	luma = 0.299f * draw->lightcol[i][0] + 0.587f * draw->lightcol[i][1] + 0.114f * draw->lightcol[i][2];

					VectorMA (light_dir, luma, draw->lightvec[i], light_dir);
					VectorAdd (light_col, draw->lightcol[i], light_col);
				}
			}
			else
			{
				RM_RowLightDir (shadedots, light_dir);
				VectorCopy (shadelight, light_col);
			}
			length = VectorLength (light_dir);
			if (length > 1e-6f)
			{
				float	eye_delta[3];

				VectorScale (light_dir, 1.0f / length, draw->sdir);
				VectorCopy (light_col, rm_spec_col);
				rm_spec_max = light_col[0];
				if (light_col[1] > rm_spec_max)
					rm_spec_max = light_col[1];
				if (light_col[2] > rm_spec_max)
					rm_spec_max = light_col[2];
				rm_env_engine = (env_refl_image && qglSelectTextureSGIS && !rm_test_hook) ? env_refl_image : NULL;
				if (rm_warm && qglSelectTextureSGIS && !rm_env_engine)
					rm_env_engine = r_notexture;		// so the program with the environment is the one built
				draw->env = rm_env_engine;
				VectorSubtract (em_vieworg, em_trans, eye_delta);
				for (c = 0; c < 3; c++)
					draw->eye[c] = em_rot[c] * eye_delta[0] + em_rot[3 + c] * eye_delta[1] + em_rot[6 + c] * eye_delta[2];
				spec_ok = 1;
			}
		}

		draw->no_flashlight = (pass == 1 || ((ent->flags & RF_WEAPONMODEL) && (ent->renderfx2 & RF2_NOSHADOW))) ? 1 : 0;
		if (pass == 1 || draw->light == RMG_LIGHT_DIR || (!draw->no_flashlight && FL_ActiveCount () > 0))
		{
			if (pass == 0 && !draw->no_flashlight && FL_ActiveCount () > 0)
			{
				/* Exact OpenGL entity transform matching R_RotateForEntity (with pitch negated) + RM_RigidApply + ent->scale */
				const float d2r = (float)(M_PI / 180.0);
				float yaw = ent->angles[YAW] * d2r;
				float pitch = ent->angles[PITCH] * d2r;
				float roll = -ent->angles[ROLL] * d2r;
				float cy = cosf (yaw), sy = sinf (yaw);
				float cp = cosf (pitch), sp = sinf (pitch);
				float cr = cosf (roll), sr = sinf (roll);
				float r[9], t[3];
				int k;
				const int fl_vr_mirror = (ent->flags & RF_WEAPONMODEL) && !(ent->renderfx2 & RF2_NOSHADOW)
					&& GL_VR_EyeActive () && GL_VR_WantLeftHandedWeapon ();

				r[0] = cy * cp;  r[1] = cy * sp * sr - sy * cr;  r[2] = cy * sp * cr + sy * sr;
				r[3] = sy * cp;  r[4] = sy * sp * sr + cy * cr;  r[5] = sy * sp * cr - cy * sr;
				r[6] = -sp;      r[7] = cp * sr;                 r[8] = cp * cr;
				if (fl_vr_mirror)
				{
					r[1] = -r[1];
					r[4] = -r[4];
					r[7] = -r[7];
				}
				VectorCopy (ent->origin, t);

				if (rm_rg_on)
				{
					float nr[9];
					int row, col;
					t[0] += r[0] * rm_rg_t[0] + r[1] * rm_rg_t[1] + r[2] * rm_rg_t[2];
					t[1] += r[3] * rm_rg_t[0] + r[4] * rm_rg_t[1] + r[5] * rm_rg_t[2];
					t[2] += r[6] * rm_rg_t[0] + r[7] * rm_rg_t[1] + r[8] * rm_rg_t[2];
					for (row = 0; row < 3; row++)
						for (col = 0; col < 3; col++)
							nr[row * 3 + col] = r[row * 3 + 0] * rm_rg_r[col]
								+ r[row * 3 + 1] * rm_rg_r[3 + col]
								+ r[row * 3 + 2] * rm_rg_r[6 + col];
					memcpy (r, nr, sizeof(r));
				}

				if (ent->scale != 0.0f)
				{
					float grow = ent->scale + 1.0f;
					float zoff = (ent->renderfx2 & RF2_SCALE_NO_ZOFF) ? 0.0f : (ent->scale * 24.0f);
					if (grow < 0.01f)
						grow = 0.01f;
					t[0] += r[2] * zoff * grow;
					t[1] += r[5] * zoff * grow;
					t[2] += r[8] * zoff * grow;
					for (k = 0; k < 9; k++)
						r[k] *= grow;
				}
				memcpy (draw->rot, r, sizeof(draw->rot));
				VectorCopy (t, draw->trans);
			}
			else if (ent->scale != 0.0f)
			{
				float grow = ent->scale + 1.0f;
				float zoff = (ent->renderfx2 & RF2_SCALE_NO_ZOFF) ? 0.0f : (ent->scale * 24.0f);
				int k;
				if (grow < 0.01f)
					grow = 0.01f;
				for (k = 0; k < 9; k++)
					draw->rot[k] = em_rot[k] * grow;
				draw->trans[0] = em_trans[0] + em_rot[2] * zoff * grow;
				draw->trans[1] = em_trans[1] + em_rot[5] * zoff * grow;
				draw->trans[2] = em_trans[2] + em_rot[8] * zoff * grow;
			}
			else
			{
				memcpy (draw->rot, em_rot, sizeof(draw->rot));
				VectorCopy (em_trans, draw->trans);
			}
			VectorCopy (em_vieworg, draw->vieworg);
			VectorCopy (em_eye_ray, draw->los);
		}
		if (rm_pbr_draw && pass == 0)
			RM_PbrLights (rm, draw);
	}

	// 5. r_animdebug 2: the three-frame pose checked
	if (blend3 && RM_AnimDebug () >= 2)
	{
		int		frames3[3];

		frames3[0] = frame;
		frames3[1] = oldframe;
		frames3[2] = frame3;
		RM_Blend3Check (rm, ent, frames3, weights, ent_backlerp, move_delta);
	}

	// 6. submission, after the depth alone for an RF2_SURF_ALPHA model
	{
		const int		has_parts = rm->has_objects && pass == 0 && ent->has_parts;
		unsigned		submit_mask;

		if (!(ent->renderfx2 & RF2_KPX_EXACT_INVIS))
			hidden_mask &= ~(unsigned)rm->dismember_block_mask;
		submit_mask = rm->has_objects ? hidden_mask : 0;
		if (pass != 2)
			RM_PropsDraw (rm, draw, pass);
		if (!rm_warm && !rm_test_hook && RM_DrawsDepthFirst (ent, pass))
			RM_SubmitDepthFirst (rm, ent, draw, has_parts, submit_mask, spec_ok);
		RM_SubmitRuns (rm, ent, draw, has_parts, rm->has_objects, submit_mask, pass == 0, spec_ok);
	}

	// 7. emitters
	if (pass == 0 && rm->num_emitters > 0 && !(r_newrefdef.rdflags & RDF_PAUSED) && !r_sfx_pause->value && !rm_warm)
		RM_Emit (rm, hidden_mask, frame_verts);

	// 8. r_showbbox
	if (r_showbbox->value && rm->object_bounds && !rm_warm)
		RM_DrawObjectBoxes (rm, ent);
}

//=============================================================================
// shadows (was GL_DrawAliasShadow / GL_DrawAliasShadowMDX): the projection is a shader variant of the pose

// The darkness of the model's shadow: at most 0.5, less 0.004 for each unit the model is above the floor under it, times the entity's alpha
// when it is translucent. 0: no shadow (the floor is not below the eye, or the model is too high for any).
static float RM_ShadowAlpha (const entity_t *ent)
{
	float	alpha;

	if (lightspot[2] >= r_origin[2])
		return 0;
	alpha = 0.7f - (ent->origin[2] - lightspot[2]) * 0.004f;
	if (alpha > 0.5f)
		alpha = 0.5f;
	if (ent->flags & RF_TRANSLUCENT)
		alpha *= ent->alpha;
	return alpha;
}

// The strongest light for the shadow of the model: of its static lights and the dynamic lights, the one with the largest brightest colour
// component times its radius, over its distance (more than 2 for any to count). A light more than 24 units below the model does not count,
// nor, when the model has several static lights, one more than 150 above it. dir is the horizontal part of the unit vector from the model to
// that light (the vertical part of a light below the model is 0.1), turned by the model's yaw into the frame of the shadow's transform;
// zero without a light. The shadow is cast away from it.
static void RM_ShadowDirection (const entity_t *ent, float *dir)
{
	const model_lighting_t	*lighting = &ent->model_lighting;
	float					best = 2, x = 0, y = 0, yaw_rad = ent->angles[1] / 180 * M_PI, c, s;
	int						i, count = lighting->num_dir_lights < MAX_MODEL_DIR_LIGHTS ? lighting->num_dir_lights : MAX_MODEL_DIR_LIGHTS;

	for (i = 0; i < count + r_newrefdef.num_dlights; i++)
	{
		const int			is_static = i < count;
		const dlight_t		*dl = is_static ? NULL : &r_newrefdef.dlights[i - count];
		const float			*org = is_static ? lighting->light_orgs[i] : dl->origin;
		const float			*color = is_static ? lighting->light_colors[i] : dl->color;
		float				radius = is_static ? lighting->light_intensities[i] : dl->intensity;
		float				to_light[3], dist, peak, strength;

		VectorSubtract (org, ent->origin, to_light);
		if (to_light[2] < 0.1f)
		{
			if (to_light[2] < -24)
				continue;
			to_light[2] = 0.1f;
		}
		else if (is_static && to_light[2] > 150 && count > 1)
			continue;
		dist = VectorNormalize (to_light);
		peak = color[0] > color[1] ? color[0] : color[1];
		if (color[2] > peak)
			peak = color[2];
		strength = peak * radius / dist;
		if (strength > best)
		{
			best = strength;
			x = to_light[0];
			y = to_light[1];
		}
	}
	c = (float)cos (yaw_rad);
	s = (float)sin (yaw_rad);
	dir[0] = x * c + y * s;
	dir[1] = y * c - x * s;
	dir[2] = 0;
}

// blend: the community patch's shadow, else the one of Kingpin 1.21
static void RM_SubmitShadow (rmodel_t *rm, unsigned hidden_mask, float shadow_alpha, int blend)
{
	entity_t	*ent = currententity;
	rmg_draw_t	shadow;
	const int	mdx_style = rm->props.shadow == RMP_SHADOW_MDX;
	float		height_above = ent->origin[2] - lightspot[2];

	if (!rm_warm && (height_above > 192.0f || height_above < -16.0f))
		return;

	shadow = rm_gd;
	if (blend)
	{
		shadow.shadow = mdx_style ? 2 : 1;
		RM_ShadowDirection (ent, shadow.shadevec);
	}
	else
	{
		if (mdx_style)
		{
			memset (ml_shadowed, 0, sizeof(ml_shadowed));
			if (ml_directional)
			{
				// cast away from the nearest light
				float	nearest_dist = 9999;
				int		light, nearest = -1;

				for (light = 0; light < ml_count && light < 12; light++)
				{
					float	to_light[3], dist;

					if (ml_shadowed[light])
						continue;
					VectorSubtract (ml_origins[light], ent->origin, to_light);
					dist = VectorLength (to_light);
					if (dist < nearest_dist)
					{
						nearest_dist = dist;
						nearest = light;
					}
				}
				if (nearest < 0)
					return;
				VectorSubtract (ent->origin, ml_origins[nearest], shadevector);
				VectorNormalize (shadevector);
				if (shadevector[2] > -0.5f)
				{
					shadevector[2] = -0.5f;
					VectorNormalize (shadevector);
				}
				ml_shadowed[nearest] = 1;
			}
		}
		shadow.shadow = mdx_style ? (ml_directional ? 3 : 2) : 1;
		VectorCopy (shadevector, shadow.shadevec);
		if (shadow.shadow == 2)
			VectorNegate (shadow.shadevec, shadow.shadevec);		// the MDX shadow is projected along -shadevec, as the MD2 one
	}
	shadow.light = RMG_LIGHT_BASE;
	shadow.refl = 0;
	shadow.refl_vlos = 0;
	shadow.spec = 0;
	shadow.alpha = shadow_alpha;
	shadow.lheight = height_above;
	shadow.height = 1 - height_above;
	memcpy (shadow.rot, em_rot, sizeof(shadow.rot));
	VectorCopy (em_trans, shadow.trans);
	RM_SubmitRuns (rm, ent, &shadow, 0, rm->has_objects, hidden_mask, 0, 0);
}

/*
=================
RM_ModelReflects

The two-pass reflection (R_DrawEntitiesOnList sets RF_REFL_MAP: the reflection map first, then the skin blended over it by its alpha).
Decided per model by its first material (the material of the first triangles):
  reflection = none: never; a map (PATH): always;
  auto (the default): the skin has an alpha channel. The skin is the model's own image when the material has one (skin = embedded /
  PATH), else the model's first skin (retail read model->skins[0]->has_alpha). alpha = opaque / mask / blend: the skin's alpha means
  that instead, so auto gives no reflection.
Models that are not alias models keep retail's test.
=================
*/
const rm_matprops_t *RM_FirstMat (const rmodel_t *rm)
{
	if (!rm->num_mats)
		return NULL;
	return &rm->mats[rm->num_meshes > 0 ? rm->meshes[0].mat : 0];
}

int RM_ModelReflects (const model_t *mod)
{
	if (mod->type == mod_alias && mod->rm && mod->rm->num_mats > 0)
	{
		const rm_matprops_t	*m = RM_FirstMat (mod->rm);

		if (m->reflection == RMP_REFL_NONE)
			return 0;
		if (m->reflection == RMP_REFL_MAP)
			return 1;
		if (m->alpha != RMP_ALPHA_AUTO)
			return 0;
		if (m->skin != RMP_SKIN_ENGINE && m->image)
			return m->image->has_alpha;
	}
	return mod->skins[0] && mod->skins[0]->has_alpha;
}

// alpha = blend: the model is drawn in the translucent pass (after the solid world and models, no depth writes), blended by its skin's alpha
int RM_ModelBlends (const model_t *mod)
{
	const rm_matprops_t	*m;

	if (mod->type != mod_alias || !mod->rm || !mod->rm->num_mats)
		return 0;
	m = RM_FirstMat (mod->rm);
	return m->alpha == RMP_ALPHA_BLEND;
}

/*
=================
R_DrawMeshModel

pass: 0 = normal, 1 = reflection map pass (the only callers, R_DrawEntitiesOnList, pass 0 or 1).
=================
*/
static void RM_DrawEntity_ (entity_t *ent, int pass);
void R_DrawMeshModel (entity_t *e, int pass)
{
	PROF_COUNT (PROFC_ALIAS_DRAWS, 1);
	if (pass)
		PROF_COUNT (PROFC_ALIAS_PASS1, 1);
	PROF_BEGIN (pass ? PROF_ALIAS_PASS1 : PROF_ALIAS);
	RM_DrawEntity_ (e, pass);
	PROF_END (pass ? PROF_ALIAS_PASS1 : PROF_ALIAS);
}

// R_LightPoint's colour under directional lighting (scaled) and with a mono lightmap (all channels the largest)
static void RM_LightScale (const rm_props_t *props)
{
	int		c;

	if (ml_directional)
	{
		float	scale = (props->differs & RMP_D_POINTSCALE) ? props->point_scale : 0.4f;

		for (c = 0; c < 3; c++)
			shadelight[c] *= scale;
	}
}

static void RM_MonoLight (void)
{
	if (gl_monolightmap->string[0] != '0')
	{
		float	brightest = shadelight[0];

		if (brightest < shadelight[1])
			brightest = shadelight[1];
		if (brightest < shadelight[2])
			brightest = shadelight[2];
		shadelight[0] = shadelight[1] = shadelight[2] = brightest;
	}
}

// the frame checks of the draw itself: a bad frame or old frame wraps (RF2_MODULUS_FRAME) or resets both to 0
static void RM_DrawFrames (entity_t *ent, int num_frames)
{
	if (ent->frame >= num_frames || ent->frame < 0)
	{
		if (ent->renderfx2 & RF2_MODULUS_FRAME)
		{
			ent->frame %= num_frames;
			ent->oldframe %= num_frames;
		}
		else
		{
			R_Printf (PRINT_ALL, "R_DrawAliasModel (%s): no such frame %d\n", currentmodel ? currentmodel->name : "?", ent->frame);
			ent->frame = ent->oldframe = 0;
		}
	}
	if (ent->oldframe >= num_frames || ent->oldframe < 0)
	{
		if (ent->renderfx2 & RF2_MODULUS_FRAME)
		{
			ent->frame %= num_frames;
			ent->oldframe %= num_frames;
		}
		else
		{
			R_Printf (PRINT_ALL, "R_DrawAliasModel (%s): no such oldframe %d\n", currentmodel ? currentmodel->name : "?", ent->oldframe);
			ent->frame = ent->oldframe = 0;
		}
	}
	// a negative frame keeps a negative remainder: wrap it into range
	if (ent->frame < 0)
		ent->frame += num_frames;
	if (ent->oldframe < 0)
		ent->oldframe += num_frames;
}

static cvar_t	*r_lightlevel_log;		// file the view weapon's light level is appended to on each draw (empty: off)

static void RM_DrawEntity_ (entity_t *ent, int pass)
{
	rmodel_t			*rm = currentmodel->rm;
	const rm_props_t	*props = &rm->props;
	const rm_matprops_t	*first_mat = RM_FirstMat (rm);
	const int			is_weapon = (ent->flags & RF_WEAPONMODEL) != 0;
	const int			vr_eye = GL_VR_EyeActive ();
	const int			left_handed = is_weapon && !vr_eye && r_lefthand->value == 1;
	const int			vr_left_mirror = is_weapon && !(ent->renderfx2 & RF2_NOSHADOW) && vr_eye && GL_VR_WantLeftHandedWeapon ();
	image_t				*skin;
	GLenum				saved_src, saved_dst;
	float				yaw_rad;
	float				glow_pulse = 0, glow_floor = 0.2f;
	float				shadow_alpha = 1;
	const int			shadow_blend = gl_shadowstyle->value != 0;		// the community patch's shadow (blended); else the opaque one of Kingpin 1.21
	int					c;
#ifdef KP_OPTIONAL_RAGDOLL
	vec3_t				rd_light_org;
	float				*rd_light_pos = ent->origin;

	rd_renderer_begin_alias ();
	if (rd_renderer_lighting_origin (ent, rd_light_org) == RD_LIGHT_ORIGIN_MOVED)
		rd_light_pos = rd_light_org;
#endif

	if (ent->renderfx2 & RF2_PASSALPHA)
		ent->flags |= RF_TRANSLUCENT;
	if (pass)
		env_model_image = (first_mat && first_mat->refl_image) ? first_mat->refl_image : env_refl_image;
	if (rm->num_frames <= 0)
		return;
	if (!is_weapon && !rm_warm && RM_Cull (rm, ent))
		return;
	if (is_weapon && r_lefthand->value == 2)
		return;

	RM_EnsurePoseScratch (rm->num_poseverts);

	// directional lighting: the cvar and the entity's flag, or the model's own `lighting` line
	if (props->differs & RMP_D_LIGHTING)
		ml_directional = props->lighting == RMP_LIGHT_DIRECTIONAL && r_directional_lighting->value != 0;
	else
		ml_directional = r_directional_lighting->value != 0 && (ent->renderfx2 & RF2_DIR_LIGHTS);
	if (ent->flags & RF_OVERBRIGHT)
		ml_directional = 0;
	rm_bml_max = props->lights;
	rm_bml_static = props->static_lights;
	rm_lfv_ambient = props->ambient;
	VectorClear (lightspot);

	// the light colour
	rm_ent_tint_on = 0;
	rm_ent_tint[0] = rm_ent_tint[1] = rm_ent_tint[2] = 1.0f;
	if (pass == 0 && !rm_warm && !rm_lightforce.on && R_EntColor_ForEntity (ent, rm_ent_tint))
		rm_ent_tint_on = 1;

	if (pass == 2)
	{
		ml_directional = 0;
		if ((ent->renderfx2 & RF2_KPX_OUTLINE_RED) && (ent->renderfx2 & RF2_KPX_OUTLINE_BLUE))
		{
			/* Team 2 (Nikki's Boyz): Yellow */
			shadelight[0] = 1.00f;
			shadelight[1] = 0.85f;
			shadelight[2] = 0.15f;
		}
		else if (ent->renderfx2 & RF2_KPX_OUTLINE_BLUE)
		{
			/* Crash Squad: Blue */
			shadelight[0] = 0.24f;
			shadelight[1] = 0.62f;
			shadelight[2] = 1.00f;
		}
		else
		{
			/* Dragons / Crenshaw Mafia: Red */
			shadelight[0] = 1.00f;
			shadelight[1] = 0.24f;
			shadelight[2] = 0.18f;
		}
	}
	else if (ent->flags & RF_SHELL_MASK)
	{
		shadelight[0] = (ent->flags & RF_SHELL_RED) ? 1.0f : 0.0f;
		shadelight[1] = (ent->flags & RF_SHELL_GREEN) ? 1.0f : 0.0f;
		shadelight[2] = (ent->flags & RF_SHELL_BLUE) ? 1.0f : 0.0f;
	}
	else if (ent->flags & (RF_FULLBRIGHT | RF_DIMLIGHT) || (ent->renderfx2 & RF2_PASSLIGHT))
	{
		float	level;

		if (!(ent->renderfx2 & RF2_NOSHADOW) && gl_shadows->value)
			R_LightPoint (
#ifdef KP_OPTIONAL_RAGDOLL
				rd_light_pos,
#else
				ent->origin,
#endif
				shadelight);		// for the shadow's ground point
		if (ent->flags & RF_FULLBRIGHT)
			level = (ent->flags & RF_OVERBRIGHT) ? 1.5f : ((props->differs & RMP_D_FULLBRIGHT) ? props->fullbright : 1.0f);
		else if (ent->flags & RF_DIMLIGHT)
			level = (props->differs & RMP_D_DIM) ? props->dim : 0.8f;
		else
			level = (ent->renderfx2 & 0x1f) / 31.0f;
		shadelight[0] = shadelight[1] = shadelight[2] = level;
	}
	else
	{
		R_LightPoint (
#ifdef KP_OPTIONAL_RAGDOLL
			rd_light_pos,
#else
			ent->origin,
#endif
			shadelight);
		RM_LightScale (props);
		if (is_weapon)
		{
			// the player's light level, for the server
			float	brightest = shadelight[0];

			if (shadelight[1] > brightest)
				brightest = shadelight[1];
			if (shadelight[2] > brightest)
				brightest = shadelight[2];
			r_lightlevel->value = 150 * brightest;
			if (!r_lightlevel_log)
				r_lightlevel_log = ri.Cvar_Get ("r_lightlevel_log", "", 0);
			if (r_lightlevel_log->string[0])
			{
				FILE	*log_file = fopen (r_lightlevel_log->string, "ab");

				if (log_file)
				{
					fprintf (log_file, "%d %s %.6f %s\n", r_framecount, currentmodel->name, r_lightlevel->value, props->pbr_any ? "pbr" : "retail");
					fclose (log_file);
				}
			}
		}
		RM_MonoLight ();
	}

	// dynamic lights per vertex (dlight response) and pbr materials: the light point again, without them or scaled
	rm_pbr_draw = pass == 0 && props->pbr_any && !(ent->flags & RF_SHELL_MASK);
	rm_dl_vertex = 0;
	if (((props->differs & RMP_D_DLIGHT) || rm_pbr_draw) && !(ent->flags & (RF_SHELL_MASK | RF_FULLBRIGHT | RF_DIMLIGHT)) && !(ent->renderfx2 & RF2_PASSLIGHT))
	{
		if (props->dlight == RMP_DLIGHT_ORIGIN && !rm_pbr_draw)
			r_lp_dlscale = props->dlight_scale;
		else
		{
			r_lp_dlights = 0;
			rm_dl_vertex = 1;
		}
		R_LightPoint (
#ifdef KP_OPTIONAL_RAGDOLL
			rd_light_pos,
#else
			ent->origin,
#endif
			shadelight);
		r_lp_dlscale = 0;
		r_lp_dlights = 1;
		RM_LightScale (props);
		RM_MonoLight ();
	}

	// adjustments
	if (ent->flags & RF_MINLIGHT)
	{
		float	floor_level = (props->differs & RMP_D_MINLIGHT) ? props->minlight : 0.1f;

		for (c = 0; c < 3; c++)
			if (shadelight[c] > floor_level)
				break;
		if (c == 3)
			shadelight[0] = shadelight[1] = shadelight[2] = floor_level;
	}
	if (ent->flags & RF_GLOW)
	{
		// pulses with the time
		float	pulse, floor_fraction;

		if (props->differs & RMP_D_GLOW)
		{
			pulse = props->glow[0] * (float)sin (r_newrefdef.time * props->glow[1]);
			floor_fraction = props->glow[2];
		}
		else
		{
			pulse = 0.02f * (float)sin (r_newrefdef.time * 7);
			floor_fraction = 0.2f;
		}
		glow_pulse = pulse;
		glow_floor = floor_fraction;
		for (c = 0; c < 3; c++)
		{
			float	lowest = shadelight[c] * floor_fraction;

			shadelight[c] += pulse;
			if (shadelight[c] < lowest)
				shadelight[c] = lowest;
		}
	}
	if ((props->differs & RMP_D_RGB) && !(ent->flags & RF_SHELL_MASK))
		for (c = 0; c < 3; c++)
			shadelight[c] *= props->rgb[c];
	if (rm_ent_tint_on && !(ent->flags & RF_SHELL_MASK))
		for (c = 0; c < 3; c++)
			shadelight[c] *= rm_ent_tint[c];
	if (rm_lightforce.on)
	{
		VectorCopy (rm_lightforce.s, shadelight);
		ml_directional = rm_lightforce.mode == 1;
	}
	if (pass != 2 && RM_IsTeamGrenade (ent, currentmodel))
	{
		static const vec3_t	t1_col = { 1.00f, 0.22f, 0.16f };	// Dragons (Red)
		static const vec3_t	t2_col = { 1.00f, 0.84f, 0.14f };	// Nikki's Boyz (Yellow)
		const float			*tc = (ent->renderfx2 & RF2_TEAM1) ? t1_col : t2_col;
		float				base_l = shadelight[0];

		if (shadelight[1] > base_l) base_l = shadelight[1];
		if (shadelight[2] > base_l) base_l = shadelight[2];
		if (base_l < 0.55f) base_l = 0.55f;
		if (base_l > 1.25f) base_l = 1.25f;
		for (c = 0; c < 3; c++)
			shadelight[c] = shadelight[c] * 0.25f + tc[c] * base_l * 0.95f;
	}

	shadedots = r_avertexnormal_dots[((int)(ent->angles[1] * (SHADEDOT_QUANT / 360.0))) & (SHADEDOT_QUANT - 1)];
	yaw_rad = ent->angles[1] / 180 * M_PI;
	shadevector[0] = (float)cos (-yaw_rad);
	shadevector[1] = (float)sin (-yaw_rad);
	shadevector[2] = 1;
	VectorNormalize (shadevector);

	c_alias_polys += rm->num_tris;

	// GL set-up
	if (ent->flags & RF_DEPTHHACK)
		qglDepthRange (gldepthmin, gldepthmin + 0.3 * (gldepthmax - gldepthmin));
	if (is_weapon)
	{
		// the weapon's own projection (its field of view and near plane)
		qglMatrixMode (GL_PROJECTION);
		qglPushMatrix ();
		qglLoadIdentity ();
		if (left_handed)
			qglScalef (-1, 1, 1);
		R_GunPerspective (R_GunNear ());
		qglMatrixMode (GL_MODELVIEW);
		if (left_handed)
			qglCullFace (GL_BACK);
	}

	qglPushMatrix ();
	ent->angles[PITCH] = -ent->angles[PITCH];
	R_RotateForEntity (ent);
	ent->angles[PITCH] = -ent->angles[PITCH];
	if (vr_left_mirror)
	{
		/* Mirror weapon locally across Y in model space so VR stereo eye parallax stays exact */
		qglScalef (1.0f, -1.0f, 1.0f);
		qglCullFace (GL_BACK);
	}
	RM_RigidApply (RM_AnimRequest (ent));

	// skin
	if (pass == 1)
		skin = env_model_image;
	else if (ent->skin)
		skin = ent->skin;			// custom player skin
	else if (ent->skinnum >= MAX_MD2SKINS || ent->skinnum < 0)
	{
		skin = currentmodel->skins[0];
		if (!skin || skin == r_notexture)
		{
			image_t *fb = RM_FallbackActorSkin (currentmodel);
			if (fb && fb != r_notexture)
				skin = fb;
		}
	}
	else
	{
		skin = currentmodel->skins[ent->skinnum];
		if (!skin)
			skin = currentmodel->skins[0];
		if (!skin || skin == r_notexture)
		{
			image_t *fb = RM_FallbackActorSkin (currentmodel);
			if (fb && fb != r_notexture)
				skin = fb;
		}
	}
	rm_skin_missing = pass == 0 && (!skin || skin == r_notexture);
	rm_ent_skinidx = ent->skin ? -1 : (ent->skinnum >= MAX_MD2SKINS || ent->skinnum < 0) ? 0 : ent->skinnum;
	if (!skin)
		skin = r_notexture;
	GL_Bind (skin->texnum);
	rm_base_skin = skin;

	qglShadeModel (GL_SMOOTH);
	GL_TexEnv (GL_MODULATE);
	GLS_BlendFunc (&saved_src, &saved_dst);
	if (pass == 2)
	{
		if (r_outline_mask_mode)
		{
			qglDisable (GL_BLEND);
		}
		else
		{
			qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			qglEnable (GL_BLEND);
		}
	}
	else if (ent->flags & RF_REFL_MAP)
	{
		if (pass == 0)
		{
			qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			qglEnable (GL_BLEND);
		}
	}
	else if ((ent->flags & RF_TRANSLUCENT) || (pass == 0 && first_mat && first_mat->alpha == RMP_ALPHA_BLEND))
	{
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		qglEnable (GL_BLEND);
	}

	RM_DrawFrames (ent, rm->num_frames);
	if (!r_lerpmodels->value)
		ent->backlerp = 0;

	// the line of sight, the entity transform and the model lights
	if (pass != 2 && (pass != 0 || ml_directional || props->spec_any || rm_dl_vertex || rm_pbr_draw || (!(is_weapon && (ent->renderfx2 & RF2_NOSHADOW)) && FL_ActiveCount () > 0)))
	{
		float	view_dist;

		VectorCopy (r_newrefdef.vieworg, em_vieworg);
		VectorSubtract (ent->origin, r_newrefdef.vieworg, em_eye_ray);
		view_dist = VectorLength (em_eye_ray);
		em_ray_per_vertex = view_dist < ((props->differs & RMP_D_REFLLOS) ? props->refl_los : 196.0f);
		VectorNormalize (em_eye_ray);
		memset (&ml_post, 0, sizeof(ml_post));
		if (ml_directional)
		{
			vec3_t	neg_angles;

			VectorNegate (ent->angles, neg_angles);
			EnvMap_EntityTransform (ent->origin, neg_angles);
			rm_bml_nodl = rm_dl_vertex;
			ML_Gather (
#ifdef KP_OPTIONAL_RAGDOLL
				rd_light_pos
#else
				ent->origin
#endif
			);
			rm_bml_nodl = 0;
			ML_PostSetup (ent, glow_pulse, glow_floor);
			if (rm_lightforce.on)
				memset (&ml_post, 0, sizeof(ml_post));
			if (rm_lightforce.on && rm_lightforce.mode == 1)
			{
				ml_count = rm_lightforce.nl;
				for (c = 0; c < rm_lightforce.nl && c < 12; c++)
				{
					VectorCopy (rm_lightforce.ld[c], ml_dirs[c]);
					VectorCopy (rm_lightforce.lc[c], ml_shade[c]);
				}
			}
			if (rm_warm && ml_count == 0)
			{
				// a stand-in light, so the lit program is the one built
				ml_count = 1;
				VectorSet (ml_dirs[0], 0, 0, 1);
				VectorSet (ml_shade[0], 0.5f, 0.5f, 0.5f);
			}
			if (pass != 2 && RM_IsTeamGrenade (ent, currentmodel))
			{
				static const vec3_t	t1_col = { 1.00f, 0.22f, 0.16f };
				static const vec3_t	t2_col = { 1.00f, 0.84f, 0.14f };
				const float			*tc = (ent->renderfx2 & RF2_TEAM1) ? t1_col : t2_col;
				int					li;

				for (li = 0; li < ml_count && li < 12; li++)
				{
					for (c = 0; c < 3; c++)
						ml_shade[li][c] = ml_shade[li][c] * (0.25f + 0.75f * tc[c]);
				}
				for (c = 0; c < 3; c++)
				{
					ml_post.floor_color[c] = ml_post.floor_color[c] * 0.25f + tc[c] * 0.50f;
					if (ml_post.floor_color[c] < tc[c] * 0.45f)
						ml_post.floor_color[c] = tc[c] * 0.45f;
				}
				if (ml_post.floor_k < 0.55f)
					ml_post.floor_k = 0.55f;
			}
		}
		EnvMap_EntityTransform (ent->origin, ent->angles);
	}

	if (r_debug_lighting->value)
		qglDisable (GL_TEXTURE_2D);
	if (ent->scale)
	{
		float	grow = ent->scale + 1.0f;

		if (grow < 0.01f)
			grow = 0.01f;
		qglPushMatrix ();
		qglScalef (grow, grow, grow);
		if (!(ent->renderfx2 & RF2_SCALE_NO_ZOFF))
			qglTranslatef (0, 0, ent->scale * 24.0f);
	}

	if (!rm_warm)
		PROF_MODELDRAW (ent, pass, rm, ml_directional);
	RM_SubmitMesh (rm, ent, pass, ent->backlerp, ent->invisible_objects);

	if (ent->scale)
		qglPopMatrix ();
	if (r_debug_lighting->value)
		qglEnable (GL_TEXTURE_2D);
	GL_TexEnv (GL_REPLACE);
	qglShadeModel (GL_FLAT);
	qglPopMatrix ();

	if (is_weapon)
	{
		qglMatrixMode (GL_PROJECTION);
		qglPopMatrix ();
		qglMatrixMode (GL_MODELVIEW);
		if (left_handed || vr_left_mirror)
			qglCullFace (GL_FRONT);
	}
	if (ent->flags & RF_DEPTHHACK)
		qglDepthRange (gldepthmin, gldepthmax);

	// the planar shadow
	if (pass == 0 && props->shadow != RMP_SHADOW_NONE && (rm_warm || (!(ent->renderfx2 & RF2_NOSHADOW) && (lightspot[0] || lightspot[1] || lightspot[2])
		&& gl_shadows->value >= 1 && !(ent->flags & (RF_WEAPONMODEL | (shadow_blend ? 0 : RF_TRANSLUCENT)))
		&& (!shadow_blend || (shadow_alpha = RM_ShadowAlpha (ent)) > 0))))
	{
		int		draw_shadow = 1;

		if (gl_shadows->value != 1 && !rm_warm)
		{
			// quality 2: only while the frame rate allows
			if (!ml_shadows_ok)
			{
				if (framerate > 40)
					ml_shadows_ok = 1;
			}
			else if (framerate <= 20)
				ml_shadows_ok = 0;
			draw_shadow = ml_shadows_ok;
		}
		if (draw_shadow)
		{
			GLboolean	depth_write = GL_TRUE;

			if (shadow_blend)
			{
				// the shadow is projected in the frame of the model's position and yaw alone
				qglPushMatrix ();
				qglTranslatef (ent->origin[0], ent->origin[1], ent->origin[2]);
				qglRotatef (ent->angles[1], 0, 0, 1);
			}
			else if (!ml_directional)
			{
				qglPushMatrix ();
				R_RotateForEntity (ent);
			}
			qglDisable (GL_TEXTURE_2D);
			qglDisable (GL_ALPHA_TEST);
			if (shadow_blend)
			{
				// blended, without depth writes, and through the stencil buffer (cleared each frame in R_Clear): a pixel of the floor is darkened by
				// the first shadow triangle drawn on it and by no other, so overlapping triangles and shadows do not darken it twice. Without a
				// stencil buffer the test always passes.
				qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
				qglEnable (GL_BLEND);
				qglGetBooleanv (GL_DEPTH_WRITEMASK, &depth_write);
				qglDepthMask (GL_FALSE);
				qglEnable (GL_STENCIL_TEST);
				qglStencilFunc (GL_EQUAL, 0, ~0u);
				qglStencilOp (GL_KEEP, GL_KEEP, GL_INCR);
			}
			else
				qglDisable (GL_BLEND);
			if (!rm_warm)
				PROF_FEATURE (PROFF_SHADOW);
			RM_SubmitShadow (rm, rm->has_objects ? ent->invisible_objects : 0, rm_warm ? 1 : shadow_alpha, shadow_blend);
			if (shadow_blend)
			{
				qglDisable (GL_STENCIL_TEST);
				qglDepthMask (depth_write);
			}
			qglEnable (GL_TEXTURE_2D);
			qglDisable (GL_BLEND);
			if (shadow_blend || !ml_directional)
				qglPopMatrix ();
		}
	}

	qglDisable (GL_BLEND);
	qglBlendFunc (saved_src, saved_dst);
	qglColor4f (1, 1, 1, 1);
}

/*
=================
RM_WarmModel

At the end of a model's load, every program its resolved materials can select is built, by dry
draws through the real draw path (RM_DrawEntity_ with rm_warm: the runs build their program instead of drawing): pass 0 and the reflection pass
(when the model reflects), table and directional lighting, a shell, the frame lerp and the same frame, an entity near and far (the reflection's line
of sight per vertex or per entity), the shadow styles of the model; the third frame stream (BLEND3) for a model with an animation declaration.
Nothing is drawn, no emitter spawns (Q_rand () is untouched), the cull and the frame-rate rule of the shadows are skipped, the profile counters are not
fed. A program this does not build is built the first time a draw needs it.
=================
*/
void RM_WarmModel (model_t *mod)
{
	entity_t	e;
	refdef_t	saved = r_newrefdef;
	entity_t	*sv_ent = currententity;
	model_t		*sv_mod = currentmodel;
	float		sv_dir = r_directional_lighting->value, sv_sh = gl_shadows->value;
	int			dir, shell, lerp, farv, nf;

	if (!mod || mod->type != mod_alias || !mod->rm || !mod->rm->gpu || !r_worldmodel)
		return;
	nf = mod->rm->num_frames;
	r_newrefdef.num_dlights = 0;
	gl_shadows->value = 1;
	rm_warm = 1;
	RMG_Loading (1);
	for (dir = 0; dir < 2; dir++)
		for (shell = 0; shell < 2; shell++)
			for (lerp = 0; lerp < 2; lerp++)
				for (farv = 0; farv < 2; farv++)
				{
					memset (&e, 0, sizeof(e));
					e.model = mod;
					e.flags = shell ? RF_SHELL_RED : 0;
					e.renderfx2 = dir ? RF2_DIR_LIGHTS : 0;
					e.frame = lerp && nf > 1 ? 1 : 0;
					e.oldframe = 0;
					e.backlerp = lerp ? 0.5f : 0;
					VectorCopy (r_newrefdef.vieworg, e.origin);
					e.origin[0] += farv ? 1000 : 50;
					VectorCopy (e.origin, e.oldorigin);
					r_directional_lighting->value = (float)dir;
					currententity = &e;
					currentmodel = mod;
					if (RM_ModelReflects (mod) && !shell)
						R_DrawMeshModel (&e, 1);
					R_DrawMeshModel (&e, 0);
				}
	RMG_Loading (0);
	rm_warm = 0;
	r_newrefdef = saved;
	currententity = sv_ent;
	currentmodel = sv_mod;
	r_directional_lighting->value = sv_dir;
	gl_shadows->value = sv_sh;
}

int RM_ModelFrameBounds (struct model_s *model, int frame, float *out_anchor3, float *out_zmax)
{
	rmodel_t		*rm;
	const rm_frame_t *f;
	const dtrivertx_t *vf = NULL;
	const float		*fp = NULL;
	float			zmin = 1e9f, zmax = -1e9f;
	float			wx = 0.0f, wy = 0.0f, wz = 0.0f;
	int				i, n_sub0 = 0, n_ring = 0;

	if (!model || model->type != mod_alias || !model->rm)
		return 0;
	rm = model->rm;
	if (rm->num_frames <= 0 || rm->num_poseverts <= 0)
		return 0;
	if (frame < 0)
		frame = 0;
	else if (frame >= rm->num_frames)
		frame = rm->num_frames - 1;

	f = &rm->frames[frame];
	if (rm->fpos)
		fp = rm->fpos + (size_t)frame * (size_t)rm->num_poseverts * 3u;
	else if (rm->vframes)
		vf = rm->vframes + (size_t)frame * (size_t)rm->num_poseverts;
	else
		return 0;

	for (i = 0; i < rm->num_poseverts; i++)
	{
		float z;
		if (rm->vertinfo && !(rm->vertinfo[i] & 1u))
			continue;
		z = fp ? (fp[i * 3 + 2] * f->scale[2] + f->translate[2])
			: ((float)vf[i].v[2] * f->scale[2] + f->translate[2]);
		if (z < zmin)
			zmin = z;
		if (z > zmax)
			zmax = z;
		n_sub0++;
	}
	if (n_sub0 == 0)
	{
		for (i = 0; i < rm->num_poseverts; i++)
		{
			float z = fp ? (fp[i * 3 + 2] * f->scale[2] + f->translate[2])
				: ((float)vf[i].v[2] * f->scale[2] + f->translate[2]);
			if (z < zmin)
				zmin = z;
			if (z > zmax)
				zmax = z;
		}
	}

	if (out_anchor3)
	{
		static const int seam_thug[10]  = { 49, 51, 52, 57, 61, 62, 64, 66, 73, 74 };
		static const int seam_runt[7]   = { 35, 44, 49, 53, 66, 67, 76 };
		static const int seam_chick[9]  = { 46, 72, 77, 82, 105, 110, 119, 120, 132 };
		const int *seam = NULL;
		int seam_n = 0;

		if (rm->vertinfo && rm->num_poseverts == 238)
		{
			seam = seam_thug;
			seam_n = 10;
		}
		else if (rm->vertinfo && rm->num_poseverts == 262)
		{
			seam = seam_runt;
			seam_n = 7;
		}
		else if (rm->vertinfo && rm->num_poseverts == 277)
		{
			seam = seam_chick;
			seam_n = 9;
		}

		if (seam)
		{
			for (i = 0; i < seam_n; i++)
			{
				int vi = seam[i];
				if (vi < 0 || vi >= rm->num_poseverts || !(rm->vertinfo[vi] & 1u))
					continue;
				if (fp)
				{
					wx += fp[vi * 3 + 0] * f->scale[0] + f->translate[0];
					wy += fp[vi * 3 + 1] * f->scale[1] + f->translate[1];
					wz += fp[vi * 3 + 2] * f->scale[2] + f->translate[2];
				}
				else
				{
					wx += (float)vf[vi].v[0] * f->scale[0] + f->translate[0];
					wy += (float)vf[vi].v[1] * f->scale[1] + f->translate[1];
					wz += (float)vf[vi].v[2] * f->scale[2] + f->translate[2];
				}
				n_ring++;
			}
		}

		if (n_ring == 0)
		{
			float band = zmin + 4.5f;
			for (i = 0; i < rm->num_poseverts; i++)
			{
				float x, y, z;
				if (n_sub0 > 0 && rm->vertinfo && !(rm->vertinfo[i] & 1u))
					continue;
				if (fp)
				{
					x = fp[i * 3 + 0] * f->scale[0] + f->translate[0];
					y = fp[i * 3 + 1] * f->scale[1] + f->translate[1];
					z = fp[i * 3 + 2] * f->scale[2] + f->translate[2];
				}
				else
				{
					x = (float)vf[i].v[0] * f->scale[0] + f->translate[0];
					y = (float)vf[i].v[1] * f->scale[1] + f->translate[1];
					z = (float)vf[i].v[2] * f->scale[2] + f->translate[2];
				}
				if (z <= band)
				{
					wx += x;
					wy += y;
					wz += z;
					n_ring++;
				}
			}
		}
		if (n_ring > 0)
		{
			out_anchor3[0] = wx / (float)n_ring;
			out_anchor3[1] = wy / (float)n_ring;
			out_anchor3[2] = wz / (float)n_ring;
		}
		else
		{
			out_anchor3[0] = 0.0f;
			out_anchor3[1] = 0.0f;
			out_anchor3[2] = zmin;
		}
	}
	if (out_zmax)
		*out_zmax = zmax;
	return 1;
}

int RM_ModelPartBBox (struct model_s *model, int frame, float *out_mins3, float *out_maxs3)
{
	rmodel_t			*rm;
	const rm_frame_t	*f;
	const dtrivertx_t	*vf = NULL;
	const float			*fp = NULL;
	vec3_t				mins, maxs;
	int					i, n_sub0 = 0;

	if (!model || model->type != mod_alias || !model->rm)
		return 0;
	rm = model->rm;
	if (rm->num_frames <= 0 || !rm->frames)
		return 0;
	if (frame < 0)
		frame = 0;
	else if (frame >= rm->num_frames)
		frame = rm->num_frames - 1;

	f = &rm->frames[frame];
	if (rm->num_poseverts > 0)
	{
		if (rm->fpos)
			fp = rm->fpos + (size_t)frame * (size_t)rm->num_poseverts * 3u;
		else if (rm->vframes && !rm->skel)
			vf = rm->vframes + (size_t)frame * (size_t)rm->num_poseverts;
	}

	if (!fp && !vf)
	{
		if (out_mins3)
			VectorCopy (f->mins, out_mins3);
		if (out_maxs3)
			VectorCopy (f->maxs, out_maxs3);
		return 1;
	}

	VectorSet (mins, 1e9f, 1e9f, 1e9f);
	VectorSet (maxs, -1e9f, -1e9f, -1e9f);

	for (i = 0; i < rm->num_poseverts; i++)
	{
		float x, y, z;
		if (rm->vertinfo && !(rm->vertinfo[i] & 1u))
			continue;
		if (fp)
		{
			x = fp[i * 3 + 0] * f->scale[0] + f->translate[0];
			y = fp[i * 3 + 1] * f->scale[1] + f->translate[1];
			z = fp[i * 3 + 2] * f->scale[2] + f->translate[2];
		}
		else
		{
			x = (float)vf[i].v[0] * f->scale[0] + f->translate[0];
			y = (float)vf[i].v[1] * f->scale[1] + f->translate[1];
			z = (float)vf[i].v[2] * f->scale[2] + f->translate[2];
		}
		if (x < mins[0]) mins[0] = x;
		if (y < mins[1]) mins[1] = y;
		if (z < mins[2]) mins[2] = z;
		if (x > maxs[0]) maxs[0] = x;
		if (y > maxs[1]) maxs[1] = y;
		if (z > maxs[2]) maxs[2] = z;
		n_sub0++;
	}

	if (n_sub0 == 0)
	{
		for (i = 0; i < rm->num_poseverts; i++)
		{
			float x, y, z;
			if (fp)
			{
				x = fp[i * 3 + 0] * f->scale[0] + f->translate[0];
				y = fp[i * 3 + 1] * f->scale[1] + f->translate[1];
				z = fp[i * 3 + 2] * f->scale[2] + f->translate[2];
			}
			else
			{
				x = (float)vf[i].v[0] * f->scale[0] + f->translate[0];
				y = (float)vf[i].v[1] * f->scale[1] + f->translate[1];
				z = (float)vf[i].v[2] * f->scale[2] + f->translate[2];
			}
			if (x < mins[0]) mins[0] = x;
			if (y < mins[1]) mins[1] = y;
			if (z < mins[2]) mins[2] = z;
			if (x > maxs[0]) maxs[0] = x;
			if (y > maxs[1]) maxs[1] = y;
			if (z > maxs[2]) maxs[2] = z;
		}
	}

	if (mins[0] > maxs[0])
	{
		VectorCopy (f->mins, mins);
		VectorCopy (f->maxs, maxs);
	}
	if (out_mins3)
		VectorCopy (mins, out_mins3);
	if (out_maxs3)
		VectorCopy (maxs, out_maxs3);
	return 1;
}

void RM_DrawShadowDepth (entity_t *ent)
{
	rmodel_t			*rm;
	entity_t			*saved_ent = currententity;
	model_t				*saved_mod = currentmodel;
	rmg_draw_t			depth;
	const rm_frame_t	*fd, *ofd;
	int					frame, oldframe, same, c, i;
	float				backlerp, frontlerp;
	vec3_t				delta, move_delta, fwd, right, up;
	int					orig_frame, orig_oldframe;

	if (!ent || !ent->model || ent->model->type != mod_alias || !ent->model->rm)
		return;
	rm = ent->model->rm;
	if (rm->num_frames <= 0 || !rm->gpu)
		return;

	currententity = ent;
	currentmodel = ent->model;
	orig_frame = ent->frame;
	orig_oldframe = ent->oldframe;

	RM_DrawFrames (ent, rm->num_frames);
	frame = ent->frame;
	oldframe = ent->oldframe;
	backlerp = r_lerpmodels->value ? ent->backlerp : 0.0f;
	frontlerp = 1.0f - backlerp;
	same = (frame == oldframe);
	fd = &rm->frames[frame];
	ofd = &rm->frames[oldframe];

	RM_EnsurePoseScratch (rm->num_poseverts);

	VectorSubtract (ent->oldorigin, ent->origin, delta);
	AngleVectors (ent->angles, fwd, right, up);
	move_delta[0] = DotProduct (delta, fwd);
	move_delta[1] = -DotProduct (delta, right);
	move_delta[2] = DotProduct (delta, up);

	memset (&depth, 0, sizeof(depth));
	depth.rm = rm;
	depth.frame = frame;
	depth.oldframe = oldframe;
	depth.backlerp = backlerp;
	depth.light = RMG_LIGHT_CONST;
	depth.notex = 1;
	depth.no_flashlight = 1;
	depth.alpha = 1.0f;
	VectorSet (depth.shade, 1.0f, 1.0f, 1.0f);

	for (c = 0; c < 3; c++)
	{
		depth.move[c] = backlerp * (move_delta[c] + ofd->translate[c]) + frontlerp * fd->translate[c];
		if (same)
			depth.frontv[c] = fd->scale[c];
		else
		{
			depth.frontv[c] = frontlerp * fd->scale[c];
			depth.backv[c] = backlerp * ofd->scale[c];
		}
	}

#ifdef KP_OPTIONAL_RAGDOLL
	if (rm->raw_mdx && !rm->skel && currentmodel)
	{
		rd_scene_binding rd_b;
		if (rd_renderer_binding (ent, &rd_b))
		{
			memset (&rm_pose, 0, sizeof(rm_pose));
			rm_pose.rm = rm;
			rm_pose.e = ent;
			rm_pose.frame = frame;
			rm_pose.oldframe = oldframe;
			rm_pose.same = same;
			{
				const float *sa = same ? fd->scale : depth.frontv;
				const float *sb = same ? ofd->scale : depth.backv;
				VectorCopy (depth.move, rm_pose.move);
				VectorCopy (sa, rm_pose.sa);
				VectorCopy (sb, rm_pose.sb);
			}
			for (i = 0; i < rm->num_poseverts; i++)
				RM_PoseVert (i);
			if (rd_renderer_process_mesh (ent, currentmodel->name, rm->raw_mdx, rm->raw_mdx_bytes, (uint32_t)rm->num_poseverts, s_lerped))
			{
				depth.rd_override = 1;
				depth.rd_points = (const float (*)[4])s_lerped;
				depth.rd_normals = rd_renderer_normals (ent);
				VectorSet (depth.frontv, 1.0f, 1.0f, 1.0f);
				VectorClear (depth.backv);
				VectorClear (depth.move);
				depth.backlerp = 0.0f;
			}
		}
	}
#endif

	if (rm->skel)
	{
		RM_SkelPose (rm->skel, frame, oldframe, backlerp, same, rm_mats);
		depth.skin = 1;
		depth.mats = rm_mats;
	}

	qglPushMatrix ();
	ent->angles[PITCH] = -ent->angles[PITCH];
	R_RotateForEntity (ent);
	ent->angles[PITCH] = -ent->angles[PITCH];
	{
		const int vr_left_mirror = (ent->flags & RF_WEAPONMODEL) && !(ent->renderfx2 & RF2_NOSHADOW)
			&& GL_VR_IsActive () && GL_VR_WantLeftHandedWeapon ();
		if (vr_left_mirror)
		{
			qglScalef (1.0f, -1.0f, 1.0f);
			qglCullFace (GL_BACK);
		}
		if (ent->scale != 0.0f)
		{
			float grow = ent->scale + 1.0f;
			if (grow < 0.01f)
				grow = 0.01f;
			qglScalef (grow, grow, grow);
			if (!(ent->renderfx2 & RF2_SCALE_NO_ZOFF))
				qglTranslatef (0.0f, 0.0f, ent->scale * 24.0f);
		}

		RM_SubmitRuns (rm, ent, &depth, 0, rm->has_objects, ent->invisible_objects, 0, 0);

		if (vr_left_mirror)
			qglCullFace (GL_FRONT);
	}

	qglPopMatrix ();
	ent->frame = orig_frame;
	ent->oldframe = orig_oldframe;
	currententity = saved_ent;
	currentmodel = saved_mod;
}
