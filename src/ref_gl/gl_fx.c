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
 * gl_fx.c: effects layer of the renderer. See gl_fx.h.
 */
#include "gl_local.h"
#include "gl_glstate.h"
#include "gl_core.h"
#include "gl_prof.h"
#include "gl_fx.h"
#include "gl_rmodel.h"
#include "gl_vr.h"

/*
=============================================================================

  CRC32

=============================================================================
*/
static unsigned	fx_crctab[256];

static void FX_CrcInit (void)
{
	unsigned	i, k, c;

	for (i = 0; i < 256; i++)
	{
		c = i;
		for (k = 0; k < 8; k++)
			c = (c & 1) ? 0xedb88320u ^ (c >> 1) : c >> 1;
		fx_crctab[i] = c;
	}
}

static unsigned FX_Crc (unsigned crc, const void *data, int n)
{
	const byte	*p = (const byte *)data;

	crc = ~crc;
	while (n-- > 0)
		crc = fx_crctab[(crc ^ *p++) & 0xff] ^ (crc >> 8);
	return ~crc;
}

/*
=============================================================================

  r_fxdigest

=============================================================================
*/
static cvar_t	*r_fxdigest, *r_fxdigest_range;
int				fxd_on;
static FILE		*fxd_file;
static void		FXD_Props (void);
static char		fxd_path[MAX_OSPATH];
static int		fxd_frame;
static int		fxd_spawns;
static unsigned	fxd_spawncrc;

// the run of draws being folded: its state text, primitive, vertex count, CRC and number of draws
static char		fxd_state[256];
static const char *fxd_runpath;
static GLenum	fxd_runprim;
static int		fxd_runverts, fxd_rundraws;
static unsigned	fxd_runcrc;
static int		fxd_lasttex = -1;
static const char *fxd_lastname = "";

static const char *FXD_TexName (int texnum)
{
	int		i;
	image_t	*im;

	if (texnum == fxd_lasttex)
		return fxd_lastname;
	fxd_lasttex = texnum;
	fxd_lastname = "?";
	for (i = 0, im = gltextures; i < numgltextures; i++, im++)
		if (im->texnum == texnum && im->name[0])
		{
			fxd_lastname = im->name;
			break;
		}
	return fxd_lastname;
}

static void FXD_EndRun (void)
{
	if (!fxd_rundraws)
		return;
	if (fxd_file)
		fprintf (fxd_file, "%d %s %s prim=%d nv=%d crc=%08x draws=%d\n", fxd_frame, fxd_runpath, fxd_state, (int)fxd_runprim, fxd_runverts, fxd_runcrc, fxd_rundraws);
	fxd_rundraws = 0;
}

// One draw of an effect path: the state is read back from GL (digest mode only), the vertex bytes are hashed in order.
void FXD_Draw (const char *path, GLenum prim, int nverts, const void *bytes, int nbytes)
{
	char		st[256];
	GLint		bsrc = 0, bdst = 0, cullmode = 0, atfunc = 0, prog = 0, envmode = 0, shade = 0, dmask = 0;
	GLfloat		dr[2] = { 0, 0 }, atref = 0, pr[16];
	int			tex2d, blend, cull, at, fog, dtest;

	if (!fxd_on)
		return;
	tex2d = qglIsEnabled (GL_TEXTURE_2D);
	blend = qglIsEnabled (GL_BLEND);
	qglGetIntegerv (GL_BLEND_SRC, &bsrc);
	qglGetIntegerv (GL_BLEND_DST, &bdst);
	qglGetFloatv (GL_DEPTH_RANGE, dr);
	cull = qglIsEnabled (GL_CULL_FACE);
	qglGetIntegerv (GL_CULL_FACE_MODE, &cullmode);
	at = qglIsEnabled (GL_ALPHA_TEST);
	qglGetIntegerv (GL_ALPHA_TEST_FUNC, &atfunc);
	qglGetFloatv (GL_ALPHA_TEST_REF, &atref);
	fog = qglIsEnabled (GL_FOG);
	dtest = qglIsEnabled (GL_DEPTH_TEST);
	qglGetIntegerv (GL_DEPTH_WRITEMASK, &dmask);
	if (glcaps.gl21)
		qglGetIntegerv (GLC_CURRENT_PROGRAM, &prog);
	qglGetTexEnviv (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &envmode);
	qglGetIntegerv (GL_SHADE_MODEL, &shade);
	// the modelview is not recorded: the view of a timedemo frame differs in the last bits between runs of one build
	qglGetFloatv (GL_PROJECTION_MATRIX, pr);
	Com_sprintf (st, sizeof (st), "tex=%s blend=%d:%x,%x dr=%g,%g cull=%d:%x at=%d:%x,%g fog=%d dt=%d dm=%d prog=%d env=%x shade=%x pr=%08x",
		tex2d ? FXD_TexName (gl_state.currenttextures[gl_state.currenttmu]) : "-", blend, bsrc, bdst, dr[0], dr[1], cull, cullmode,
		at, atfunc, atref, fog, dtest, dmask, prog, envmode, shade, FX_Crc (0, pr, sizeof (pr)));
	if (fxd_rundraws && (prim != fxd_runprim || fxd_runpath != path || strcmp (st, fxd_state)))
		FXD_EndRun ();
	if (!fxd_rundraws)
	{
		strcpy (fxd_state, st);
		fxd_runpath = path;
		fxd_runprim = prim;
		fxd_runverts = 0;
		fxd_runcrc = 0;
	}
	fxd_runverts += nverts;
	fxd_runcrc = FX_Crc (fxd_runcrc, bytes, nbytes);
	fxd_rundraws++;
}

// per type and world frame: SFX sprites spawned, visited by the draw loop, quads emitted (the digest's "types" line)
static int		fxd_tspawn[256], fxd_tvisit[256], fxd_tquads[256];

void FXD_Visit (int type)
{
	if (type >= 0 && type < 256)
		fxd_tvisit[type]++;
}

void FXD_Spawn (int type, int flags, const float *origin, const float *dir, int a5, float life, float size0, float size1, float a9, float size, float a11, float a12, float a13)
{
	float	f[8];

	if (!fxd_file)
		return;
	fxd_spawns++;
	if (type >= 0 && type < 256)
		fxd_tspawn[type]++;
	fxd_spawncrc = FX_Crc (fxd_spawncrc, &type, 4);
	fxd_spawncrc = FX_Crc (fxd_spawncrc, &flags, 4);
	fxd_spawncrc = FX_Crc (fxd_spawncrc, origin, 12);
	fxd_spawncrc = FX_Crc (fxd_spawncrc, dir, 12);
	fxd_spawncrc = FX_Crc (fxd_spawncrc, &a5, 4);
	f[0] = life; f[1] = size0; f[2] = size1; f[3] = a9; f[4] = size; f[5] = a11; f[6] = a12; f[7] = a13;
	fxd_spawncrc = FX_Crc (fxd_spawncrc, f, sizeof (f));
}

static void FXD_Close (void)
{
	FXD_EndRun ();
	if (fxd_file)
		fclose (fxd_file);
	fxd_file = NULL;
	fxd_path[0] = 0;
	fxd_on = 0;
}

void FXD_FrameBegin (int worldframe)
{
	int		lo = 0, hi = 0x7fffffff;

	fxd_on = 0;
	if (!r_fxdigest || !r_fxdigest->string[0])
	{
		if (fxd_file)
			FXD_Close ();
		return;
	}
	if (!fxd_file || strcmp (fxd_path, r_fxdigest->string))
	{
		if (fxd_file)
			FXD_Close ();
		Com_sprintf (fxd_path, sizeof (fxd_path), "%s", r_fxdigest->string);
		fxd_file = fopen (fxd_path, "w");
		if (!fxd_file)
		{
			ri.Con_Printf (PRINT_ALL, "r_fxdigest: can't write %s\n", fxd_path);
			ri.Cvar_Set ("r_fxdigest", "");
			fxd_path[0] = 0;
			return;
		}
		fprintf (fxd_file, "# r_fxdigest: frame path state prim nv crc draws; per frame: spawns\n");
		FXD_Props ();
	}
	if (r_fxdigest_range && r_fxdigest_range->string[0])
	{
		const char	*s = r_fxdigest_range->string, *t;

		lo = hi = atoi (s);
		if ((t = strchr (s, '-')) != NULL)
			hi = atoi (t + 1);
	}
	fxd_frame = worldframe;
	fxd_on = worldframe >= 0 && worldframe >= lo && worldframe <= hi;
}

void FXD_FrameEnd (void)
{
	FXD_EndRun ();
	if (fxd_on && fxd_file)
	{
		int		t;

		fprintf (fxd_file, "%d spawns n=%d crc=%08x view=%d,%d fov=%.9g,%.9g\n", fxd_frame, fxd_spawns, fxd_spawncrc, r_newrefdef.width, r_newrefdef.height, r_newrefdef.fov_x, r_newrefdef.fov_y);
		fprintf (fxd_file, "%d types", fxd_frame);
		for (t = 0; t < 256; t++)
			if (fxd_tspawn[t] || fxd_tvisit[t] || fxd_tquads[t])
				fprintf (fxd_file, " %d:%d/%d/%d", t, fxd_tspawn[t], fxd_tvisit[t], fxd_tquads[t]);
		fprintf (fxd_file, "\n");
		fflush (fxd_file);
	}
	fxd_spawns = 0;
	fxd_spawncrc = 0;
	fxd_on = 0;
	memset (fxd_tspawn, 0, sizeof (fxd_tspawn));
	memset (fxd_tvisit, 0, sizeof (fxd_tvisit));
	memset (fxd_tquads, 0, sizeof (fxd_tquads));
}

/*
=============================================================================

  Lag-trace statistics: SFX quads per type and their projected pixels

=============================================================================
*/
int				fxs_type = -1;
int				fxs_flare;
typedef struct
{
	int		frames;				// frames with at least one quad of the type
	double	quads, pixels;		// totals over the trace
	int		maxquads;			// per frame
	double	maxpixels;
	int		fq;					// this frame
	double	fp;
	int		flare;				// quads with the light-flare flag
} fxstype_t;
static fxstype_t	fxs[256];

void FXS_Reset (void)
{
	memset (fxs, 0, sizeof (fxs));
}

// clips a polygon (eye space, up to 12 points) against a plane a.p + d >= 0, Sutherland-Hodgman
static int FXS_Clip (float in[][3], int n, float out[][3], const float *a, float d)
{
	int		i, m = 0;

	for (i = 0; i < n; i++)
	{
		const float	*p = in[i], *q = in[(i + 1) % n];
		float		dp = DotProduct (a, p) + d, dq = DotProduct (a, q) + d;

		if (dp >= 0)
		{
			VectorCopy (p, out[m]);
			m++;
		}
		if ((dp >= 0) != (dq >= 0))
		{
			float	t = dp / (dp - dq);

			out[m][0] = p[0] + t * (q[0] - p[0]);
			out[m][1] = p[1] + t * (q[1] - p[1]);
			out[m][2] = p[2] + t * (q[2] - p[2]);
			m++;
		}
	}
	return m;
}

// on-screen area in pixels of a quad (world space, 4 points), clipped to the near plane and the view rectangle
double FXS_PolyPixels (const float *xyz, int stride, int nin)
{
	float	a[24][3], b[24][3];
	float	fy, fx, w = (float)r_newrefdef.width, h = (float)r_newrefdef.height;
	int		i, n;
	double	area = 0;
	static const float	nearp[3] = { 0, 0, -1 };

	if (nin > 16)
		nin = 16;
	for (i = 0; i < nin; i++)
	{
		const float	*p = (const float *)((const byte *)xyz + i * stride);
		const float	*m = r_world_matrix;

		a[i][0] = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
		a[i][1] = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
		a[i][2] = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
	}
	n = FXS_Clip (a, nin, b, nearp, -4);		// -z >= 4
	if (n < 3)
		return 0;
	fy = 1.0f / (float)tan (r_newrefdef.fov_y * M_PI / 360.0);
	fx = fy * h / w;
	for (i = 0; i < n; i++)
	{
		float	iz = -1.0f / b[i][2];

		a[i][0] = (b[i][0] * fx * iz + 1) * 0.5f * w;
		a[i][1] = (b[i][1] * fy * iz + 1) * 0.5f * h;
		a[i][2] = 0;
	}
	{
		static const float	px[3] = { 1, 0, 0 }, mx[3] = { -1, 0, 0 }, py[3] = { 0, 1, 0 }, my[3] = { 0, -1, 0 };

		n = FXS_Clip (a, n, b, px, 0);
		n = FXS_Clip (b, n, a, mx, w);
		n = FXS_Clip (a, n, b, py, 0);
		n = FXS_Clip (b, n, a, my, h);
	}
	for (i = 0; i < n; i++)
		area += (double)a[i][0] * a[(i + 1) % n][1] - (double)a[(i + 1) % n][0] * a[i][1];
	return fabs (area) * 0.5;
}

double FXS_Pixels (const float *xyz, int stride)
{
	return FXS_PolyPixels (xyz, stride, 4);
}

void FXS_Quad (int type, int flare, const float *xyz, int stride)
{
	double	px;

	if (type < 0 || type > 255)
		return;
	px = FXS_Pixels (xyz, stride);
	fxs[type].fq++;
	fxs[type].fp += px;
	if (flare)
		fxs[type].flare++;
	prof_count[PROFC_SFX_PIXELS] += (int)(px + 0.5);
	prof_count[PROFC_SFX_QUADS]++;
}

void FXS_EndFrame (void)
{
	int		i;

	for (i = 0; i < 256; i++)
	{
		fxstype_t	*t = &fxs[i];

		if (!t->fq)
			continue;
		t->frames++;
		t->quads += t->fq;
		t->pixels += t->fp;
		if (t->fq > t->maxquads)
			t->maxquads = t->fq;
		if (t->fp > t->maxpixels)
			t->maxpixels = t->fp;
		t->fq = 0;
		t->fp = 0;
	}
}

void FXS_Write (const char *path)
{
	FILE	*f = fopen (path, "w");
	int		i;

	if (!f)
		return;
	fprintf (f, "type,image,frames,quads,max_quads_per_frame,pixels,max_pixels_per_frame,flare_quads\n");
	for (i = 0; i < 256; i++)
		if (fxs[i].frames)
			fprintf (f, "%d,%s,%d,%.0f,%d,%.0f,%.0f,%d\n", i, spr_images[i] ? spr_images[i]->name : "-",
				fxs[i].frames, fxs[i].quads, fxs[i].maxquads, fxs[i].pixels, fxs[i].maxpixels, fxs[i].flare);
	fclose (f);
}

/*
=============================================================================

  The batcher (S1): every effect path emits through it

=============================================================================
*/

/*
 * The paths keep their CPU loops and statement order; the GL state they used to set directly is set on a logical state (fx_want), and
 * vertices are collected with the state they were emitted under (fx_key). A primitive whose key, primitive kind or vertex format differs
 * from what is collected flushes it first; the flush applies the key's state to GL (only what differs from what the batcher last applied,
 * and only the fields the path set: everything else is inherited from whatever GL has, as before) and draws. FX_End flushes and applies
 * the whole logical state, so the GL state a path leaves behind is the one it left behind before. Order is never changed.
 */
#define FX_MAXVERTS		65536				// a multiple of 4
#define FX_VERTBYTES	36

typedef struct
{
	int		set;					// FXF_* fields the path has set (others are inherited)
	int		tex;					// texnum
	byte	tex2d, blend, cull, atest, dmask, pad[3];
	int		bsrc, bdst;
	double	dmin, dmax;			// glDepthRange takes doubles (the 1999 expression gldepthmin + 0.3 * (...) is one)
	int		env, shade;
	int		afunc;
	float	aref;
	int		prog;					// S6: 0 fixed function, 1 the fx PROPS program (textured), 2 untextured
	float	tint[4];				// S6: the program's colour multiplier (colour / 255 x intensity; alpha 1)
	int		fog;					// S6: FXG_AUTO the engine's fog, FXG_OFF no fog, FXG_FADE fog towards black
	float	soft;					// S8: the soft distance (0 = hard)
} fxstate_t;

#define FXF_TEX		0x0001
#define FXF_TEX2D	0x0002
#define FXF_BLEND	0x0004
#define FXF_BFUNC	0x0008
#define FXF_DRANGE	0x0010
#define FXF_CULL	0x0020
#define FXF_ATEST	0x0040
#define FXF_DMASK	0x0080
#define FXF_ENV		0x0100
#define FXF_SHADE	0x0200
#define FXF_AFUNC	0x0400
#define FXF_PROG	0x0800
#define FXF_FOG		0x1000

/*
 * S6: the fx program. Only a draw whose effect has a colour channel above 255 or an intensity other than 1 uses it; an
 * unmodified install never builds it. Vertex and texture as the fixed-function path (texenv MODULATE), the colour multiplied by u_tint,
 * fog by the shared snippet (GL_EXP from gl_Fog). The fog keys need no program: off disables the fixed-function fog for the draw, fade
 * sets its colour to black (the sprite fades out instead of turning fog-coloured; right for additive sprites).
 */
#define FX_STR2(x)	#x
#define FX_STR(x)	FX_STR2 (x)		// a macro's value as text, for the shader source

static const char fx_vs[] =
	"varying vec2 v_st;\n"
	"varying vec4 v_col;\n"
	"void main ()\n"
	"{\n"
	"\tvec4 eye = gl_ModelViewMatrix * gl_Vertex;\n"
	"\tgl_Position = gl_ModelViewProjectionMatrix * gl_Vertex;\n"
	"\tv_st = gl_MultiTexCoord0.st;\n"
	"\tv_col = gl_Color;\n"
	"\tfog_vertex (eye);\n"
	"}\n";
static const char fx_fs[] =
	"varying vec2 v_st;\n"
	"varying vec4 v_col;\n"
	"uniform sampler2D u_tex;\n"
	"uniform vec4 u_tint;\n"
	"#ifdef SOFT\n"
	"uniform sampler2D u_depth;\n"
	"uniform vec4 u_vp;\n"				// the copied viewport: x, y, 1 / w, 1 / h
	"uniform float u_soft;\n"
	"uniform vec3 u_depthrange;\n"		// (near * far, far, far - near)
	"float eyez (float d)\n"			// window depth (range 0..1) -> eye distance, near R_ZNEAR, far R_GetZFar()
	"{\n"
	"\treturn u_depthrange.x / (u_depthrange.y - d * u_depthrange.z);\n"
	"}\n"
	"#endif\n"
	"void main ()\n"
	"{\n"
	"\tvec4 c = v_col;\n"
	"#ifdef TEX\n"
	"\tc *= texture2D (u_tex, v_st);\n"
	"#endif\n"
	"\tc *= u_tint;\n"
	"#ifdef SOFT\n"
	"\tfloat scene = texture2D (u_depth, (gl_FragCoord.xy - u_vp.xy) * u_vp.zw).r;\n"
	"\tc.a *= clamp ((eyez (scene) - eyez (gl_FragCoord.z)) / u_soft, 0.0, 1.0);\n"
	"#endif\n"
	"\tgl_FragColor = fog_apply (c);\n"
	"}\n";
static glprog_t	fx_prog[4];			// [notex 0 / tex 1] + 2 * soft
static int		fx_prog_built[4], fx_prog_ok[4];
static int		fx_prog_tint[4], fx_prog_fogon[4], fx_prog_tex[4], fx_prog_depth[4], fx_prog_vp[4], fx_prog_soft[4], fx_prog_depthrange[4];

/*
 * S8: the scene depth for soft effects. Once per frame, before the first effect path draws, when an effect of the install has `soft`:
 * glBlitFramebuffer of the view rectangle's depth from the window (multisampled or not) into a depth texture of an FBO. Needs GL 3.0 /
 * ARB_framebuffer_object; if the blit is refused (GL error), soft effects are drawn hard and the console says so once. While gl_ztrick
 * is set there is no copy and soft effects are drawn hard: eyez expects the depth range 0..1, which R_Clear then halves and reverses.
 */
static void	(APIENTRY *qglGenFramebuffers) (GLsizei, GLuint *);
static void	(APIENTRY *qglBindFramebuffer) (GLenum, GLuint);
static void	(APIENTRY *qglFramebufferTexture2D) (GLenum, GLenum, GLenum, GLuint, GLint);
static GLenum (APIENTRY *qglCheckFramebufferStatus) (GLenum);
static void	(APIENTRY *qglBlitFramebuffer) (GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum);
static void	(APIENTRY *qglDeleteFramebuffers) (GLsizei, const GLuint *);
static int		fx_soft_state;			// 0 not tried, 1 ready, -1 not available
static GLuint	fx_soft_fbo, fx_soft_tex;
static int		fx_soft_w, fx_soft_h;
static int		fx_soft_frame = -1;		// r_framecount of the last copy
static int		fx_soft_valid;			// this frame's copy is usable
static int		fx_soft_ztrick_said;
static float	fx_soft_vp[4];

#define FXGL_READ_FRAMEBUFFER	0x8CA8
#define FXGL_DRAW_FRAMEBUFFER	0x8CA9
#define FXGL_FRAMEBUFFER		0x8D40
#define FXGL_DEPTH_ATTACHMENT	0x8D00
#define FXGL_DEPTH_STENCIL		0x84F9
#define FXGL_UNSIGNED_INT_24_8	0x84FA
#define FXGL_DEPTH24_STENCIL8	0x88F0
#define FXGL_FRAMEBUFFER_COMPLETE	0x8CD5

static void FX_SoftInit (void)
{
	fx_soft_state = -1;
	qglGenFramebuffers = NULL;
	if (GLC_Version (3, 0) || GLC_Extension ("GL_ARB_framebuffer_object"))
	{
		*(void **)&qglGenFramebuffers = QGL_GetProcAddress ("glGenFramebuffers");
		*(void **)&qglBindFramebuffer = QGL_GetProcAddress ("glBindFramebuffer");
		*(void **)&qglFramebufferTexture2D = QGL_GetProcAddress ("glFramebufferTexture2D");
		*(void **)&qglCheckFramebufferStatus = QGL_GetProcAddress ("glCheckFramebufferStatus");
		*(void **)&qglBlitFramebuffer = QGL_GetProcAddress ("glBlitFramebuffer");
		*(void **)&qglDeleteFramebuffers = QGL_GetProcAddress ("glDeleteFramebuffers");
	}
	if (!qglGenFramebuffers || !qglBindFramebuffer || !qglFramebufferTexture2D || !qglCheckFramebufferStatus || !qglBlitFramebuffer
		|| !qglDeleteFramebuffers || !GLC_OkForGpuPath ())
	{
		ri.Con_Printf (PRINT_ALL, "soft effects: no framebuffer objects (GL 3.0 / ARB_framebuffer_object): drawn hard\n");
		return;
	}
	qglGenFramebuffers (1, &fx_soft_fbo);
	qglGenTextures (1, &fx_soft_tex);
	fx_soft_state = 1;
}

// the view rectangle's depth into the texture (SPR_DrawAll, before its first draw); once per frame
void FX_SoftCopy (void)
{
	int		x, y, w, h, err, check;

	if (fx_soft_frame == r_framecount)
		return;
	fx_soft_frame = r_framecount;
	fx_soft_valid = 0;
	if (gl_ztrick->value)
	{
		if (!fx_soft_ztrick_said)
			ri.Con_Printf (PRINT_ALL, "soft effects: drawn hard while gl_ztrick is set\n");
		fx_soft_ztrick_said = 1;
		return;
	}
	if (!fx_soft_state)
		FX_SoftInit ();
	if (fx_soft_state < 0)
		return;
	x = GL_VR_EyeActive () ? 0 : r_newrefdef.x;
	w = r_newrefdef.width;
	h = r_newrefdef.height;
	y = GL_VR_EyeActive () ? 0 : (vid.height - r_newrefdef.y - h);
	if (w <= 0 || h <= 0)
		return;
	PROF_BEGIN (PROF_FXDEPTH);
	check = w != fx_soft_w || h != fx_soft_h;		// GL errors are read only when the texture is made (a glGetError syncs the driver)
	if (check)
		while (qglGetError () != GL_NO_ERROR)
			;
	if (check)
	{
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		qglBindTexture (GL_TEXTURE_2D, fx_soft_tex);
		qglTexImage2D (GL_TEXTURE_2D, 0, FXGL_DEPTH24_STENCIL8, w, h, 0, FXGL_DEPTH_STENCIL, FXGL_UNSIGNED_INT_24_8, NULL);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
		qglBindTexture (GL_TEXTURE_2D, gl_state.currenttextures[0]);
		qglBindFramebuffer (FXGL_FRAMEBUFFER, fx_soft_fbo);
		qglFramebufferTexture2D (FXGL_FRAMEBUFFER, FXGL_DEPTH_ATTACHMENT, GL_TEXTURE_2D, fx_soft_tex, 0);
		qglDrawBuffer (GL_NONE);
		qglReadBuffer (GL_NONE);
		if (qglCheckFramebufferStatus (FXGL_FRAMEBUFFER) != FXGL_FRAMEBUFFER_COMPLETE)
		{
			qglBindFramebuffer (FXGL_FRAMEBUFFER, POST_SceneFramebuffer ());
			ri.Con_Printf (PRINT_ALL, "soft effects: the depth framebuffer is incomplete: drawn hard\n");
			fx_soft_state = -1;
			PROF_END (PROF_FXDEPTH);
			return;
		}
		qglBindFramebuffer (FXGL_FRAMEBUFFER, POST_SceneFramebuffer ());
		fx_soft_w = w;
		fx_soft_h = h;
	}
	// the view may be drawn into the post pipeline's offscreen frame (POST_SceneFramebuffer); its depth is read there and it is bound back
	qglBindFramebuffer (FXGL_READ_FRAMEBUFFER, POST_SceneFramebuffer ());
	qglBindFramebuffer (FXGL_DRAW_FRAMEBUFFER, fx_soft_fbo);
	qglBlitFramebuffer (x, y, x + w, y + h, 0, 0, w, h, GL_DEPTH_BUFFER_BIT, GL_NEAREST);
	qglBindFramebuffer (FXGL_FRAMEBUFFER, POST_SceneFramebuffer ());
	if (!POST_SceneFramebuffer ())
	{
		qglDrawBuffer (GL_BACK);
		qglReadBuffer (GL_BACK);
	}
	err = check ? qglGetError () : GL_NO_ERROR;
	PROF_END (PROF_FXDEPTH);
	if (err != GL_NO_ERROR)
	{
		ri.Con_Printf (PRINT_ALL, "soft effects: the depth copy failed (GL error 0x%x; multisampled window?): drawn hard\n", err);
		fx_soft_state = -1;
		return;
	}
	fx_soft_vp[0] = (float)x;
	fx_soft_vp[1] = (float)y;
	fx_soft_vp[2] = 1.0f / w;
	fx_soft_vp[3] = 1.0f / h;
	fx_soft_valid = 1;
}
static int		fx_fog_saved, fx_fog_was_on;	// the engine's fog state, read once in a path that changes it
static float	fx_fog_color[4];

static glprog_t *FX_Program (int v)
{
	char	vs[2048], fs[2048];

	if (!fx_prog_built[v])
	{
		static const char	*names[4] = { "fx PROPS NOTEX", "fx PROPS", "fx PROPS NOTEX SOFT", "fx PROPS SOFT" };
		static const char	*defs[4] = { "", "#define TEX\n", "#define SOFT\n", "#define TEX\n#define SOFT\n" };

		fx_prog_built[v] = 1;
		Com_sprintf (vs, sizeof (vs), "%s%s", glp_snip_fog_vs, fx_vs);
		Com_sprintf (fs, sizeof (fs), "%s%s", glp_snip_fog_fs, fx_fs);
		fx_prog_ok[v] = GLP_Build (&fx_prog[v], names[v], vs, fs, defs[v], NULL, 0);
		if (fx_prog_ok[v])
		{
			fx_prog_tint[v] = GLP_Uniform (&fx_prog[v], "u_tint");
			fx_prog_fogon[v] = GLP_Uniform (&fx_prog[v], "u_fogon");
			fx_prog_tex[v] = GLP_Uniform (&fx_prog[v], "u_tex");
			fx_prog_depth[v] = GLP_Uniform (&fx_prog[v], "u_depth");
			fx_prog_vp[v] = GLP_Uniform (&fx_prog[v], "u_vp");
			fx_prog_soft[v] = GLP_Uniform (&fx_prog[v], "u_soft");
			fx_prog_depthrange[v] = GLP_Uniform (&fx_prog[v], "u_depthrange");
			GLP_Set1i (&fx_prog[v], fx_prog_tex[v], 0);
			GLP_Set1i (&fx_prog[v], fx_prog_depth[v], 1);
			ri.Con_Printf (PRINT_ALL, "fx: program %s built (an effect's .props asks for it)\n", names[v]);
		}
	}
	return fx_prog_ok[v] ? &fx_prog[v] : NULL;
}

static void FX_ApplyFog (int fog)
{
	static const float	black[4] = { 0, 0, 0, 1 };

	if (!fx_fog_saved)
	{
		fx_fog_was_on = GLS_FogOn ();
		memcpy (fx_fog_color, GLS_FogColor (), sizeof (fx_fog_color));
		fx_fog_saved = 1;
	}
	if (fog == FXG_OFF)
		qglDisable (GL_FOG);
	else
	{
		if (fx_fog_was_on)
			qglEnable (GL_FOG);
		qglFogfv (GL_FOG_COLOR, fog == FXG_FADE ? black : fx_fog_color);
	}
}

static fxstate_t	fx_want;		// what the path has set so far
static fxstate_t	fx_key;			// the state of the collected vertices
static fxstate_t	fx_gl;			// what the batcher last applied to GL (fields in fx_gl.set are known)
static const char	*fx_path = "?";
static int			fx_prim;		// FXP_* of the collected vertices
static int			fx_fmt;			// FXV_* of the collected vertices
static int			fx_count;		// vertices collected
static int			fx_primstart = -1;	// first vertex of the open primitive, -1 outside FX_BeginPrim .. FX_EndPrim
static byte			fx_verts[FX_MAXVERTS * FX_VERTBYTES];
static unsigned short	fx_quadidx[FX_MAXVERTS / 4 * 6];
static float		fx_st[2];
#define FX_STREAMBYTES	(4 << 20)
static int			fx_vbo_head;		// next free byte of the vertex ring
static glbuf_t		fx_vbo, fx_ibo;	// S2: stream vertex buffer, static quad index buffer (made on first use, freed at shutdown)
static float		fx_rgba[4] = { 1, 1, 1, 1 };
static byte			fx_rgbab[4] = { 255, 255, 255, 255 };
static int			fx_colorset;	// 0: the path has given no colour, 1: float, 2: bytes (the last one given)

void FX_BatchInit (void)
{
	int		i;

	for (i = 0; i < FX_MAXVERTS / 4; i++)
	{
		fx_quadidx[i*6+0] = i*4+0;
		fx_quadidx[i*6+1] = i*4+1;
		fx_quadidx[i*6+2] = i*4+2;
		fx_quadidx[i*6+3] = i*4+0;
		fx_quadidx[i*6+4] = i*4+2;
		fx_quadidx[i*6+5] = i*4+3;
	}
}

static int FX_VertSize (int fmt)
{
	return fmt == FXV_B ? 24 : 36;
}

static GLenum FX_GLPrim (int prim)
{
	switch (prim)
	{
	case FXP_TRIS:		return GL_TRIANGLES;
	case FXP_QUADS:		return GL_QUADS;
	case FXP_STRIP:		return GL_TRIANGLE_STRIP;
	default:			return GL_QUADS;		// FXP_QUADIDX: quads drawn as indexed triangles (0,1,2) (0,2,3)
	}
}

static void FX_Toggle (GLenum cap, int on)
{
	if (on)
		qglEnable (cap);
	else
		qglDisable (cap);
}

// applies the fields of s that differ from what was last applied (all = 1: every field s has set)
static void FX_Apply (const fxstate_t *s, int all)
{
	int		set = s->set, known = all ? 0 : fx_gl.set;

#define FX_NEEDS(bit, cond)	((set & (bit)) && (!(known & (bit)) || (cond)))
	if (FX_NEEDS (FXF_TEX, fx_gl.tex != s->tex))
		GL_Bind (s->tex);
	if (FX_NEEDS (FXF_TEX2D, fx_gl.tex2d != s->tex2d))
		FX_Toggle (GL_TEXTURE_2D, s->tex2d);
	if (FX_NEEDS (FXF_BLEND, fx_gl.blend != s->blend))
		FX_Toggle (GL_BLEND, s->blend);
	if (FX_NEEDS (FXF_BFUNC, fx_gl.bsrc != s->bsrc || fx_gl.bdst != s->bdst))
		qglBlendFunc (s->bsrc, s->bdst);
	if (FX_NEEDS (FXF_DRANGE, fx_gl.dmin != s->dmin || fx_gl.dmax != s->dmax))
		qglDepthRange (s->dmin, s->dmax);
	if (FX_NEEDS (FXF_CULL, fx_gl.cull != s->cull))
		FX_Toggle (GL_CULL_FACE, s->cull);
	if (FX_NEEDS (FXF_ATEST, fx_gl.atest != s->atest))
		FX_Toggle (GL_ALPHA_TEST, s->atest);
	if (FX_NEEDS (FXF_AFUNC, fx_gl.afunc != s->afunc || fx_gl.aref != s->aref))
		qglAlphaFunc (s->afunc, s->aref);
	if (FX_NEEDS (FXF_DMASK, fx_gl.dmask != s->dmask))
		qglDepthMask (s->dmask);
	if (FX_NEEDS (FXF_ENV, fx_gl.env != s->env))
		GL_TexEnv (s->env);
	if (FX_NEEDS (FXF_SHADE, fx_gl.shade != s->shade))
		qglShadeModel (s->shade);
	if (FX_NEEDS (FXF_FOG, fx_gl.fog != s->fog))
		FX_ApplyFog (s->fog);
	if ((set & FXF_PROG) && (!(known & FXF_PROG) || fx_gl.prog != s->prog || memcmp (fx_gl.tint, s->tint, sizeof (s->tint)) || fx_gl.soft != s->soft))
	{
		int			v = s->prog ? s->prog - 1 : 0;		// [notex 0 / tex 1] + 2 * soft
		glprog_t	*p = s->prog ? FX_Program (v) : NULL;

		GLP_Use (p);
		if (p)
		{
			GLP_Set4fv (p, fx_prog_tint[v], s->tint);
			GLP_Set1f (p, fx_prog_fogon[v], GLS_FogOn () ? 1.0f : 0.0f);
			if (v >= 2)
			{
				float	zf = R_GetZFar ();
				float	zn = (float)R_ZNEAR;
				float	dr[3];

				dr[0] = zn * zf;
				dr[1] = zf;
				dr[2] = zf - zn;
				GLP_Set4fv (p, fx_prog_vp[v], fx_soft_vp);
				GLP_Set1f (p, fx_prog_soft[v], s->soft);
				GLP_Set3fv (p, fx_prog_depthrange[v], dr);
				GL_MBind (GL_TEXTURE1_SGIS, fx_soft_tex);
				GL_SelectTexture (GL_TEXTURE0_SGIS);
			}
		}
	}
#undef FX_NEEDS
	// what is applied now: the fields s set take its values, the others keep what was known
	{
		fxstate_t	n = fx_gl;

		if (all)
			n.set = 0;
		if (set & FXF_TEX)		n.tex = s->tex;
		if (set & FXF_TEX2D)	n.tex2d = s->tex2d;
		if (set & FXF_BLEND)	n.blend = s->blend;
		if (set & FXF_BFUNC)	{ n.bsrc = s->bsrc; n.bdst = s->bdst; }
		if (set & FXF_DRANGE)	{ n.dmin = s->dmin; n.dmax = s->dmax; }
		if (set & FXF_CULL)		n.cull = s->cull;
		if (set & FXF_ATEST)	n.atest = s->atest;
		if (set & FXF_AFUNC)	{ n.afunc = s->afunc; n.aref = s->aref; }
		if (set & FXF_DMASK)	n.dmask = s->dmask;
		if (set & FXF_ENV)		n.env = s->env;
		if (set & FXF_SHADE)	n.shade = s->shade;
		if (set & FXF_PROG)		{ n.prog = s->prog; memcpy (n.tint, s->tint, sizeof (n.tint)); n.soft = s->soft; }
		if (set & FXF_FOG)		n.fog = s->fog;
		n.set |= set;
		fx_gl = n;
	}
}

/*
 * S3, the zero-alpha kill: a fragment with alpha 0 writes Cs * 0 + Cd * 1 = Cd under (SRC_ALPHA, ONE_MINUS_SRC_ALPHA) and
 * Cs * 0 + Cd = Cd under (SRC_ALPHA, ONE); with depth writes off it changes nothing, so the alpha test GL_GREATER 0 may discard it before
 * the blend. Only for a draw whose path has set all of it explicitly: blending on with one of those two functions, depth writes off and
 * the alpha test off (a path that inherits any of these is left alone). Fog changes rgb only. Afterwards the engine's alpha function
 * (GL_GREATER 0.666, the invariant every other user restores) is put back.
 */
static int		fx_akill_used;

static int FX_KillOk (const fxstate_t *s)
{
	return (s->set & FXF_BLEND) && s->blend && (s->set & FXF_BFUNC) && s->bsrc == GL_SRC_ALPHA
		&& (s->bdst == GL_ONE || s->bdst == GL_ONE_MINUS_SRC_ALPHA) && (s->set & FXF_DMASK) && !s->dmask
		&& (s->set & FXF_ATEST) && !s->atest && !(s->set & FXF_AFUNC);
}

// the current colour after the draws: immediate mode leaves the last one given (a colour array leaves it undefined)
static void FX_ApplyColor (void)
{
	if (fx_colorset == 1)
		qglColor4fv (fx_rgba);
	else if (fx_colorset == 2)
		qglColor4ubv (fx_rgbab);
}

void FX_Flush (void)
{
	int			vs, vbo = 0;
	const void	*xyz, *st, *rgba;

	if (!fx_count)
		return;
	vs = FX_VertSize (fx_fmt);
	if (FX_KillOk (&fx_key))
	{
		fxstate_t	k = fx_key;

		k.atest = 1;
		k.afunc = GL_GREATER;
		k.aref = 0;
		k.set |= FXF_AFUNC;
		FX_Apply (&k, 0);
		fx_akill_used = 1;
	}
	else
		FX_Apply (&fx_key, 0);
	if (fxd_on)
		FXD_Draw (fx_path, FX_GLPrim (fx_prim), fx_count, fx_verts, fx_count * vs);
	// S2: the vertices go through one stream buffer, the quad indices are a static buffer (same bytes, same draws as client arrays)
	if (!fx_vbo.id && GLC_OkForGpuPath () && glcaps.map_buffer_range)
	{
		GLB_CreateStream (&fx_vbo, GLC_ARRAY_BUFFER, FX_STREAMBYTES);
		GLB_CreateStatic (&fx_ibo, GLC_ELEMENT_ARRAY_BUFFER, fx_quadidx, sizeof (fx_quadidx));
	}
	xyz = fx_verts;
	st = fx_verts + 12;
	rgba = fx_verts + 20;
	if (fx_vbo.id && fx_ibo.id)
	{
		// the upload: an unsynchronized mapped range of the ring (each draw's range is new since the last orphan, so the driver
		// need not wait); at the end of the ring the store is orphaned. glBufferSubData into a buffer the GPU still reads made the
		// driver wait for it on every draw (poison -62 % in the first S2 build).
		int		bytes = fx_count * vs, off = (fx_vbo_head + 63) & ~63;
		byte	*dst;

		GLV_BindBuffer (GLC_ARRAY_BUFFER, fx_vbo.id);
		if (off + bytes > FX_STREAMBYTES)
		{
			qglBufferData (GLC_ARRAY_BUFFER, FX_STREAMBYTES, NULL, GLC_STREAM_DRAW);
			off = 0;
		}
		dst = (byte *)qglMapBufferRange (GLC_ARRAY_BUFFER, off, bytes, GLC_MAP_WRITE_BIT | GLC_MAP_INVALIDATE_RANGE_BIT | GLC_MAP_UNSYNCHRONIZED_BIT);
		if (dst)
		{
			memcpy (dst, fx_verts, bytes);
			if (qglUnmapBuffer (GLC_ARRAY_BUFFER))
			{
				fx_vbo_head = off + bytes;
				GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, fx_ibo.id);
				xyz = (const void *)(size_t)off;
				st = (const void *)(size_t)(off + 12);
				rgba = (const void *)(size_t)(off + 20);
				vbo = 1;
			}
			else
				fx_vbo_head = FX_STREAMBYTES;		// the store was lost: orphan next time
		}
		if (!vbo)
			GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
	}
	qglPushClientAttrib (GL_CLIENT_VERTEX_ARRAY_BIT);
	qglEnableClientState (GL_VERTEX_ARRAY);
	qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
	qglEnableClientState (GL_COLOR_ARRAY);
	qglDisableClientState (GL_NORMAL_ARRAY);
	qglVertexPointer (3, GL_FLOAT, vs, xyz);
	qglTexCoordPointer (2, GL_FLOAT, vs, st);
	if (fx_fmt == FXV_B)
		qglColorPointer (4, GL_UNSIGNED_BYTE, vs, rgba);
	else
		qglColorPointer (4, GL_FLOAT, vs, rgba);
	PROF_COUNT (PROFC_FX_DRAWS, 1);
	if (!strcmp (fx_path, "sfx"))
		PROF_COUNT (PROFC_BATCH_FLUSHES, 1);
	if (fx_prim == FXP_QUADIDX)
		qglDrawElements (GL_TRIANGLES, fx_count / 4 * 6, GL_UNSIGNED_SHORT, vbo ? (const void *)0 : (const void *)fx_quadidx);
	else
		qglDrawArrays (FX_GLPrim (fx_prim), 0, fx_count);
	qglPopClientAttrib ();
	if (vbo)
	{
		// legacy code after this draws from client arrays: no buffer may stay bound
		GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
		GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
	}
	FX_ApplyColor ();
	fx_count = 0;
}

void FX_Begin (const char *path)
{
	FX_Flush ();
	memset (&fx_want, 0, sizeof (fx_want));
	memset (&fx_gl, 0, sizeof (fx_gl));		// nothing known: the first flush applies every field the path sets
	fx_path = path;
	fx_colorset = 0;
}

void FX_End (void)
{
	FX_Flush ();
	FX_Apply (&fx_want, 1);
	if (fx_want.set & FXF_PROG)
		GLP_Use (NULL);
	if (fx_fog_saved)
	{
		FX_ApplyFog (FXG_AUTO);			// the engine's fog back
		fx_fog_saved = 0;
	}
	if (fx_akill_used)
	{
		if (!(fx_want.set & FXF_ATEST))
			qglDisable (GL_ALPHA_TEST);		// cannot happen (a kill needs the path's own "alpha test off"); kept for safety
		if (!(fx_want.set & FXF_AFUNC))
			qglAlphaFunc (GL_GREATER, 0.60f);
		fx_akill_used = 0;
	}
	FX_ApplyColor ();
	fx_path = "?";
}

static void FX_Set (GLenum cap, int on)
{
	switch (cap)
	{
	case GL_TEXTURE_2D:	fx_want.tex2d = (byte)on;	fx_want.set |= FXF_TEX2D;	break;
	case GL_BLEND:		fx_want.blend = (byte)on;	fx_want.set |= FXF_BLEND;	break;
	case GL_CULL_FACE:	fx_want.cull = (byte)on;	fx_want.set |= FXF_CULL;	break;
	case GL_ALPHA_TEST:	fx_want.atest = (byte)on;	fx_want.set |= FXF_ATEST;	break;
	default:			FX_Flush (); FX_Toggle (cap, on);	break;		// not tracked: applied at once, in order
	}
}

void FX_Enable (GLenum cap)		{ FX_Set (cap, 1); }
void FX_Disable (GLenum cap)	{ FX_Set (cap, 0); }

void FX_BlendFunc (GLenum src, GLenum dst)
{
	fx_want.bsrc = src;
	fx_want.bdst = dst;
	fx_want.set |= FXF_BFUNC;
}

void FX_AlphaFunc (GLenum func, float ref)
{
	fx_want.afunc = func;
	fx_want.aref = ref;
	fx_want.set |= FXF_AFUNC;
}

void FX_DepthRange (double dmin, double dmax)
{
	fx_want.dmin = dmin;
	fx_want.dmax = dmax;
	fx_want.set |= FXF_DRANGE;
}

void FX_DepthMask (int on)
{
	fx_want.dmask = (byte)on;
	fx_want.set |= FXF_DMASK;
}

void FX_TexEnv (GLenum mode)
{
	fx_want.env = mode;
	fx_want.set |= FXF_ENV;
}

void FX_ShadeModel (GLenum mode)
{
	fx_want.shade = mode;
	fx_want.set |= FXF_SHADE;
}

void FX_Bind (int texnum)
{
	fx_want.tex = texnum;
	fx_want.set |= FXF_TEX;
}

void FX_Color4f (float r, float g, float b, float a)
{
	fx_rgba[0] = r;
	fx_rgba[1] = g;
	fx_rgba[2] = b;
	fx_rgba[3] = a;
	fx_colorset = 1;
}

void FX_Color4ubv (const byte *c)
{
	*(int *)fx_rgbab = *(const int *)c;
	fx_colorset = 2;
}

void FX_TexCoord2f (float s, float t)
{
	fx_st[0] = s;
	fx_st[1] = t;
}

void FX_BeginPrim (int prim, int fmt)
{
	if (fx_count && (prim != fx_prim || fmt != fx_fmt || prim == FXP_STRIP || memcmp (&fx_key, &fx_want, sizeof (fx_key))
		|| fx_count > FX_MAXVERTS - 64))
		FX_Flush ();
	if (!fx_count)
		fx_key = fx_want;
	fx_prim = prim;
	fx_fmt = fmt;
	fx_primstart = fx_count;
}

void FX_EndPrim (void)
{
	int		n = fx_count - fx_primstart;

	// drop an incomplete primitive, as GL does
	if (fx_prim == FXP_QUADS || fx_prim == FXP_QUADIDX)
		fx_count -= n % 4;
	else if (fx_prim == FXP_TRIS)
		fx_count -= n % 3;
	if (fxd_on && fxs_type >= 0 && fx_prim == FXP_QUADIDX)
		fxd_tquads[fxs_type] += (fx_count - fx_primstart) / 4;
	if (fxs_type >= 0 && fx_prim == FXP_QUADIDX && Lag_Active ())
	{
		int		k;

		for (k = fx_primstart; k + 4 <= fx_count; k += 4)
			FXS_Quad (fxs_type, fxs_flare, (const float *)(fx_verts + k * FX_VERTBYTES), FX_VERTBYTES);
	}
	fx_primstart = -1;
}

void FX_Vertex3f (float x, float y, float z)
{
	float	*v;

	if (fx_count >= FX_MAXVERTS)
		return;		// a single primitive larger than the buffer: cannot happen with the paths here
	if (fx_fmt == FXV_B)
	{
		v = (float *)(fx_verts + fx_count * 24);
		v[0] = x; v[1] = y; v[2] = z;
		v[3] = fx_st[0]; v[4] = fx_st[1];
		*(int *)&v[5] = *(int *)fx_rgbab;
	}
	else
	{
		v = (float *)(fx_verts + fx_count * 36);
		v[0] = x; v[1] = y; v[2] = z;
		v[3] = fx_st[0]; v[4] = fx_st[1];
		v[5] = fx_rgba[0]; v[6] = fx_rgba[1]; v[7] = fx_rgba[2]; v[8] = fx_rgba[3];
	}
	fx_count++;
}

void FX_Vertex3fv (const float *v)
{
	FX_Vertex3f (v[0], v[1], v[2]);
}

/*
=============================================================================

  Effect properties: resolved at registration (SPR_Init), read by the draw

=============================================================================
*/
fx_props_t			fx_props[FXE_COUNT];
image_t				*fx_images[FXE_COUNT];	// texture = PATH, else NULL
int					fx_mask_any;			// some effect has alpha = mask
static rm_propset_t	*fx_effects;			// sprites/effects.props, parsed
static fx_props_t	fx_derived[FXE_COUNT];
int					fx_props_any;		// some effect differs from its derived defaults

static void FXD_Props (void)
{
	char	line[1024];
	int		id;

	if (!fxd_file)
		return;
	for (id = 0; id < FXE_COUNT; id++)
	{
		FX_PropsFormat (&fx_props[id], id, line, sizeof (line));
		fprintf (fxd_file, "props %s\n", line);
	}
}

void FX_ResolveEffects (void)
{
	int				id;
	char			name[32];

	fx_mask_any = 0;
	if (fx_effects)
		free (fx_effects);
	fx_effects = FX_PropsLoad ("sprites/effects.props", RMP_FILE_EFFECTS);

	fx_props_any = 0;
	for (id = 0; id < FXE_COUNT; id++)
	{
		fx_props_t	*p = &fx_props[id];
		const char	*image = NULL;

		if (id < 256 && spr_images[id] && spr_images[id] != r_notexture)
			image = spr_images[id]->name;
		else if ((id >= FXE_PARTICLE && id <= FXE_PARTICLE52) || id == FXE_WEATHER)
			image = r_particletexture ? r_particletexture->name : NULL;
		FX_PropsDefaults (p);
		FX_PropsDerive (p, id, image, id >= FXE_PARTICLE50 && id <= FXE_PARTICLE52 ? part_fire_ramps[id - FXE_PARTICLE50] : NULL);
		fx_derived[id] = *p;
		// layer 4: the image's own .props (sprites/fire.props beside fire.tga); layer 5: sprites/effects.props
		if (id < 256 && spr_images[id] && spr_images[id]->props)
			FX_PropsApply (p, id, (const rm_propset_t *)spr_images[id]->props, 4, rmp_report, spr_images[id]->name);
		if (fx_effects)
			FX_PropsApply (p, id, fx_effects, 5, rmp_report, "sprites/effects.props");
		FX_PropsDiffers (p, &fx_derived[id]);
		fx_props_any |= p->differs;
		if ((p->differs & FXD_ALPHA) && p->alpha == FXA_MASK)
			fx_mask_any = 1;
	}
	// texture = PATH: the image is registered now; the type's sprites spawned from here on use it
	for (id = 0; id < FXE_COUNT; id++)
	{
		fx_props_t	*p = &fx_props[id];
		image_t		*im;

		fx_images[id] = NULL;
		if (!(p->differs & FXD_TEXTURE))
			continue;
		im = GL_FindImage (p->texture, it_skin);
		if (!im)
		{
			ri.Con_Printf (PRINT_ALL, "effect %s: texture %s not found (the original stays)\n", FX_EffectName (id, name, sizeof (name)), p->texture);
			continue;
		}
		fx_images[id] = im;
		if (id < 256)
			spr_images[id] = im;
	}
	if ((fx_props_any & (FXD_INTENSITY | FXD_COLOR_HI | FXD_SOFT)) && GLC_OkForGpuPath ())
	{
		// the programs an effect asks for, built (and reported) at load rather than at its first draw
		FX_Program (0);
		FX_Program (1);
		if (fx_props_any & FXD_SOFT)
		{
			FX_Program (2);
			FX_Program (3);
		}
	}
	if (fx_props_any)
	{
		int		n = 0;

		for (id = 0; id < FXE_COUNT; id++)
			n += fx_props[id].differs != 0;
		if (n > 12)
			ri.Con_Printf (PRINT_ALL, "effects: %i effects differ from their defaults (.props; r_fxdigest lists them)\n", n);
		else
			for (id = 0; id < FXE_COUNT; id++)
				if (fx_props[id].differs)
					ri.Con_Printf (PRINT_ALL, "effect %s: %i .props line(s) apply (differs %x)\n", FX_EffectName (id, name, sizeof (name)), fx_props[id].lines, fx_props[id].differs);
	}
	FXD_Props ();
}

/*
 * The property hooks of the paths. Each is a no-op unless an effect's .props changed that value; the callers test the
 * effect's differs bits first, so an unmodified install runs the 1999 lines.
 */
// rgb *= color / 255 (up to 255: above that the PROPS program scales, S6); alpha *= the blend factor
void FX_PropsRGBA (const fx_props_t *fp, float *c)
{
	if ((fp->differs & FXD_COLOR) && !(fp->differs & FXD_COLOR_HI))
	{
		c[0] *= fp->color[0] * (1.0f / 255.0f);
		c[1] *= fp->color[1] * (1.0f / 255.0f);
		c[2] *= fp->color[2] * (1.0f / 255.0f);
	}
	if ((fp->differs & FXD_ALPHA) && fp->alpha == FXA_BLEND)
		c[3] *= fp->alpha_value;
}

void FX_PropsRGBAb (const fx_props_t *fp, byte *c)
{
	int		k;

	if ((fp->differs & FXD_COLOR) && !(fp->differs & FXD_COLOR_HI))
		for (k = 0; k < 3; k++)
			c[k] = (byte)(c[k] * fp->color[k] * (1.0f / 255.0f) + 0.5f);
	if ((fp->differs & FXD_ALPHA) && fp->alpha == FXA_BLEND)
		c[3] = (byte)(c[3] * fp->alpha_value + 0.5f);
}

// the current colour (the last FX_Color4f / FX_Color4ubv)
void FX_PropsCurrent (const fx_props_t *fp)
{
	if (fx_colorset == 1)
		FX_PropsRGBA (fp, fx_rgba);
	else if (fx_colorset == 2)
		FX_PropsRGBAb (fp, fx_rgbab);
}

// blend: an explicit value sets its function; auto gives the caller's function (fallbackSrc 0: leave the state as it is)
void FX_BlendFromProps (const fx_props_t *props, GLenum fallbackSrc, GLenum fallbackDst)
{
	if (props->differs & FXD_BLEND)
	{
		switch (props->blend)
		{
		case FXB_ADD:
			FX_BlendFunc (GL_SRC_ALPHA, GL_ONE);
			break;
		case FXB_MODULATE:
			FX_BlendFunc (GL_ZERO, GL_SRC_COLOR);
			break;
		default:
			FX_BlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
			break;
		}
	}
	else if (fallbackSrc)
		FX_BlendFunc (fallbackSrc, fallbackDst);
}

// alpha = mask C: the alpha test GL_GREATER C for this effect's draws; another effect after it: off again, the engine's function back
void FX_PropsMask (const fx_props_t *fp)
{
	if ((fp->differs & FXD_ALPHA) && fp->alpha == FXA_MASK)
	{
		FX_Enable (GL_ALPHA_TEST);
		FX_AlphaFunc (GL_GREATER, fp->alpha_value);
	}
	else
	{
		FX_Disable (GL_ALPHA_TEST);
		FX_AlphaFunc (GL_GREATER, 0.60f);
	}
}

// S6: intensity / a colour above 255 (the fx program) and fog = off | fade, for the effect's draws that follow. Only touches the key when
// some effect of the install uses one of these keys (fx_props_any), so the default keys stay what they were.
void FX_PropsShade (const fx_props_t *fp)
{
	if (fx_props_any & (FXD_INTENSITY | FXD_COLOR_HI | FXD_SOFT))
	{
		// soft (S8): only with this frame's depth copy, and not for depth-hacked draws (their depth is in another range)
		int		soft = fp && (fp->differs & FXD_SOFT) && fx_soft_valid && !((fx_want.set & FXF_DRANGE) && fx_want.dmax != gldepthmax);

		if (fp && ((fp->differs & (FXD_INTENSITY | FXD_COLOR_HI)) || soft))
		{
			float	k = fp->intensity;

			fx_want.prog = 1 + (((fx_want.set & FXF_TEX2D) && !fx_want.tex2d) ? 0 : 1) + (soft ? 2 : 0);
			fx_want.tint[0] = (fp->differs & FXD_COLOR_HI) ? fp->color[0] * (1.0f / 255.0f) * k : k;
			fx_want.tint[1] = (fp->differs & FXD_COLOR_HI) ? fp->color[1] * (1.0f / 255.0f) * k : k;
			fx_want.tint[2] = (fp->differs & FXD_COLOR_HI) ? fp->color[2] * (1.0f / 255.0f) * k : k;
			fx_want.tint[3] = 1;
			fx_want.soft = soft ? fp->soft : 0;
		}
		else
		{
			fx_want.prog = 0;
			fx_want.tint[0] = fx_want.tint[1] = fx_want.tint[2] = fx_want.tint[3] = 0;
			fx_want.soft = 0;
		}
		fx_want.set |= FXF_PROG;
	}
	if (fx_props_any & FXD_FOG)
	{
		fx_want.fog = fp && (fp->differs & FXD_FOG) ? fp->fog : FXG_AUTO;
		fx_want.set |= FXF_FOG;
	}
}

// the blend function in force (for a path that inherits it, when an effect of it has an explicit blend): read once per path
void FX_InheritedBlend (GLenum *src, GLenum *dst)
{
	GLS_BlendFunc (src, dst);
}

/*
=============================================================================

  Init / shutdown

=============================================================================
*/
void FX_Init (void)
{
	FX_CrcInit ();
	r_fxdigest = ri.Cvar_Get ("r_fxdigest", "", 0);
	r_fxdigest_range = ri.Cvar_Get ("r_fxdigest_range", "", 0);
	FXT_Init ();
	FX_BatchInit ();
}

void FX_Shutdown (void)
{
	FXD_Close ();
	// GLP_FreeAll (GLC_Shutdown) deletes the programs; here they are only forgotten
	memset (fx_prog_built, 0, sizeof (fx_prog_built));
	memset (fx_prog_ok, 0, sizeof (fx_prog_ok));
	if (fx_soft_state > 0)
	{
		qglDeleteFramebuffers (1, &fx_soft_fbo);
		qglDeleteTextures (1, &fx_soft_tex);
	}
	fx_soft_state = 0;
	fx_soft_w = fx_soft_h = 0;
	fx_soft_frame = -1;
	FXT_Shutdown ();
	GLB_Free (&fx_vbo);
	GLB_Free (&fx_ibo);
	fx_vbo_head = 0;
}
