/*
Copyright (C) 2026 The kp-refgl contributors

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
 * gl_rmtest.c: r_modeltest, a development command.
 *
 *     r_modeltest <listfile> [logfile]
 *
 * For every model of the list and a set of entity configurations (plain, lerp, reflective, shell, translucent, directional,
 * part skins and masks, scale, weapon model, glow, ...), draws the model with R_DrawMeshModel and records what it asks
 * OpenGL for: the triangles in draw order with position, colour and texcoord bits of every vertex, the texture binds and the
 * state calls (enable/disable, blend, matrices, depth range, ...), the sfx sprites spawned (SPR_Spawn arguments), the
 * muzzle flash record and the rand () state afterwards. Nothing is drawn: the vertex-emitting calls are recorded, not
 * forwarded. One log line per model and configuration holds the FNV hash of that record. The log is deterministic, so two
 * builds are compared as text; earlier logs were made while the old draw code (R_DrawAliasModel) was
 * still in the tree and compared against it call by call, with 0 differences, so a later log that equals them carries the
 * old code's output. Run it with a map loaded after a frame has been rendered (it needs the frustum and the view of the
 * last frame).
 *
 *     r_modeltest <listfile> <logfile> gltf
 *
 * adds, for every model that has a replacement X.glb (gl_rmgltf.c), the same draws with the replacement and a comparison of the two
 * records per configuration: IDENTICAL, NEAR (float words within 1e-4 + 1e-6 * magnitude; the replacement's positions differ from the
 * Q8 decode by float rounding) or DIFFERENT (first differing word). The ordinary lines are written as before.
 *
 *     r_modeltest <listfile> <logfile> gltf dump
 *
 * also writes <logfile>.rec: every replacement record in full (comparing two replacements of one original word by
 * word). Per record: "RREC", the model name (64 bytes), the configuration name (16 bytes), the word count n (int), the n words, the n kinds
 * (1 = float) and the n segments (0 = draw: triangles, binds, state, the GPU path's draw records; 1 = an sfx sprite (R_SFX_Sprites_New
 * arguments); 2 = the rand () state and the muzzle flash record after the draw). Little-endian, as written by the engine.
 */
#include "gl_local.h"
#include "gl_imgenc.h"
#include "gl_prof.h"
#include "gl_rmodel.h"
#if defined(__has_include)
#if __has_include("gl_rmgpu.h")
#include "gl_core.h"
#include "gl_rmgpu.h"
#define RM_GPU_PATH 1
#endif
#endif

extern vec3_t	vpn;
extern void		R_SetupGL (void);
extern void		R_SetGL2D (void);
extern float	gldepthmin, gldepthmax;
extern void		Mod_PropsImages (model_t *mod, rmodel_t *rm, const byte *glb);
extern int		Mod_PbrErrors (rmodel_t *rm, const char *name);
extern int		Mod_PbrDisabled (void);
extern int		em_pass;
extern int		spr_ticks;
extern int		ml_directional;
extern void		(*rm_sprite_hook) (int type, int flags, vec3_t origin, vec3_t dir, int a5, float life, float size0, float size1, float a9, float size, float a11, float a12, float a13);

//=============================================================================
// the record

static unsigned		*tlog;
static unsigned char	*tkind;			// per word: 1 = float, 0 = integer / code (the glTF comparison allows a tolerance on floats only)
static int			tlen, tcap;
static int			tactive;
static unsigned char	*tseg;			// per word: its segment (r_modeltest ... gltf dump): 0 draw, 1 sprite, 2 rand () state and muzzle record
static unsigned char	tseg_cur;

static void Lk (unsigned w, int kind)
{
	if (!tactive)
		return;
	if (tlen == tcap)
	{
		tcap = tcap ? tcap * 2 : 1 << 16;
		tlog = (unsigned *)R_Realloc (tlog, tcap * sizeof(unsigned), "Lk");
		tkind = (unsigned char *)R_Realloc (tkind, tcap, "Lk");
		tseg = (unsigned char *)R_Realloc (tseg, tcap, "Lk");
	}
	tlog[tlen] = w;
	tkind[tlen] = (unsigned char)kind;
	tseg[tlen] = tseg_cur;
	tlen++;
}

static void L (unsigned w)
{
	Lk (w, 0);
}

static void LF (float f)
{
	unsigned	w;

	memcpy (&w, &f, 4);
	Lk (w, 1);
}

enum { T_BEGIN = 0x1000, T_END, T_VERT, T_TRI, T_ENABLE, T_DISABLE, T_BLEND, T_DEPTH, T_CULL, T_SHADE, T_SCALE, T_TRANS, T_PUSH, T_POP,
	T_MMODE, T_BIND, T_TEXENV, T_ROT, T_IDENT, T_FRUSTUM, T_SPRITE, T_RAND, T_MUZZLE };

// current vertex state of the recorder
static float		cur_col[4], cur_st[2];
static int			tex_on = 1;			// GL_TEXTURE_2D enabled: texcoords are recorded as zero while it is off (they cannot matter then)

typedef struct { float xyz[3], col[4], st[2]; } rvert_t;

static void LV (const rvert_t *v)
{
	int		k;

	for (k = 0; k < 3; k++) LF (v->xyz[k]);
	for (k = 0; k < 4; k++) LF (v->col[k]);
	for (k = 0; k < 2; k++) LF (v->st[k]);
}

static void LTri (const rvert_t *a, const rvert_t *b, const rvert_t *c)
{
	L (T_TRI);
	LV (a); LV (b); LV (c);
}

// decomposition of a primitive the way GL does
static void Prim (GLenum mode, const rvert_t *v, int n)
{
	int		k;

	if (mode == GL_TRIANGLE_STRIP)
	{
		for (k = 2; k < n; k++)
			if ((k - 2) & 1)
				LTri (&v[k-1], &v[k-2], &v[k]);
			else
				LTri (&v[k-2], &v[k-1], &v[k]);
	}
	else if (mode == GL_TRIANGLE_FAN)
	{
		for (k = 2; k < n; k++)
			LTri (&v[0], &v[k-1], &v[k]);
	}
	else if (mode == GL_TRIANGLES)
	{
		for (k = 0; k + 2 < n; k += 3)
			LTri (&v[k], &v[k+1], &v[k+2]);
	}
	else
	{
		L (T_BEGIN); L (mode);
		for (k = 0; k < n; k++)
			LV (&v[k]);
		L (T_END);
	}
}

static rvert_t		*imm;
static int			imm_n, imm_cap;
static GLenum		imm_mode;

// client array state, with the push/pop stack
typedef struct { int vert_on, col_on, st_on; const char *vp, *cp, *tp; int vsz, vstr, csz, cstr, tsz, tstr; } arrstate_t;
static arrstate_t	arr, arr_stack[8];
static int			arr_sp;

//=============================================================================
// wrapped calls

#define WRAP_ORIG(name, ret, args)	static ret (APIENTRY *orig_##name) args
WRAP_ORIG (Begin, void, (GLenum));
WRAP_ORIG (End, void, (void));
WRAP_ORIG (Vertex3fv, void, (const GLfloat *));
WRAP_ORIG (Vertex3f, void, (GLfloat, GLfloat, GLfloat));
WRAP_ORIG (Color4f, void, (GLfloat, GLfloat, GLfloat, GLfloat));
WRAP_ORIG (TexCoord2f, void, (GLfloat, GLfloat));
WRAP_ORIG (Enable, void, (GLenum));
WRAP_ORIG (Disable, void, (GLenum));
WRAP_ORIG (BlendFunc, void, (GLenum, GLenum));
WRAP_ORIG (DepthRange, void, (GLclampd, GLclampd));
WRAP_ORIG (CullFace, void, (GLenum));
WRAP_ORIG (ShadeModel, void, (GLenum));
WRAP_ORIG (Scalef, void, (GLfloat, GLfloat, GLfloat));
WRAP_ORIG (Translatef, void, (GLfloat, GLfloat, GLfloat));
WRAP_ORIG (PushMatrix, void, (void));
WRAP_ORIG (PopMatrix, void, (void));
WRAP_ORIG (MatrixMode, void, (GLenum));
WRAP_ORIG (BindTexture, void, (GLenum, GLuint));
WRAP_ORIG (TexEnvf, void, (GLenum, GLenum, GLfloat));
WRAP_ORIG (Rotatef, void, (GLfloat, GLfloat, GLfloat, GLfloat));
WRAP_ORIG (LoadIdentity, void, (void));
WRAP_ORIG (Frustum, void, (GLdouble, GLdouble, GLdouble, GLdouble, GLdouble, GLdouble));
WRAP_ORIG (VertexPointer, void, (GLint, GLenum, GLsizei, const GLvoid *));
WRAP_ORIG (ColorPointer, void, (GLint, GLenum, GLsizei, const GLvoid *));
WRAP_ORIG (TexCoordPointer, void, (GLint, GLenum, GLsizei, const GLvoid *));
WRAP_ORIG (EnableClientState, void, (GLenum));
WRAP_ORIG (DisableClientState, void, (GLenum));
WRAP_ORIG (PushClientAttrib, void, (GLbitfield));
WRAP_ORIG (PopClientAttrib, void, (void));
WRAP_ORIG (DrawElements, void, (GLenum, GLsizei, GLenum, const GLvoid *));

static void APIENTRY w_Begin (GLenum m) { imm_mode = m; imm_n = 0; }
static void APIENTRY w_Vertex3f (GLfloat x, GLfloat y, GLfloat z)
{
	rvert_t	*v;

	if (imm_n == imm_cap)
	{
		imm_cap = imm_cap ? imm_cap * 2 : 4096;
		imm = (rvert_t *)R_Realloc (imm, imm_cap * sizeof(rvert_t), "w_Vertex3f");
	}
	v = &imm[imm_n++];
	v->xyz[0] = x; v->xyz[1] = y; v->xyz[2] = z;
	memcpy (v->col, cur_col, sizeof(cur_col));
	if (tex_on)
		memcpy (v->st, cur_st, sizeof(cur_st));
	else
		v->st[0] = v->st[1] = 0;
}
static void APIENTRY w_Vertex3fv (const GLfloat *p) { w_Vertex3f (p[0], p[1], p[2]); }
static void APIENTRY w_End (void) { Prim (imm_mode, imm, imm_n); imm_n = 0; }
static void APIENTRY w_Color4f (GLfloat r, GLfloat g, GLfloat b, GLfloat a) { cur_col[0] = r; cur_col[1] = g; cur_col[2] = b; cur_col[3] = a; orig_Color4f (r, g, b, a); }
static void APIENTRY w_TexCoord2f (GLfloat s, GLfloat t) { cur_st[0] = s; cur_st[1] = t; orig_TexCoord2f (s, t); }
static void APIENTRY w_Enable (GLenum c) { if (c == GL_TEXTURE_2D) tex_on = 1; L (T_ENABLE); L (c); orig_Enable (c); }
static void APIENTRY w_Disable (GLenum c) { if (c == GL_TEXTURE_2D) tex_on = 0; L (T_DISABLE); L (c); orig_Disable (c); }
static void APIENTRY w_BlendFunc (GLenum a, GLenum b) { L (T_BLEND); L (a); L (b); orig_BlendFunc (a, b); }
static void APIENTRY w_DepthRange (GLclampd a, GLclampd b) { L (T_DEPTH); LF ((float)a); LF ((float)b); orig_DepthRange (a, b); }
static void APIENTRY w_CullFace (GLenum m) { L (T_CULL); L (m); orig_CullFace (m); }
static void APIENTRY w_ShadeModel (GLenum m) { L (T_SHADE); L (m); orig_ShadeModel (m); }
static void APIENTRY w_Scalef (GLfloat x, GLfloat y, GLfloat z) { L (T_SCALE); LF (x); LF (y); LF (z); orig_Scalef (x, y, z); }
static void APIENTRY w_Translatef (GLfloat x, GLfloat y, GLfloat z) { L (T_TRANS); LF (x); LF (y); LF (z); orig_Translatef (x, y, z); }
static void APIENTRY w_PushMatrix (void) { L (T_PUSH); orig_PushMatrix (); }
static void APIENTRY w_PopMatrix (void) { L (T_POP); orig_PopMatrix (); }
static void APIENTRY w_MatrixMode (GLenum m) { L (T_MMODE); L (m); orig_MatrixMode (m); }
static void APIENTRY w_BindTexture (GLenum t, GLuint n) { L (T_BIND); L (t); L (n); orig_BindTexture (t, n); }
static void APIENTRY w_TexEnvf (GLenum a, GLenum b, GLfloat c) { L (T_TEXENV); L (a); L (b); LF (c); orig_TexEnvf (a, b, c); }
static void APIENTRY w_Rotatef (GLfloat a, GLfloat x, GLfloat y, GLfloat z) { L (T_ROT); LF (a); LF (x); LF (y); LF (z); orig_Rotatef (a, x, y, z); }
static void APIENTRY w_LoadIdentity (void) { L (T_IDENT); orig_LoadIdentity (); }
static void APIENTRY w_Frustum (GLdouble a, GLdouble b, GLdouble c, GLdouble d, GLdouble e, GLdouble f)
{
	L (T_FRUSTUM); LF ((float)a); LF ((float)b); LF ((float)c); LF ((float)d); LF ((float)e); LF ((float)f);
	orig_Frustum (a, b, c, d, e, f);
}
static void APIENTRY w_VertexPointer (GLint sz, GLenum t, GLsizei s, const GLvoid *p) { arr.vsz = sz; arr.vstr = s; arr.vp = (const char *)p; }
static void APIENTRY w_ColorPointer (GLint sz, GLenum t, GLsizei s, const GLvoid *p) { arr.csz = sz; arr.cstr = s; arr.cp = (const char *)p; }
static void APIENTRY w_TexCoordPointer (GLint sz, GLenum t, GLsizei s, const GLvoid *p) { arr.tsz = sz; arr.tstr = s; arr.tp = (const char *)p; }
static void APIENTRY w_EnableClientState (GLenum a)
{
	if (a == GL_VERTEX_ARRAY) arr.vert_on = 1;
	else if (a == GL_COLOR_ARRAY) arr.col_on = 1;
	else if (a == GL_TEXTURE_COORD_ARRAY) arr.st_on = 1;
}
static void APIENTRY w_DisableClientState (GLenum a)
{
	if (a == GL_VERTEX_ARRAY) arr.vert_on = 0;
	else if (a == GL_COLOR_ARRAY) arr.col_on = 0;
	else if (a == GL_TEXTURE_COORD_ARRAY) arr.st_on = 0;
}
static void APIENTRY w_PushClientAttrib (GLbitfield m) { arr_stack[arr_sp++] = arr; }
static void APIENTRY w_PopClientAttrib (void) { arr = arr_stack[--arr_sp]; }
static void APIENTRY w_DrawElements (GLenum mode, GLsizei count, GLenum type, const GLvoid *indices)
{
	static rvert_t	*v;
	static int		cap;
	int				k;

	if (count > cap)
	{
		cap = count + 1024;
		v = (rvert_t *)R_Realloc (v, cap * sizeof(rvert_t), "w_DrawElements");
	}
	for (k = 0; k < count; k++)
	{
		int			i = type == GL_UNSIGNED_SHORT ? ((const unsigned short *)indices)[k] : (int)((const unsigned *)indices)[k];
		const float	*p = (const float *)(arr.vp + (size_t)i * (arr.vstr ? arr.vstr : arr.vsz * 4));

		v[k].xyz[0] = p[0]; v[k].xyz[1] = p[1]; v[k].xyz[2] = p[2];
		if (arr.col_on)
		{
			const float	*c = (const float *)(arr.cp + (size_t)i * (arr.cstr ? arr.cstr : arr.csz * 4));

			v[k].col[0] = c[0]; v[k].col[1] = c[1]; v[k].col[2] = c[2]; v[k].col[3] = arr.csz > 3 ? c[3] : 1;
		}
		else
			memcpy (v[k].col, cur_col, sizeof(cur_col));
		if (!tex_on)
			v[k].st[0] = v[k].st[1] = 0;
		else if (arr.st_on)
		{
			const float	*t = (const float *)(arr.tp + (size_t)i * (arr.tstr ? arr.tstr : arr.tsz * 4));

			v[k].st[0] = t[0]; v[k].st[1] = t[1];
		}
		else
			memcpy (v[k].st, cur_st, sizeof(cur_st));
	}
	Prim (mode, v, count);
}

#define SAVE(name)	orig_##name = qgl##name
#define PUT(name)	qgl##name = w_##name
#define UNPUT(name)	qgl##name = orig_##name

static void Hook (int on)
{
	if (on)
	{
		SAVE (Begin); SAVE (End); SAVE (Vertex3fv); SAVE (Vertex3f); SAVE (Color4f); SAVE (TexCoord2f); SAVE (Enable); SAVE (Disable);
		SAVE (BlendFunc); SAVE (DepthRange); SAVE (CullFace); SAVE (ShadeModel); SAVE (Scalef); SAVE (Translatef); SAVE (PushMatrix);
		SAVE (PopMatrix); SAVE (MatrixMode); SAVE (BindTexture); SAVE (TexEnvf); SAVE (Rotatef); SAVE (LoadIdentity); SAVE (Frustum);
		SAVE (VertexPointer); SAVE (ColorPointer); SAVE (TexCoordPointer); SAVE (EnableClientState); SAVE (DisableClientState);
		SAVE (PushClientAttrib); SAVE (PopClientAttrib); SAVE (DrawElements);
		PUT (Begin); PUT (End); PUT (Vertex3fv); PUT (Vertex3f); PUT (Color4f); PUT (TexCoord2f); PUT (Enable); PUT (Disable);
		PUT (BlendFunc); PUT (DepthRange); PUT (CullFace); PUT (ShadeModel); PUT (Scalef); PUT (Translatef); PUT (PushMatrix);
		PUT (PopMatrix); PUT (MatrixMode); PUT (BindTexture); PUT (TexEnvf); PUT (Rotatef); PUT (LoadIdentity); PUT (Frustum);
		PUT (VertexPointer); PUT (ColorPointer); PUT (TexCoordPointer); PUT (EnableClientState); PUT (DisableClientState);
		PUT (PushClientAttrib); PUT (PopClientAttrib); PUT (DrawElements);
	}
	else
	{
		UNPUT (Begin); UNPUT (End); UNPUT (Vertex3fv); UNPUT (Vertex3f); UNPUT (Color4f); UNPUT (TexCoord2f); UNPUT (Enable); UNPUT (Disable);
		UNPUT (BlendFunc); UNPUT (DepthRange); UNPUT (CullFace); UNPUT (ShadeModel); UNPUT (Scalef); UNPUT (Translatef); UNPUT (PushMatrix);
		UNPUT (PopMatrix); UNPUT (MatrixMode); UNPUT (BindTexture); UNPUT (TexEnvf); UNPUT (Rotatef); UNPUT (LoadIdentity); UNPUT (Frustum);
		UNPUT (VertexPointer); UNPUT (ColorPointer); UNPUT (TexCoordPointer); UNPUT (EnableClientState); UNPUT (DisableClientState);
		UNPUT (PushClientAttrib); UNPUT (PopClientAttrib); UNPUT (DrawElements);
	}
}

static void SpriteHook (int type, int flags, vec3_t origin, vec3_t dir, int a5, float life, float size0, float size1, float a9, float size, float a11, float a12, float a13)
{
	tseg_cur = 1;
	L (T_SPRITE); L (type); L (flags);
	LF (origin[0]); LF (origin[1]); LF (origin[2]);
	LF (dir[0]); LF (dir[1]); LF (dir[2]);
	L (a5); LF (life); LF (size0); LF (size1); LF (a9); LF (size); LF (a11); LF (a12); LF (a13);
	tseg_cur = 0;
}

//=============================================================================
// the configurations

typedef struct
{
	const char	*name;
	int			flags, rf2, refl, dir, parts, lefthand, showbbox, mask;
	int			f1_mode;			// 0 = same frame, 1 = lerp between two frames
	float		scale, alpha;
	int			skinnum, customskin;
} tcfg_t;

#define RF2_DIRL	RF2_DIR_LIGHTS

static const tcfg_t cfgs[] =
{
	{ "plain",			0,								0,				0, 0, 0, 0, 0, 0,    0, 0, 1, 0, 0 },
	{ "lerp",			0,								0,				0, 0, 0, 0, 0, 0,    1, 0, 1, 0, 0 },
	{ "refl",			0x2000,							0,				1, 0, 0, 0, 0, 0,    1, 0, 1, 0, 0 },
	{ "refl_same",		0x2000,							0,				1, 0, 0, 0, 0, 0,    0, 0, 1, 0, 0 },
	{ "shell",			RF_SHELL_RED|RF_SHELL_GREEN,	0,				0, 0, 0, 0, 0, 0,    1, 0, 0.5f, 0, 0 },
	{ "shell_same",		RF_SHELL_BLUE|RF_TRANSLUCENT,	0,				0, 0, 0, 0, 0, 0,    0, 0, 0.5f, 0, 0 },
	{ "trans",			RF_TRANSLUCENT,					0,				0, 0, 0, 0, 0, 0,    1, 0, 0.5f, 0, 0 },
	{ "dir",			0,								RF2_DIRL,		0, 1, 0, 0, 0, 0,    1, 0, 1, 0, 0 },
	{ "dir_same",		0,								RF2_DIRL,		0, 1, 0, 0, 0, 0,    0, 0, 1, 0, 0 },
	{ "dir_refl",		0x2000,							RF2_DIRL,		1, 1, 0, 0, 0, 0,    1, 0, 1, 0, 0 },
	{ "parts",			0,								0,				0, 0, 1, 0, 0, 0x2a, 1, 0, 1, 0, 0 },
	{ "parts_dir_tr",	RF_TRANSLUCENT,					RF2_DIRL,		0, 1, 1, 0, 0, 0x01, 0, 0, 0.6f, 0, 0 },
	{ "parts_shell",	RF_SHELL_GREEN,					0,				0, 0, 1, 0, 0, 0x04, 0, 0, 1, 0, 0 },
	{ "scale",			0,								0,				0, 0, 0, 0, 0, 0,    1, 0.5f, 1, 0, 0 },
	{ "weapon",			RF_MINLIGHT|RF_DEPTHHACK|RF_WEAPONMODEL, RF2_DIRL, 0, 1, 1, 1, 0, 0, 1, 0, 1, 0, 0 },
	{ "weapon_nodir",	RF_MINLIGHT|RF_DEPTHHACK|RF_WEAPONMODEL, 0,		0, 0, 0, 0, 0, 0,    0, 0, 1, 0, 0 },
	{ "fullbright",		RF_FULLBRIGHT|RF_GLOW,			0,				0, 0, 0, 0, 0, 0,    1, 0, 1, 0, 0 },
	{ "dimlight",		RF_DIMLIGHT,					0,				0, 0, 0, 0, 0, 0,    1, 0, 1, 0, 0 },
	{ "passlight",		0,								RF2_PASSLIGHT|9,0, 0, 0, 0, 0, 0,    1, 0, 1, 0, 0 },
	{ "passalpha",		0,								RF2_PASSALPHA,	0, 0, 0, 0, 0, 0,    1, 0, 0.4f, 0, 0 },
	{ "rf2_8",			0,								8,				0, 0, 0, 0, 0, 0,    1, 0, 1, 0, 0 },
	{ "modulus",		0,								RF2_MODULUS_FRAME, 0, 0, 0, 0, 0, 0, 2, 0, 1, 0, 0 },
	{ "bbox",			0,								0,				0, 0, 0, 0, 1, 0,    1, 0, 1, 0, 0 },
	{ "skinnum",		0,								0,				0, 0, 0, 0, 0, 0,    1, 0, 1, 3, 0 },
	{ "customskin",		0,								0,				0, 0, 0, 0, 0, 0,    1, 0, 1, 0, 1 },
	{ "mask_all",		0,								0,				0, 0, 1, 0, 0, 0xff, 1, 0, 1, 0, 0 },
};

static image_t		fakeskin[MAX_MD2SKINS + 2];

static unsigned Fnv (const unsigned *w, int n)
{
	unsigned		h = 2166136261u;
	int				i;

	for (i = 0; i < n; i++)
	{
		h ^= w[i];
		h *= 16777619u;
	}
	return h;
}

static vec3_t		spot_org;

// a place in front of the view where R_LightPoint finds a floor (so the shadow code runs), else the default
static void FindSpot (void)
{
	static const int	fwd[] = { 80, 50, 30, 10 }, dz[] = { -20, -35, -10, 0, -50, -70 };
	int		a, b;
	vec3_t	org, col;

	for (a = 0; a < 4; a++)
		for (b = 0; b < 6; b++)
		{
			VectorMA (r_newrefdef.vieworg, fwd[a], vpn, org);
			org[2] += dz[b];
			VectorClear (lightspot);
			R_LightPoint (org, col);
			if (!VectorCompare (vec3_origin, lightspot))
			{
				VectorCopy (org, spot_org);
				ri.Con_Printf (PRINT_ALL, "r_modeltest: floor found at forward %i, dz %i\n", fwd[a], dz[b]);
				return;
			}
		}
	VectorMA (r_newrefdef.vieworg, 80, vpn, spot_org);
	spot_org[2] -= 20;
	ri.Con_Printf (PRINT_ALL, "r_modeltest: no floor found, shadows will not be exercised\n");
}

static void SetupEntity (entity_t *e, const tcfg_t *c, int nframes)
{
	int		i, f1 = nframes > 1 ? nframes / 2 : 0, f2 = nframes - 1;

	memset (e, 0, sizeof(*e));
	VectorCopy (spot_org, e->origin);
	e->angles[0] = 5; e->angles[1] = 100; e->angles[2] = 3;
	e->flags = c->flags;
	e->renderfx2 = c->rf2;
	e->alpha = c->alpha;
	e->skinnum = c->skinnum;
	e->scale = c->scale;
	if (c->customskin)
		e->skin = &fakeskin[MAX_MD2SKINS];
	if (c->f1_mode == 0)
	{
		e->frame = e->oldframe = f1;
		e->backlerp = 0;
		VectorCopy (e->origin, e->oldorigin);
	}
	else if (c->f1_mode == 1)
	{
		e->frame = f2; e->oldframe = f1; e->backlerp = 0.35f;
		e->oldorigin[0] = e->origin[0] + 1.5f; e->oldorigin[1] = e->origin[1] - 2; e->oldorigin[2] = e->origin[2] + 0.5f;
	}
	else
	{
		e->frame = nframes + 3; e->oldframe = nframes + 1; e->backlerp = 0.6f;
		VectorCopy (e->origin, e->oldorigin);
	}
	e->invisible_objects = (byte)c->mask;
	e->has_parts = (byte)c->parts;
	for (i = 0; i < 8; i++)
		e->skinnum_parts[i] = (byte)(i + 1);
	e->model_lighting.num_dir_lights = 3;
	for (i = 0; i < 3; i++)
	{
		e->model_lighting.light_orgs[i][0] = e->origin[0] + 40 * (i - 1);
		e->model_lighting.light_orgs[i][1] = e->origin[1] + 25 * i;
		e->model_lighting.light_orgs[i][2] = e->origin[2] + 60;
		e->model_lighting.light_colors[i][0] = 0.9f - 0.2f * i;
		e->model_lighting.light_colors[i][1] = 0.5f + 0.1f * i;
		e->model_lighting.light_colors[i][2] = 0.7f;
		e->model_lighting.light_intensities[i] = 300 + 50 * i;
	}
	// the bytes after skinnum_parts that part skins with object numbers >= 8 read (has_parts, padding, light_indexes)
	for (i = 0; i < MAX_MODEL_DIR_LIGHTS; i++)
		e->model_lighting.light_indexes[i] = (i % 3) + 2 + ((i % 5) << 8) + ((i % 7) << 16) + ((i * 11 % 70) << 24);
}

static void FnvMuzzle (unsigned *h)
{
	viewflash_t	m = view_flash;
	const unsigned	*w = (const unsigned *)&m;
	int				i;

	m.image = (image_t *)(size_t)(view_flash.image ? view_flash.image->texnum : 0);	// not the pointer: it differs from run to run
	for (i = 0; i < (int)(sizeof(m) / 4); i++)
	{
		if (i == 16 || i == 17)			// image (texnum) and active: integers; every other word of the record is a float
			L (w[i]);
		else
			Lk (w[i], 1);
	}
	(void)h;
}

/*
Compares two records (the original model's draw and its glTF replacement's draw of the same configuration). Integer words must be
equal; float words equal or within 1e-4 + 1e-6 * magnitude (the replacement's positions differ from the Q8 decode by float rounding,
~2e-6; everything derived from them, e.g. a sprite's origin, by about as much). Returns 0 identical, 1 within tolerance (*maxd the
largest float difference), 2 different (*at the first word that is not, and its kind).
*/
static int CompareRecords (const unsigned *a, const unsigned char *ka, int na, const unsigned *b, int nb, double *maxd, int *at)
{
	int		i, isnear = 0;

	*maxd = 0;
	*at = -1;
	for (i = 0; i < na && i < nb; i++)
	{
		float	fa, fb;
		double	d, tol;

		if (a[i] == b[i])
			continue;
		if (!ka[i])
		{
			*at = i;
			return 2;
		}
		memcpy (&fa, &a[i], 4);
		memcpy (&fb, &b[i], 4);
		d = fabs ((double)fa - (double)fb);
		tol = 1e-4 + 1e-6 * (fabs ((double)fa) > fabs ((double)fb) ? fabs ((double)fa) : fabs ((double)fb));
		if (!(d <= tol))
		{
			*at = i;
			return 2;
		}
		if (d > *maxd)
			*maxd = d;
		isnear = 1;
	}
	if (na != nb)
	{
		*at = i;
		return 2;
	}
	return isnear;
}

static int RunOne (const tcfg_t *c, model_t *tm, int nframes, dlight_t *testdl)
{
	entity_t	te;
	int			k;

	SetupEntity (&te, c, nframes);
	currententity = &te;
	currentmodel = tm;
	r_directional_lighting->value = (float)c->dir;
	r_lefthand->value = (float)c->lefthand;
	r_showbbox->value = (float)c->showbbox;
	r_newrefdef.dlights = testdl;
	r_newrefdef.num_dlights = c->dir || c->parts ? 2 : 0;
	spr_ticks = 0x1f;
	memset (&view_flash, 0, sizeof(view_flash));
	em_pass = 1000;
	srand (4242);
	GL_Bind (r_particletexture->texnum);
	GL_TexEnv (GL_REPLACE);
	cur_col[0] = cur_col[1] = cur_col[2] = cur_col[3] = 1;
	cur_st[0] = cur_st[1] = 0;
	memset (&arr, 0, sizeof(arr));
	arr_sp = 0;
	orig_Enable (GL_TEXTURE_2D);
	tex_on = 1;

	tlen = 0;
	tactive = 1;
	for (k = 0; k < 1; k++)
	{
		em_pass++;
		if (te.flags & 0x2000)
			R_DrawMeshModel (&te, 1);
		R_DrawMeshModel (&te, 0);
	}
	tseg_cur = 2;
	L (T_RAND); L ((unsigned)rand ());
	FnvMuzzle (NULL);
	tseg_cur = 0;
	tactive = 0;
	return tlen;
}

#ifdef RM_GPU_PATH
//=============================================================================
// record mode on the GPU path: the vertex work happens in the shaders, so what is recorded per draw is what the CPU hands them (the
// variant, the pose and light parameters, the index runs) and the CPU pose of every pose vertex (positions: what the glTF comparison
// needs; the normal indices of both frames), next to the state calls and texture binds the hooks above still see.

enum { T_MESH = 0x2000, T_SHADOWDRAW, T_RUN, T_DRAWEND, T_POSEV };

static const rmg_draw_t	*rec_cur;

static void RecHook (int what, const rmg_draw_t *g, int a, int b)
{
	int			k;

	if (what == 2)
	{
		const rmodel_t	*rm = rec_cur->rm;

		L (T_RUN); L (a); L (b);
		if (rec_cur->shadow)
			return;
		// what the shaders read for every vertex of the run, in draw order: the CPU pose, the normal indices of both frames, the texcoords
		for (k = 0; k < b; k++)
		{
			int			rv = rm->indexes[a + k], pv = rm->verts[rv].posevert, n = rm->num_poseverts;
			const float	*p = RM_PoseVert (pv);

			LF (p[0]); LF (p[1]); LF (p[2]);
			L (rm->vframes[(size_t)rec_cur->frame * n + pv].lightnormalindex);
			L (rm->vframes[(size_t)rec_cur->oldframe * n + pv].lightnormalindex);
			LF (rm->verts[rv].st[0]); LF (rm->verts[rv].st[1]);
		}
		return;
	}
	if (what == 3)
	{
		L (T_DRAWEND);
		return;
	}
	rec_cur = g;
	L (what == 0 ? T_MESH : T_SHADOWDRAW);
	L (g->light); L (g->shell); L (g->refl); L (g->refl_vlos); L (g->shadow); L (g->notex); L (g->shell_normals != NULL);
	L (g->frame); L (g->oldframe);
	if (g->shadow)
	{
		for (k = 0; k < 3; k++) LF (g->shadevec[k]);
		LF (g->lheight); LF (g->height);
		if (g->shadow == 3)
		{
			for (k = 0; k < 9; k++) LF (g->rot[k]);
			for (k = 0; k < 3; k++) LF (g->trans[k]);
		}
		return;
	}
	for (k = 0; k < 3; k++) LF (g->shade[k]);
	LF (g->alpha); LF (g->backlerp);
	if (g->light == RMG_LIGHT_BASE)
		L (Fnv ((const unsigned *)g->dots, 256));
	else if (g->light == RMG_LIGHT_DIR)
		for (k = 0; k < RMG_NUM_LIGHTS; k++)
		{
			int j;

			for (j = 0; j < 3; j++) LF (g->lightvec[k][j]);
			for (j = 0; j < 3; j++) LF (g->lightcol[k][j]);
		}
	if (g->refl)
	{
		for (k = 0; k < 9; k++) LF (g->rot[k]);
		for (k = 0; k < 3; k++) LF (g->trans[k]);
		for (k = 0; k < 3; k++) LF (g->vieworg[k]);
		for (k = 0; k < 3; k++) LF (g->los[k]);
	}
	// the specular term and the smooth-light direction (glTF materials)
	L (g->spec);
	if (g->spec)
	{
		for (k = 0; k < 4; k++) LF (g->spec_mat[k]);
		for (k = 0; k < 3; k++) LF (g->sdir[k]);
		for (k = 0; k < 3; k++) LF (g->scol[k]);
		for (k = 0; k < 3; k++) LF (g->eye[k]);
	}
	if (g->light == RMG_LIGHT_SMOOTH)
		for (k = 0; k < 3; k++) LF (g->ldir[k]);
	if (g->props)
	{
		// the property values of the PROPS variant (never set for a model whose values are the defaults: old records unchanged)
		L (0x50524f50);
		for (k = 0; k < 8; k++) LF (g->pvec[k]);
		LF (g->penv);
		L (g->dlights);
		if (g->dlights)
			for (k = 0; k < 8; k++)
			{
				int		j;

				for (j = 0; j < 4; j++) LF (g->dlpos[k][j]);
				for (j = 0; j < 4; j++) LF (g->dlcol[k][j]);
			}
	}
	if (g->pbr)
	{
		// the uniforms of a pbr run (never set for a retail material: old records unchanged)
		L (0x50425221);
		L (g->pbr_nmap); L (g->pbr_lmode); L (g->ffront);
		for (k = 0; k < 4; k++) LF (g->pbr_basef[k]);
		for (k = 0; k < 3; k++) LF (g->pbr_mrf[k]);
		for (k = 0; k < 3; k++) LF (g->pbr_emisf[k]);
		for (k = 0; k < 30; k++) LF (g->pbr_xf[k / 6][k % 6]);
		for (k = 0; k < 4; k++) LF (g->pbr_envp[k]);
		L (g->pbr_occ != NULL);
		for (k = 0; k < 3; k++) LF (g->pbr_peak[k]);
		for (k = 0; k < 3; k++) LF (g->pbr_amb[k]);
		for (k = 0; k < 3; k++) LF (g->pbr_aside[k]);
		for (k = 0; k < 3; k++) LF (g->pbr_ldir0[k]);
		for (k = 0; k < 3; k++) LF (g->eye[k]);
		for (k = 0; k < RMG_NUM_LIGHTS; k++)
		{
			int		j;

			for (j = 0; j < 3; j++) LF (g->pbr_ld[k][j]);
			for (j = 0; j < 3; j++) LF (g->pbr_lr[k][j]);
		}
		L (g->dlights);
		if (g->dlights)
			for (k = 0; k < 8; k++)
			{
				int		j;

				for (j = 0; j < 4; j++) LF (g->dlpos[k][j]);
				for (j = 0; j < 4; j++) LF (g->dlcol[k][j]);
			}
	}
}
#endif

//=============================================================================
// px mode: draws every configuration of a model through the real draw path into a tile of the frame buffer and writes one
// picture per model (tiles of PX_W x PX_H, PX_COLS per row, in the order of cfgs[]). Two builds are compared as pictures
// (the GPU path against the CPU path it replaced, a glTF replacement against its original, one shader change against the last).
// px mode is independent of the draw path: the same code runs in the build before the shaders and in the one with them.

#define PX_W	256
#define PX_H	192
#define PX_COLS	5

#ifdef RM_GPU_PATH
#define PX_UPLOAD(rm)	RMG_Upload (rm)
#define PX_FREE(rm)		RMG_Free (rm)
#else
#define PX_UPLOAD(rm)
#define PX_FREE(rm)
#endif

#define PX_NSKINS	10
static image_t		*px_skin[PX_NSKINS];

static void PxMakeSkins (void)
{
	static unsigned	pix[64 * 64];
	char			name[32];
	int				k, x, y;

	for (k = 0; k < PX_NSKINS; k++)
	{
		float	hue = k * 0.7f + 0.3f, r = 0.55f + 0.45f * (float)sin (hue), g = 0.55f + 0.45f * (float)sin (hue + 2.1f), b = 0.55f + 0.45f * (float)sin (hue + 4.2f);

		for (y = 0; y < 64; y++)
			for (x = 0; x < 64; x++)
			{
				float	lum = 0.30f + 0.35f * (float)(((x >> 3) + (y >> 3)) & 1) + 0.35f * x / 63.0f;
				int		cr = (int)(255 * r * lum), cg = (int)(255 * g * lum), cb = (int)(255 * b * lum);

				pix[y * 64 + x] = 0xff000000u | (cb << 16) | (cg << 8) | cr;
			}
		Com_sprintf (name, sizeof(name), "*pxskin%d", k);
		px_skin[k] = GL_LoadPic (name, (byte *)pix, 64, 64, it_wall, 32);
	}
}

static void PxFreeSkins (void)
{
	int		k;

	for (k = 0; k < PX_NSKINS; k++)
		if (px_skin[k])
		{
			GLuint	t = px_skin[k]->texnum;

			qglDeleteTextures (1, &t);
			px_skin[k]->texnum = 0;
			px_skin[k]->name[0] = 0;
			px_skin[k] = NULL;
		}
}

static void PxWriteTGA (const char *path, const byte *rgb, int w, int h)
{
	GL_WriteImage (path, rgb, w, h, 0, GL_IMG_TGA, 0);		// the one writer (gl_imgenc.c); same bytes as before
}

static void PxSetup3D (int fog)
{
	R_SetupGL ();					// projection / modelview of the last frame
	GL_EnableMultitexture (false);
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglViewport (0, 0, PX_W, PX_H);
	qglEnable (GL_SCISSOR_TEST);
	qglScissor (0, 0, PX_W, PX_H);
	gldepthmin = 0;
	gldepthmax = 1;
	qglDepthRange (0, 1);
	qglDepthFunc (GL_LEQUAL);
	qglDepthMask (1);
	qglClearColor (0.30f, 0.32f, 0.40f, 1);
	qglClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	if (fog)
	{
		static const float	fc[4] = { 0.45f, 0.50f, 0.60f, 1 };

		qglEnable (GL_FOG);
		qglFogi (GL_FOG_MODE, GL_EXP);
		qglFogfv (GL_FOG_COLOR, fc);
		qglFogf (GL_FOG_DENSITY, 0.011f);
	}
	else
		qglDisable (GL_FOG);
}

static void PxCase (const tcfg_t *c, model_t *tm, int nframes, dlight_t *testdl, int fog, byte *tile)
{
	entity_t	te;
	int			k;

	while (qglGetError () != GL_NO_ERROR)
		;
	PxSetup3D (fog);
	SetupEntity (&te, c, nframes);
	currententity = &te;
	currentmodel = tm;
	r_directional_lighting->value = (float)c->dir;
	r_lefthand->value = (float)c->lefthand;
	r_showbbox->value = (float)c->showbbox;
	r_newrefdef.dlights = testdl;
	r_newrefdef.num_dlights = c->dir || c->parts ? 2 : 0;
	spr_ticks = 0x1f;
	memset (&view_flash, 0, sizeof(view_flash));
	em_pass = 1000;
	srand (4242);
	qglEnable (GL_TEXTURE_2D);
	for (k = 0; k < 1; k++)
	{
		em_pass++;
		if (te.flags & 0x2000)
			R_DrawMeshModel (&te, 1);
		R_DrawMeshModel (&te, 0);
	}
	view_flash.active = 0;
	qglReadBuffer (GL_BACK);
	qglPixelStorei (GL_PACK_ALIGNMENT, 1);
	qglReadPixels (0, 0, PX_W, PX_H, GL_RGB, GL_UNSIGNED_BYTE, tile);		// bottom row first
}

static void PxSink (int type, int flags, vec3_t origin, vec3_t dir, int a5, float life, float size0, float size1, float a9, float size, float a11, float a12, float a13)
{
}

static void Px_f (const char *listfile, const char *prefix, int fog, int use_gltf)
{
	char		*text, *s, *e, name[MAX_QPATH], path[512];
	FILE		*f, *idx;
	long		flen;
	int			i, nmodels = 0, ncase = 0, ncfg = (int)(sizeof(cfgs) / sizeof(cfgs[0])), mw = PX_COLS * PX_W, mh;
	cvar_t		saved_dir, saved_left, saved_bbox, saved_shadows;
	dlight_t	*saved_dl = r_newrefdef.dlights;
	int			saved_ndl = r_newrefdef.num_dlights;
	dlight_t	testdl[2];
	byte		*mosaic, *tile;
	float		saved_dmin = gldepthmin, saved_dmax = gldepthmax, saved_time;

	f = fopen (listfile, "rb");
	if (!f)
	{
		ri.Con_Printf (PRINT_ALL, "r_modeltest: can't open %s\n", listfile);
		return;
	}
	fseek (f, 0, SEEK_END); flen = ftell (f); fseek (f, 0, SEEK_SET);
	if (flen < 0)
	{
		fclose (f);
		ri.Con_Printf (PRINT_ALL, "r_modeltest: can't read %s\n", listfile);
		return;
	}
	text = (char *)R_Malloc (flen + 1, "Test_f");
	fread (text, 1, flen, f);
	fclose (f);
	text[flen] = 0;
	Com_sprintf (path, sizeof(path), "%s_index.txt", prefix);
	idx = fopen (path, "wb");
	if (!idx)
	{
		ri.Con_Printf (PRINT_ALL, "r_modeltest: can't write %s\n", path);
		free (text);
		return;
	}
	mh = ((ncfg + PX_COLS - 1) / PX_COLS) * PX_H;
	mosaic = (byte *)R_Calloc (1, mw * mh * 3, "Px_f");
	tile = (byte *)R_Malloc (PX_W * PX_H * 3, "Px_f");

	PxMakeSkins ();
	memset (testdl, 0, sizeof(testdl));
	testdl[0].origin[0] = r_newrefdef.vieworg[0] + 60; testdl[0].origin[1] = r_newrefdef.vieworg[1]; testdl[0].origin[2] = r_newrefdef.vieworg[2];
	testdl[0].color[0] = 1; testdl[0].color[1] = 0.6f; testdl[0].color[2] = 0.2f; testdl[0].intensity = 250;
	testdl[1].origin[0] = r_newrefdef.vieworg[0] + 100; testdl[1].origin[1] = r_newrefdef.vieworg[1] + 30; testdl[1].origin[2] = r_newrefdef.vieworg[2] - 10;
	testdl[1].color[0] = 0.2f; testdl[1].color[1] = 0.8f; testdl[1].color[2] = 1; testdl[1].intensity = 400;
	saved_dir = *r_directional_lighting; saved_left = *r_lefthand; saved_bbox = *r_showbbox; saved_shadows = *gl_shadows;
	ml_post_off = 1;
	gl_shadows->value = 1;
	FindSpot ();
	rm_sprite_hook = PxSink;
	saved_time = r_newrefdef.time;
	r_newrefdef.time = 0.5f;			// RF_GLOW pulses with the time: the pictures must not depend on how long the map has been running
#ifdef RM_GPU_PATH
	rmg_check_errors = 1;
	rmg_errors_seen = 0;
#endif

	for (s = text; *s; )
	{
		void		*buf = NULL;
		int			len, k;
		rm_arena_t	arena, garena;
		rm_error_t	err;
		rmodel_t	*rm, *pxorig = NULL;
		model_t		tm;
		int			garena_used, gonly, gkind = 0;
		byte		*pxglb;

		e = s;
		while (*e && *e != '\n')
			e++;
		if (*e)
			*e++ = 0;
		while (*s == ' ' || *s == '\t')
			s++;
		{
			char *t = s + strlen (s);

			while (t > s && (t[-1] == '\r' || t[-1] == ' ' || t[-1] == '\t'))
				*--t = 0;
		}
		Com_sprintf (name, sizeof(name), "%s", s);
		s = e;
		if (!name[0] || name[0] == '#')
			continue;
		len = ri.FS_LoadFile (name, &buf);
		gonly = 0;
		if ((len <= 0 || !buf) && use_gltf)
		{
			// no original, a glTF-only (or MD3-only) model: its synthetic original, then the file as its replacement (Mod_LoadAliasModelEx)
			buf = RM_FindReplacementOnly (name, &len, &gkind);
			gonly = buf != NULL;
			if (gonly)
			{
				// the engine's own path for it (Mod_ForName: no original -> the glTF file), reported for the log; the tiles below use their own copy
				extern model_t	*Mod_ForName (char *name, qboolean crash);
				model_t			*mm = Mod_ForName (name, false);

				ri.Con_Printf (PRINT_ALL, "r_modeltest px: %s: Mod_ForName loaded it from its %s file: %s (%i frames, %i vertices, %i triangles)\n", name, RM_RepFormat (gkind),
					mm && mm->type == mod_alias && mm->rm && mm->rm->gltf ? "yes" : "NO", mm && mm->rm ? mm->rm->num_frames : 0, mm && mm->rm ? mm->rm->num_verts : 0,
					mm && mm->rm ? mm->rm->num_tris : 0);
			}
		}
		if (len <= 0 || !buf)
			continue;
		RM_ArenaInit (&arena, 0);
		rm = !gonly ? RM_Load (&arena, name, (const byte *)buf, len, 0, &err)
			: gkind == RM_REP_MD3 ? RM_Md3Origin (&arena, name, (const byte *)buf, len, &err) : RM_GltfOrigin (&arena, name, (const byte *)buf, len, &err);
		if (!rm)
		{
			if (gonly)
				ri.Con_Printf (PRINT_ALL, "r_modeltest px: %s: %s-only model rejected: %s\n", name, RM_RepFormat (gkind), err.drop_msg);
			ri.FS_FreeFile (buf);
			continue;
		}
		memset (&tm, 0, sizeof(tm));
		Com_sprintf (tm.name, sizeof(tm.name), "%s", name);
		tm.type = mod_alias;
		tm.rm = rm;
		garena_used = 0;
		pxglb = NULL;
		if (use_gltf)
		{
			// px gltf: the model's replacement X.glb (skeletal or morph targets) or X.md3 instead of the original, where there is one
			int		glblen = 0, kind = 0;
			byte	*glb = RM_FindReplacement (name, &glblen, &kind);

			if (glb)
			{
				rm_error_t	gerr;
				rmodel_t	*g;

				RM_ArenaInit (&garena, 0);
				g = kind == RM_REP_MD3 ? RM_LoadMd3 (&garena, name, rm, glb, glblen, 0, &gerr) : RM_LoadGltf (&garena, name, rm, glb, glblen, 0, &gerr);
				if (g)
				{
					pxorig = rm;
					tm.rm = rm = g;
					garena_used = 1;
					pxglb = glb;
				}
				else
				{
					ri.Con_Printf (PRINT_ALL, "r_modeltest px: %s: replacement rejected: %s\n", name, gerr.drop_msg);
					RM_ArenaFree (&garena);
					ri.FS_FreeFile (glb);
				}
			}
		}
		rm_pbr_disabled = Mod_PbrDisabled ();
		RM_PropsResolve (rm, name, 0);			// the properties the draw reads, as Mod_LoadAliasModel resolves them
		if (pxglb)
		{
			// the replacement's material images (base colour x factor, metallicRoughness, emissive, samplers), loaded as the game loads
			// them (they stay registered until the next map); the original's skins are the test skins below, as before
			Mod_PropsImages (&tm, rm, pxglb);
			ri.FS_FreeFile (pxglb);
			pxglb = NULL;
			if (Mod_PbrErrors (rm, name))
			{
				// rejected as Mod_LoadAliasModel rejects it: the original is drawn
				ri.Con_Printf (PRINT_ALL, "r_modeltest px: %s: replacement rejected (its materials, above): the original is drawn\n", name);
				tm.rm = rm = pxorig;
				RM_PropsResolve (rm, name, 0);
			}
		}
		for (k = 0; k < MAX_MD2SKINS; k++)
			tm.skins[k] = (k % 9 == 8 || gonly) ? NULL : px_skin[k % 9];		// (a glTF-only model has no skins: its material's own colour)
		PX_UPLOAD (rm);
		memset (mosaic, 0, mw * mh * 3);
		for (k = 0; k < ncfg; k++)
		{
			int		col = k % PX_COLS, row = k / PX_COLS, y;

			// the custom skin of the "customskin" configuration
			fakeskin[MAX_MD2SKINS].texnum = px_skin[9]->texnum;
			PxCase (&cfgs[k], &tm, rm->num_frames, testdl, fog, tile);
			for (y = 0; y < PX_H; y++)
				memcpy (mosaic + (((size_t)(row * PX_H + y)) * mw + col * PX_W) * 3, tile + (size_t)(PX_H - 1 - y) * PX_W * 3, PX_W * 3);
			ncase++;
		}
		Com_sprintf (path, sizeof(path), "%s_%03d.tga", prefix, nmodels);
		PxWriteTGA (path, mosaic, mw, mh);
		fprintf (idx, "%03d %s\n", nmodels, name);
		nmodels++;
		PX_FREE (rm);
		RM_PropsFree (rm);
		if (garena_used)
			RM_ArenaFree (&garena);
		RM_ArenaFree (&arena);
		ri.FS_FreeFile (buf);
	}
	fprintf (idx, "# configurations (row by row, %d per row):", PX_COLS);
	for (i = 0; i < ncfg; i++)
		fprintf (idx, " %s", cfgs[i].name);
	fprintf (idx, "\n");
	fclose (idx);

	rm_sprite_hook = NULL;
	qglDisable (GL_SCISSOR_TEST);
	qglDisable (GL_FOG);
	PxFreeSkins ();
	*r_directional_lighting = saved_dir; *r_lefthand = saved_left; *r_showbbox = saved_bbox; *gl_shadows = saved_shadows;
	ml_post_off = 0;
	r_newrefdef.dlights = saved_dl;
	r_newrefdef.num_dlights = saved_ndl;
	gldepthmin = saved_dmin;
	gldepthmax = saved_dmax;
	r_newrefdef.time = saved_time;
	R_SetGL2D ();
	free (mosaic);
	free (tile);
	free (text);
#ifdef RM_GPU_PATH
	ri.Con_Printf (PRINT_ALL, "r_modeltest px: %i models, %i cases%s, GL errors seen %i, pictures %s_NNN.tga\n", nmodels, ncase, fog ? " (fog)" : "", rmg_errors_seen, prefix);
	rmg_check_errors = 0;
#else
	ri.Con_Printf (PRINT_ALL, "r_modeltest px: %i models, %i cases%s, pictures %s_NNN.tga\n", nmodels, ncase, fog ? " (fog)" : "", prefix);
#endif
}

// The record is made from the view of the last frame. The view a map starts with settles by fractions of a unit while the player lands, and the
// light styles animate with the time, so two runs of one build used to give different logs (one comparison found 857 of 16354 lines differing
// between two runs of the same build). The record therefore uses a snapped view (origin to 32 units, angles to 5 degrees, the frustum rebuilt
// from it) and light styles all at 1; both are restored afterwards.
extern vec3_t		vright, vup, r_origin;
extern void			R_SetFrustum (void);
static lightstyle_t	rec_styles[MAX_LIGHTSTYLES];
static struct
{
	vec3_t			vieworg, viewangles, vpn, vright, vup, r_origin;
	cplane_t		frustum[4];
	lightstyle_t	*styles;
} rec_view;

static float RecSnap (float v, float step)
{
	return (float)floor (v / step + 0.5) * step;
}

static void RecFixView (int on)
{
	int		i;

	if (on)
	{
		VectorCopy (r_newrefdef.vieworg, rec_view.vieworg); VectorCopy (r_newrefdef.viewangles, rec_view.viewangles);
		VectorCopy (vpn, rec_view.vpn); VectorCopy (vright, rec_view.vright); VectorCopy (vup, rec_view.vup); VectorCopy (r_origin, rec_view.r_origin);
		memcpy (rec_view.frustum, frustum, sizeof(rec_view.frustum));
		rec_view.styles = r_newrefdef.lightstyles;
		for (i = 0; i < 3; i++)
		{
			r_newrefdef.vieworg[i] = RecSnap (r_newrefdef.vieworg[i], 32);
			r_newrefdef.viewangles[i] = RecSnap (r_newrefdef.viewangles[i], 5);
		}
		VectorCopy (r_newrefdef.vieworg, r_origin);
		AngleVectors (r_newrefdef.viewangles, vpn, vright, vup);
		R_SetFrustum ();
		for (i = 0; i < MAX_LIGHTSTYLES; i++)
		{
			rec_styles[i].rgb[0] = rec_styles[i].rgb[1] = rec_styles[i].rgb[2] = 1;
			rec_styles[i].white = 3;
		}
		r_newrefdef.lightstyles = rec_styles;
	}
	else
	{
		VectorCopy (rec_view.vieworg, r_newrefdef.vieworg); VectorCopy (rec_view.viewangles, r_newrefdef.viewangles);
		VectorCopy (rec_view.vpn, vpn); VectorCopy (rec_view.vright, vright); VectorCopy (rec_view.vup, vup); VectorCopy (rec_view.r_origin, r_origin);
		memcpy (frustum, rec_view.frustum, sizeof(rec_view.frustum));
		r_newrefdef.lightstyles = rec_view.styles;
	}
}

static void Test_f (void)
{
	char			path[MAX_OSPATH], *text, *s, *e, name[MAX_QPATH];
	FILE			*f, *log, *rec = NULL;
	long			flen;
	int				i, ncase = 0, nmodels = 0, nskip = 0;
	int				gltf_mode = 0, gl_cases[3] = {0, 0, 0};
	cvar_t			saved_dir, saved_left, saved_bbox, saved_shadows;
	dlight_t		*saved_dl = r_newrefdef.dlights;
	float			rec_saved_time;
	int				saved_ndl = r_newrefdef.num_dlights;
	dlight_t		testdl[2];

	if (ri.Cmd_Argc () < 2)
	{
		ri.Con_Printf (PRINT_ALL, "usage: r_modeltest <listfile> [logfile] [gltf | px [fog] [gltf]]\n");
		return;
	}
	if (ri.Cmd_Argc () > 3 && !strcmp (ri.Cmd_Argv (3), "px"))
	{
		int		a, fogarg = 0, glbarg = 0;

		for (a = 4; a < ri.Cmd_Argc (); a++)
		{
			if (!strcmp (ri.Cmd_Argv (a), "fog"))
				fogarg = 1;
			else if (!strcmp (ri.Cmd_Argv (a), "gltf"))
				glbarg = 1;
		}
		Px_f (ri.Cmd_Argv (1), ri.Cmd_Argv (2), fogarg, glbarg);
		return;
	}
	f = fopen (ri.Cmd_Argv (1), "rb");
	if (!f)
	{
		ri.Con_Printf (PRINT_ALL, "r_modeltest: can't open %s\n", ri.Cmd_Argv (1));
		return;
	}
	fseek (f, 0, SEEK_END); flen = ftell (f); fseek (f, 0, SEEK_SET);
	if (flen < 0)
	{
		fclose (f);
		ri.Con_Printf (PRINT_ALL, "r_modeltest: can't read %s\n", ri.Cmd_Argv (1));
		return;
	}
	text = (char *)R_Malloc (flen + 1, "Test_f");
	fread (text, 1, flen, f);
	fclose (f);
	text[flen] = 0;
	Com_sprintf (path, sizeof(path), "%s", ri.Cmd_Argc () > 2 ? ri.Cmd_Argv (2) : "kpmodeltest.txt");
	gltf_mode = ri.Cmd_Argc () > 3 && !strcmp (ri.Cmd_Argv (3), "gltf");
	if (gltf_mode && ri.Cmd_Argc () > 4 && !strcmp (ri.Cmd_Argv (4), "dump"))
	{
		char	rp[MAX_OSPATH + 8];

		Com_sprintf (rp, sizeof(rp), "%s.rec", path);
		rec = fopen (rp, "wb");
		if (!rec)
			ri.Con_Printf (PRINT_ALL, "r_modeltest: can't write %s\n", rp);
	}
	log = fopen (path, "wb");
	if (!log)
	{
		ri.Con_Printf (PRINT_ALL, "r_modeltest: can't write %s\n", path);
		if (rec)
			fclose (rec);
		free (text);
		return;
	}

	for (i = 0; i < MAX_MD2SKINS + 2; i++)
	{
		memset (&fakeskin[i], 0, sizeof(fakeskin[i]));
		fakeskin[i].texnum = 60000 + i;
	}
	RecFixView (1);
	memset (testdl, 0, sizeof(testdl));
	testdl[0].origin[0] = r_newrefdef.vieworg[0] + 60; testdl[0].origin[1] = r_newrefdef.vieworg[1]; testdl[0].origin[2] = r_newrefdef.vieworg[2];
	testdl[0].color[0] = 1; testdl[0].color[1] = 0.6f; testdl[0].color[2] = 0.2f; testdl[0].intensity = 250;
	testdl[1].origin[0] = r_newrefdef.vieworg[0] + 100; testdl[1].origin[1] = r_newrefdef.vieworg[1] + 30; testdl[1].origin[2] = r_newrefdef.vieworg[2] - 10;
	testdl[1].color[0] = 0.2f; testdl[1].color[1] = 0.8f; testdl[1].color[2] = 1; testdl[1].intensity = 400;

	saved_dir = *r_directional_lighting; saved_left = *r_lefthand; saved_bbox = *r_showbbox; saved_shadows = *gl_shadows;
	ml_post_off = 1;
	gl_shadows->value = 1;
	FindSpot ();
	rec_saved_time = r_newrefdef.time;
	r_newrefdef.time = 0.5f;			// RF_GLOW pulses with the time: the record must not depend on how long the map has been running
	Hook (1);
	rm_sprite_hook = SpriteHook;
#ifdef RM_GPU_PATH
	rm_test_hook = RecHook;
#endif

	for (s = text; *s; )
	{
		void			*buf = NULL;
		int				len, k;
		rm_arena_t		arena;
		rm_error_t		err;
		rmodel_t		*rm;
		model_t			tm;

		e = s;
		while (*e && *e != '\n')
			e++;
		if (*e)
			*e++ = 0;
		while (*s == ' ' || *s == '\t')
			s++;
		{
			char *t = s + strlen (s);

			while (t > s && (t[-1] == '\r' || t[-1] == ' ' || t[-1] == '\t'))
				*--t = 0;
		}
		Com_sprintf (name, sizeof(name), "%s", s);
		s = e;
		if (!name[0] || name[0] == '#')
			continue;
		len = ri.FS_LoadFile (name, &buf);
		if (len <= 0 || !buf)
			continue;
		RM_ArenaInit (&arena, 0);
		rm = RM_Load (&arena, name, (const byte *)buf, len, 0, &err);
		if (!rm)
		{
			ri.FS_FreeFile (buf);
			nskip++;
			continue;
		}
		memset (&tm, 0, sizeof(tm));
		Com_sprintf (tm.name, sizeof(tm.name), "%s", name);
		tm.type = mod_alias;
		tm.rm = rm;
		RM_PropsResolve (rm, name, 0);			// the properties the draw reads, as Mod_LoadAliasModel resolves them
		for (k = 0; k < MAX_MD2SKINS; k++)
			tm.skins[k] = (k % 9 == 8) ? NULL : &fakeskin[k];
		nmodels++;

		for (k = 0; k < (int)(sizeof(cfgs) / sizeof(cfgs[0])); k++)
		{
			unsigned	h1;
			int			n1;

			n1 = RunOne (&cfgs[k], &tm, rm->num_frames, testdl);
			h1 = Fnv (tlog, n1);
			fprintf (log, "%s | %s | OK %08x %i\n", name, cfgs[k].name, h1, n1);
			ncase++;
		}

		// glTF replacement (third argument "gltf"): every configuration is drawn with the original and with the replacement and the
		// two records are compared: IDENTICAL, NEAR (floats within tolerance, the largest difference shown) or
		// DIFFERENT (first differing word). Models without a replacement are not listed.
		if (gltf_mode)
		{
			int		glblen = 0, kind = 0;
			byte	*glb = RM_FindReplacement (name, &glblen, &kind);		// an X.md3 too (its records under "md3")

			if (glb)
			{
				rm_arena_t		garena;
				rm_error_t		gerr;
				rmodel_t		*g;

				RM_ArenaInit (&garena, 0);
				g = kind == RM_REP_MD3 ? RM_LoadMd3 (&garena, name, rm, glb, glblen, 0, &gerr) : RM_LoadGltf (&garena, name, rm, glb, glblen, 0, &gerr);
				if (!g)
					fprintf (log, "%s | %s | REJECTED %s\n", name, kind == RM_REP_MD3 ? "md3" : "gltf", gerr.digest_msg);
				else
				{
					model_t		tg = tm;

					tg.rm = g;
					RM_PropsResolve (g, name, 0);
					for (k = 0; k < (int)(sizeof(cfgs) / sizeof(cfgs[0])); k++)
					{
						int				n1, n2, at, r;
						double			maxd;
						unsigned		*a;
						unsigned char	*ka;

						n1 = RunOne (&cfgs[k], &tm, rm->num_frames, testdl);
						a = (unsigned *)R_Malloc ((n1 + 1) * sizeof(unsigned), "Test_f");
						ka = (unsigned char *)R_Malloc (n1 + 1, "Test_f");
						memcpy (a, tlog, n1 * sizeof(unsigned));
						memcpy (ka, tkind, n1);
						n2 = RunOne (&cfgs[k], &tg, rm->num_frames, testdl);
						if (rec)
						{
							char	nm[64], cn[16];

							memset (nm, 0, sizeof(nm));
							memset (cn, 0, sizeof(cn));
							strncpy (nm, name, sizeof(nm) - 1);
							strncpy (cn, cfgs[k].name, sizeof(cn) - 1);
							fwrite ("RREC", 1, 4, rec);
							fwrite (nm, 1, sizeof(nm), rec);
							fwrite (cn, 1, sizeof(cn), rec);
							fwrite (&n2, 4, 1, rec);
							fwrite (tlog, 4, n2, rec);
							fwrite (tkind, 1, n2, rec);
							fwrite (tseg, 1, n2, rec);
						}
						r = CompareRecords (a, ka, n1, tlog, n2, &maxd, &at);
						if (r == 0)
							fprintf (log, "%s | %s | gltf IDENTICAL %i\n", name, cfgs[k].name, n1);
						else if (r == 1)
							fprintf (log, "%s | %s | gltf NEAR %i maxdiff=%.3g\n", name, cfgs[k].name, n1, maxd);
						else
							fprintf (log, "%s | %s | gltf DIFFERENT %i/%i first-word=%i (%s) %08x vs %08x\n", name, cfgs[k].name, n1, n2, at,
								at >= 0 && at < n1 && at < n2 ? (ka[at] ? "float" : "integer or call") : "length",
								at >= 0 && at < n1 ? a[at] : 0, at >= 0 && at < n2 ? tlog[at] : 0);
						gl_cases[r]++;
						free (a);
						free (ka);
					}
					RM_PropsFree (g);
				}
				RM_ArenaFree (&garena);
				ri.FS_FreeFile (glb);
			}
		}
		RM_PropsFree (rm);
		RM_ArenaFree (&arena);
		ri.FS_FreeFile (buf);
	}

	rm_sprite_hook = NULL;
#ifdef RM_GPU_PATH
	rm_test_hook = NULL;
#endif
	Hook (0);
	*r_directional_lighting = saved_dir; *r_lefthand = saved_left; *r_showbbox = saved_bbox; *gl_shadows = saved_shadows;
	ml_post_off = 0;
	r_newrefdef.dlights = saved_dl;
	r_newrefdef.num_dlights = saved_ndl;
	r_newrefdef.time = rec_saved_time;
	RecFixView (0);
	fprintf (log, "# %i models, %i cases, %i skipped\n", nmodels, ncase, nskip);
	if (gltf_mode)
		fprintf (log, "# gltf replacements: %i identical, %i near, %i different\n", gl_cases[0], gl_cases[1], gl_cases[2]);
	fclose (log);
	if (rec)
		fclose (rec);
	free (text);
	ri.Con_Printf (PRINT_ALL, "r_modeltest: %i models, %i cases (%i skipped), log %s\n", nmodels, ncase, nskip, path);
}


//=============================================================================
// r_pbrtest CASEFILE PREFIX (development, like r_modeltest px). Draws test models through the real draw path (Mod_ForName:
// the engine's own loading, rules and uploads) as tiles of a square view, with the light point and the light set forced (rm_lightforce), the
// entity at angles 0 (model space = world space about its origin) and the eye far away along a model-space direction, so N.L and N.V are the
// same over the tile's centre. One picture per model (PREFIX_NNN.tga, tiles in a row of up to 8), PREFIX_index.txt: model and tile names.
//   model PATH                                  a model (X.md2 with its X.glb, or a glTF-only X.mdx)
//   tile NAME EX EY EZ table S [G B]           the eye direction (model space); table lighting with the light point S (grey, or R G B)
//   tile NAME EX EY EZ flat S                  lighting = flat with the light point S (the model's .props must say lighting = flat)
//   tile NAME EX EY EZ dir N  LX LY LZ R G B ...   directional lighting: N lights, model-space directions and shade colours
//   size N                                      tile size in pixels (default 64), before the first model
//   dist D, fov F                               eye distance (default 1024) and field of view (default 1.25 degrees)

#define PT_MAXTILES	64

typedef struct
{
	char			name[32];
	float			eye[3];
	rm_lightforce_t	f;
	int				ndl;				// dynamic lights of the tile ("dl X Y Z I R G B": model space, intensity, colour)
	dlight_t		dl[8];
} ptile_t;

extern model_t	*Mod_ForName (char *name, qboolean crash);

static void PtAngles (const float *d, float *ang)
{
	float	f = (float)sqrt (d[0] * d[0] + d[1] * d[1]);

	ang[0] = -(float)(atan2 (d[2], f) * 180 / M_PI);
	ang[1] = (float)(atan2 (d[1], d[0]) * 180 / M_PI);
	ang[2] = 0;
}

static int PtParse (char *line, ptile_t *t)
{
	char	mode[16];
	int		n = 0, k;
	float	v[48];
	char	*p;

	memset (t, 0, sizeof(*t));
	{
		// the dynamic lights at the end of the line
		char	*d = strstr (line, " dl ");

		while (d && t->ndl < 8)
		{
			float	x[7];

			*d = 0;
			if (sscanf (d + 4, "%f %f %f %f %f %f %f", &x[0], &x[1], &x[2], &x[3], &x[4], &x[5], &x[6]) != 7)
				return 0;
			memcpy (t->dl[t->ndl].origin, x, 3 * sizeof(float));
			t->dl[t->ndl].intensity = x[3];
			memcpy (t->dl[t->ndl].color, x + 4, 3 * sizeof(float));
			t->ndl++;
			d = strstr (d + 4, " dl ");
		}
	}
	if (sscanf (line, "tile %31s %f %f %f %15s%n", t->name, &t->eye[0], &t->eye[1], &t->eye[2], mode, &n) < 5)
		return 0;
	p = line + n;
	for (k = 0; k < 48; k++)
	{
		int		m = 0;

		if (sscanf (p, " %f%n", &v[k], &m) < 1)
			break;
		p += m;
	}
	t->f.on = 1;
	if (!strcmp (mode, "table") || !strcmp (mode, "flat"))
	{
		t->f.mode = !strcmp (mode, "flat") ? 2 : 0;
		if (k < 1)
			return 0;
		t->f.s[0] = v[0];
		t->f.s[1] = k >= 3 ? v[1] : v[0];
		t->f.s[2] = k >= 3 ? v[2] : v[0];
	}
	else if (!strcmp (mode, "dir"))
	{
		int		i, nl = k > 0 ? (int)v[0] : 0;

		t->f.mode = 1;
		if (nl < 0 || nl > RMG_NUM_LIGHTS || k < 1 + nl * 6)
			return 0;
		t->f.nl = nl;
		for (i = 0; i < nl; i++)
		{
			memcpy (t->f.ld[i], v + 1 + i * 6, 3 * sizeof(float));
			memcpy (t->f.lc[i], v + 4 + i * 6, 3 * sizeof(float));
		}
	}
	else
		return 0;
	VectorNormalize (t->eye);
	return 1;
}

static void PtTile (model_t *mod, const ptile_t *t, int size, float dist, float fov, byte *out)
{
	entity_t	e;
	vec3_t		dir;
	refdef_t	saved = r_newrefdef;
	float		sv_dir = r_directional_lighting->value, sv_sh = gl_shadows->value, sv_lerp = r_lerpmodels->value;

	while (qglGetError () != GL_NO_ERROR)
		;
	ml_post_off = 1;
	memset (&e, 0, sizeof(e));
	VectorCopy (spot_org, e.origin);
	VectorCopy (e.origin, e.oldorigin);
	e.model = mod;
	e.renderfx2 = t->f.mode == 1 ? RF2_DIR_LIGHTS : 0;
	r_directional_lighting->value = t->f.mode == 1;
	gl_shadows->value = 0;
	r_newrefdef.x = 0;
	r_newrefdef.y = vid.height - size;
	r_newrefdef.width = r_newrefdef.height = size;
	r_newrefdef.fov_x = r_newrefdef.fov_y = fov;
	VectorMA (e.origin, dist, (float *)t->eye, r_newrefdef.vieworg);
	VectorScale ((float *)t->eye, -1, dir);
	PtAngles (dir, r_newrefdef.viewangles);
	{
		static dlight_t	dls[8];
		int				k;

		for (k = 0; k < t->ndl; k++)
		{
			dls[k] = t->dl[k];
			VectorAdd (dls[k].origin, e.origin, dls[k].origin);		// (angles 0: model space is world space about the origin)
		}
		r_newrefdef.dlights = dls;
		r_newrefdef.num_dlights = t->ndl;
	}
	r_newrefdef.time = 0.5f;
	R_SetupGL ();
	GL_EnableMultitexture (false);
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglEnable (GL_SCISSOR_TEST);
	qglScissor (0, 0, size, size);
	gldepthmin = 0;
	gldepthmax = 1;
	qglDepthRange (0, 1);
	qglDepthFunc (GL_LEQUAL);
	qglDepthMask (1);
	qglClearColor (0, 0, 0, 1);
	qglClear (GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
	qglDisable (GL_FOG);
	qglEnable (GL_TEXTURE_2D);
	currententity = &e;
	currentmodel = mod;
	rm_lightforce = t->f;
	R_DrawMeshModel (&e, 0);
	memset (&rm_lightforce, 0, sizeof(rm_lightforce));
	qglReadBuffer (GL_BACK);
	qglPixelStorei (GL_PACK_ALIGNMENT, 1);
	qglReadPixels (0, 0, size, size, GL_RGB, GL_UNSIGNED_BYTE, out);		// bottom row first
	qglDisable (GL_SCISSOR_TEST);
	r_newrefdef = saved;
	r_directional_lighting->value = sv_dir;
	ml_post_off = 0;
	gl_shadows->value = sv_sh;
	r_lerpmodels->value = sv_lerp;
}

// draws the tiles of one model (a mosaic row) and lists them in the index
static void PtModel (const char *name, ptile_t *tiles, int ntiles, int size, float dist, float fov, const char *prefix, int k, FILE *idx)
{
	model_t	*mod = Mod_ForName ((char *)name, false);
	byte	*tile, *mosaic;
	char	path[512];
	int		t, y;

	if (!mod || mod->type != mod_alias || !ntiles)
	{
		ri.Con_Printf (PRINT_ALL, "r_pbrtest: %s: not loaded or no tiles\n", name);
		return;
	}
	tile = (byte *)R_Malloc ((size_t)size * size * 3, "PtModel");
	mosaic = (byte *)R_Malloc ((size_t)size * size * 3 * ntiles, "PtModel");
	for (t = 0; t < ntiles; t++)
	{
		PtTile (mod, &tiles[t], size, dist, fov, tile);
		for (y = 0; y < size; y++)
			memcpy (mosaic + ((size_t)y * size * ntiles + (size_t)t * size) * 3, tile + (size_t)(size - 1 - y) * size * 3, (size_t)size * 3);
	}
	Com_sprintf (path, sizeof(path), "%s_%03d.tga", prefix, k);
	PxWriteTGA (path, mosaic, size * ntiles, size);
	fprintf (idx, "model %03d %s %d\n", k, name, ntiles);
	for (t = 0; t < ntiles; t++)
		fprintf (idx, "tile %d %s\n", t, tiles[t].name);
	free (tile);
	free (mosaic);
}

static void PbrTest_f (void)
{
	char		path[512], line[1024], prefix[400], cur[MAX_QPATH] = "";
	FILE		*f, *idx;
	ptile_t		*tiles = (ptile_t *)calloc (PT_MAXTILES, sizeof(ptile_t));
	int			ntiles = 0, size = 64, nmodels = 0;
	float		dist = 1024, fov = 1.25f;

	if (ri.Cmd_Argc () < 3)
	{
		ri.Con_Printf (PRINT_ALL, "usage: r_pbrtest CASEFILE PREFIX   (development)\n");
		free (tiles);
		return;
	}
	f = fopen (ri.Cmd_Argv (1), "rb");
	if (!f)
	{
		ri.Con_Printf (PRINT_ALL, "r_pbrtest: can't open %s\n", ri.Cmd_Argv (1));
		free (tiles);
		return;
	}
	Com_sprintf (prefix, sizeof(prefix), "%s", ri.Cmd_Argv (2));
	Com_sprintf (path, sizeof(path), "%s_index.txt", prefix);
	idx = fopen (path, "wb");
	if (!idx)
	{
		ri.Con_Printf (PRINT_ALL, "r_pbrtest: can't write %s\n", path);
		fclose (f);
		free (tiles);
		return;
	}
	FindSpot ();
	while (fgets (line, sizeof(line), f))
	{
		char	m[MAX_QPATH];

		if (sscanf (line, "model %63s", m) == 1)
		{
			// the tiles that follow a model line are that model's
			if (cur[0])
				PtModel (cur, tiles, ntiles, size, dist, fov, prefix, nmodels++, idx);
			strcpy (cur, m);
			ntiles = 0;
		}
		else if (!strncmp (line, "tile ", 5) && ntiles < PT_MAXTILES)
		{
			if (PtParse (line, &tiles[ntiles]))
				ntiles++;
			else
				ri.Con_Printf (PRINT_ALL, "r_pbrtest: bad line: %s", line);
		}
		else if (sscanf (line, "size %d", &size) == 1 || sscanf (line, "dist %f", &dist) == 1 || sscanf (line, "fov %f", &fov) == 1)
		{
			if (size < 8 || size > 512)
				size = 64;
		}
	}
	if (cur[0])
		PtModel (cur, tiles, ntiles, size, dist, fov, prefix, nmodels++, idx);
	fclose (f);
	fclose (idx);
	free (tiles);
	ri.Con_Printf (PRINT_ALL, "r_pbrtest: %i models, tiles of %i pixels, pictures %s_NNN.tga\n", nmodels, size, prefix);
}

void Mdl_TestInit (void)
{
	ri.Cmd_AddCommand ("r_modeltest", Test_f);
	ri.Cmd_AddCommand ("r_pbrtest", PbrTest_f);
}

void Mdl_TestShutdown (void)
{
	ri.Cmd_RemoveCommand ("r_modeltest");
	ri.Cmd_RemoveCommand ("r_pbrtest");
}
