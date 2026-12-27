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

// draw.c

#include "gl_local.h"
#include "gl_core.h"
#include "gl_glstate.h"
#include "gl_vr.h"
#include "gl_kpx_logo_data.h"
#include "gl_bot_icon_data.h"
#include "gl_kpx_autobal_data.h"
#include "gl_imgdec.h"
#include "gl_kpx_ui_data.h"

// fonts
image_t		*draw_chars;		// pics/conchars.tga: console text
image_t		*font_alt;		// pics/conchars2.tga: capitals only (Draw_AltChar)
image_t		*font_note;		// pics/conchars3.tga: notes (Draw_NoteChar)
image_t		*font_score;		// pics/conchars_high_11x11.tga: scoreboard (Draw_ScoreChar)
static qboolean	draw_chars_smooth;
static qboolean	draw_chars_high;

extern cvar_t	*r_hires;
static cvar_t	*r_hires_font;
static cvar_t	*r_2dbatch;

// blended drawing state, defined below
static void Draw_BeginFade (float opacity);
static void Draw_EndFade (void);

/*
===============================================================================
Dynamic 2D quad/glyph batcher (coalesces consecutive 2D draws sharing state
into a single streaming VBO + static IBO draw call, auto-flushing cleanly on
state change or any external GL barrier via gl_glstate.c / glw_imp.c).
===============================================================================
*/
#define DRAW2D_MAX_QUADS	2048
#define DRAW2D_VBO_BYTES	(2 << 20)

typedef struct
{
	float	x, y;
	float	u, v;
	float	r, g, b, a;
} draw2d_vert_t;

typedef struct
{
	int		texnum;
	byte	textured;
	byte	blend;
	byte	alpha_test;
	byte	use_color;
	byte	smooth_shade;
	GLenum	texenv;
} draw2d_state_t;

static draw2d_vert_t	draw2d_verts[DRAW2D_MAX_QUADS * 4];
static unsigned short	draw2d_cpu_idx[DRAW2D_MAX_QUADS * 6];
static int				draw2d_idx_init;
static int				draw2d_count;
static draw2d_state_t	draw2d_state;
static glbuf_t			draw2d_vbo;
static glbuf_t			draw2d_ibo;

static void Draw_Ensure2DBuffers (void)
{
	if (!draw2d_idx_init)
	{
		int q;
		for (q = 0; q < DRAW2D_MAX_QUADS; q++)
		{
			unsigned short v = (unsigned short)(q * 4);
			draw2d_cpu_idx[q * 6 + 0] = (unsigned short)(v + 0);
			draw2d_cpu_idx[q * 6 + 1] = (unsigned short)(v + 1);
			draw2d_cpu_idx[q * 6 + 2] = (unsigned short)(v + 2);
			draw2d_cpu_idx[q * 6 + 3] = (unsigned short)(v + 0);
			draw2d_cpu_idx[q * 6 + 4] = (unsigned short)(v + 2);
			draw2d_cpu_idx[q * 6 + 5] = (unsigned short)(v + 3);
		}
		draw2d_idx_init = 1;
	}
	if (glcaps.entry_points && glcaps.map_buffer_range)
	{
		if (!draw2d_ibo.id)
			GLB_CreateStatic (&draw2d_ibo, GLC_ELEMENT_ARRAY_BUFFER, draw2d_cpu_idx, (int)sizeof (draw2d_cpu_idx));
		if (!draw2d_vbo.id)
			GLB_CreateStream (&draw2d_vbo, GLC_ARRAY_BUFFER, DRAW2D_VBO_BYTES);
	}
}

static void Draw_Flush2D_Internal (int external_barrier)
{
	int				n;
	draw2d_state_t	st;
	int				saved_tmu = 0, saved_tex0 = -1, saved_tex2d = 1, saved_blend = 0, saved_atest = 0;
	GLenum			saved_texenv = GL_REPLACE, saved_shade = GL_FLAT, saved_bsrc = GL_SRC_ALPHA, saved_bdst = GL_ONE_MINUS_SRC_ALPHA;
	int				used_vbo = 0;

	if (draw2d_count <= 0)
		return;

	n = draw2d_count;
	st = draw2d_state;
	draw2d_count = 0;

	Draw_Ensure2DBuffers ();

	if (external_barrier)
	{
		saved_tmu = gl_state.currenttmu;
		saved_tex0 = gl_state.currenttextures[0];
		saved_tex2d = GLS_Tex2DOn ();
		saved_blend = GLS_BlendOn ();
		saved_atest = GLS_AlphaTestOn ();
		saved_texenv = GLS_TexEnvMode ();
		saved_shade = GLS_ShadeModel ();
		GLS_BlendFunc (&saved_bsrc, &saved_bdst);
		if (saved_tmu != 0 && qglSelectTextureSGIS)
			qglSelectTextureSGIS (GL_TEXTURE0_SGIS);
	}

	if (st.textured)
	{
		if (external_barrier)
		{
			if (!saved_tex2d)
				qglEnable (GL_TEXTURE_2D);
			qglBindTexture (GL_TEXTURE_2D, (GLuint)st.texnum);
			qglTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLfloat)st.texenv);
		}
		else
		{
			GL_Bind (st.texnum);
			GL_TexEnv (st.texenv);
		}
	}
	else
	{
		qglDisable (GL_TEXTURE_2D);
	}

	if (st.blend)
	{
		qglEnable (GL_BLEND);
		qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	}
	else if (external_barrier && saved_blend)
	{
		qglDisable (GL_BLEND);
	}

	if (st.alpha_test)
	{
		qglEnable (GL_ALPHA_TEST);
	}
	else if (external_barrier && saved_atest)
	{
		qglDisable (GL_ALPHA_TEST);
	}

	if (st.smooth_shade)
	{
		qglShadeModel (GL_SMOOTH);
	}
	else if (external_barrier && saved_shade != GL_FLAT)
	{
		qglShadeModel (GL_FLAT);
	}

	if (glcaps.entry_points && glcaps.map_buffer_range && draw2d_vbo.id && draw2d_ibo.id)
	{
		int		bytes = n * 4 * (int)sizeof (draw2d_vert_t);
		int		off = 0;
		void	*dst = GLB_StreamAlloc (&draw2d_vbo, bytes, 16, &off);

		if (dst)
		{
			memcpy (dst, draw2d_verts, (size_t)bytes);
			GLB_StreamCommit (&draw2d_vbo);
			GLV_BindBuffer (GLC_ARRAY_BUFFER, draw2d_vbo.id);
			GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, draw2d_ibo.id);

			qglEnableClientState (GL_VERTEX_ARRAY);
			qglVertexPointer (2, GL_FLOAT, (GLsizei)sizeof (draw2d_vert_t), (const void *)(size_t)(off + offsetof (draw2d_vert_t, x)));
			if (st.textured)
			{
				if (qglClientActiveTextureARB)
					qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
				qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
				qglTexCoordPointer (2, GL_FLOAT, (GLsizei)sizeof (draw2d_vert_t), (const void *)(size_t)(off + offsetof (draw2d_vert_t, u)));
			}
			if (st.use_color)
			{
				qglEnableClientState (GL_COLOR_ARRAY);
				qglColorPointer (4, GL_FLOAT, (GLsizei)sizeof (draw2d_vert_t), (const void *)(size_t)(off + offsetof (draw2d_vert_t, r)));
			}
			else
			{
				qglColor4f (1.0f, 1.0f, 1.0f, 1.0f);
			}

			qglDrawElements (GL_TRIANGLES, n * 6, GL_UNSIGNED_SHORT, (const void *)0);

			qglDisableClientState (GL_VERTEX_ARRAY);
			if (st.textured)
				qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
			if (st.use_color)
				qglDisableClientState (GL_COLOR_ARRAY);

			GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
			GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
			used_vbo = 1;
		}
	}

	if (!used_vbo)
	{
		if (glcaps.entry_points)
		{
			GLV_BindBuffer (GLC_ARRAY_BUFFER, 0);
			GLV_BindBuffer (GLC_ELEMENT_ARRAY_BUFFER, 0);
		}
		qglEnableClientState (GL_VERTEX_ARRAY);
		qglVertexPointer (2, GL_FLOAT, (GLsizei)sizeof (draw2d_vert_t), &draw2d_verts[0].x);
		if (st.textured)
		{
			if (qglClientActiveTextureARB)
				qglClientActiveTextureARB (GL_TEXTURE0_SGIS);
			qglEnableClientState (GL_TEXTURE_COORD_ARRAY);
			qglTexCoordPointer (2, GL_FLOAT, (GLsizei)sizeof (draw2d_vert_t), &draw2d_verts[0].u);
		}
		if (st.use_color)
		{
			qglEnableClientState (GL_COLOR_ARRAY);
			qglColorPointer (4, GL_FLOAT, (GLsizei)sizeof (draw2d_vert_t), &draw2d_verts[0].r);
		}
		else
		{
			qglColor4f (1.0f, 1.0f, 1.0f, 1.0f);
		}

		qglDrawElements (GL_TRIANGLES, n * 6, GL_UNSIGNED_SHORT, draw2d_cpu_idx);

		qglDisableClientState (GL_VERTEX_ARRAY);
		if (st.textured)
			qglDisableClientState (GL_TEXTURE_COORD_ARRAY);
		if (st.use_color)
			qglDisableClientState (GL_COLOR_ARRAY);
	}

	if (external_barrier)
	{
		GLenum cur_shade = st.smooth_shade ? GL_SMOOTH : GL_FLAT;
		if (cur_shade != saved_shade)
			qglShadeModel (saved_shade);
		if (st.alpha_test != saved_atest)
		{
			if (saved_atest)
				qglEnable (GL_ALPHA_TEST);
			else
				qglDisable (GL_ALPHA_TEST);
		}
		if (st.blend != saved_blend)
		{
			if (saved_blend)
				qglEnable (GL_BLEND);
			else
				qglDisable (GL_BLEND);
		}
		if (st.blend && (saved_bsrc != GL_SRC_ALPHA || saved_bdst != GL_ONE_MINUS_SRC_ALPHA))
			qglBlendFunc (saved_bsrc, saved_bdst);
		if (st.textured != saved_tex2d)
		{
			if (saved_tex2d)
				qglEnable (GL_TEXTURE_2D);
			else
				qglDisable (GL_TEXTURE_2D);
		}
		if (st.textured && st.texenv != saved_texenv)
			qglTexEnvf (GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLfloat)saved_texenv);
		if (st.textured && saved_tex0 >= 0 && saved_tex0 != st.texnum)
			qglBindTexture (GL_TEXTURE_2D, (GLuint)saved_tex0);
		if (saved_tmu != 0 && qglSelectTextureSGIS)
			qglSelectTextureSGIS (GL_TEXTURE1_SGIS);
		qglColor4f (1.0f, 1.0f, 1.0f, 1.0f);
	}
	else
	{
		if (st.smooth_shade)
			qglShadeModel (GL_FLAT);
		if (st.alpha_test)
			qglDisable (GL_ALPHA_TEST);
		if (st.blend)
		{
			qglDisable (GL_BLEND);
			qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		}
		if (st.textured)
			GL_TexEnv (GL_REPLACE);
		else
			qglEnable (GL_TEXTURE_2D);
		qglColor4f (1.0f, 1.0f, 1.0f, 1.0f);
	}
}

static void Draw_Flush2D (void)
{
	if (draw2d_count > 0)
		GLS_FlushPendingInternal ();
}

void Draw_Shutdown (void)
{
	GLS_SetPendingFlush (NULL);
	draw2d_count = 0;
	GLB_Free (&draw2d_vbo);
	GLB_Free (&draw2d_ibo);
}

static qboolean Draw_BatchEnabled (void)
{
	if (!r_2dbatch || r_2dbatch->value == 0.0f || GL_VR_UIActive ())
	{
		if (draw2d_count > 0)
			GLS_FlushPendingInternal ();
		return false;
	}
	return true;
}

static void Draw_PushQuad4 (const draw2d_state_t *st, const float xy[8], const float uv[8], const float rgba[16])
{
	draw2d_state_t	key = *st;
	draw2d_vert_t	*v;
	int				i;

	if (key.textured && gl_nobind && gl_nobind->value && draw_chars)
		key.texnum = draw_chars->texnum;

	if (draw2d_count > 0)
	{
		if (draw2d_count >= DRAW2D_MAX_QUADS
			|| draw2d_state.texnum != key.texnum
			|| draw2d_state.textured != key.textured
			|| draw2d_state.blend != key.blend
			|| draw2d_state.alpha_test != key.alpha_test
			|| draw2d_state.use_color != key.use_color
			|| draw2d_state.smooth_shade != key.smooth_shade
			|| draw2d_state.texenv != key.texenv)
		{
			GLS_FlushPendingInternal ();
		}
	}

	if (draw2d_count == 0)
		draw2d_state = key;

	v = &draw2d_verts[draw2d_count * 4];
	for (i = 0; i < 4; i++)
	{
		v[i].x = xy[i * 2 + 0];
		v[i].y = xy[i * 2 + 1];
		v[i].u = uv ? uv[i * 2 + 0] : 0.0f;
		v[i].v = uv ? uv[i * 2 + 1] : 0.0f;
		v[i].r = rgba[i * 4 + 0];
		v[i].g = rgba[i * 4 + 1];
		v[i].b = rgba[i * 4 + 2];
		v[i].a = rgba[i * 4 + 3];
	}
	draw2d_count++;
	if (draw2d_count == 1)
		GLS_SetPendingFlush (Draw_Flush2D_Internal);
}

static void Draw_PushRect (const draw2d_state_t *st, float x0, float y0, float x1, float y1,
	float u0, float v0, float u1, float v1, float r, float g, float b, float a)
{
	float xy[8], uv[8], rgba[16];
	int i;

	xy[0] = x0; xy[1] = y0;
	xy[2] = x1; xy[3] = y0;
	xy[4] = x1; xy[5] = y1;
	xy[6] = x0; xy[7] = y1;
	uv[0] = u0; uv[1] = v0;
	uv[2] = u1; uv[3] = v0;
	uv[4] = u1; uv[5] = v1;
	uv[6] = u0; uv[7] = v1;
	for (i = 0; i < 4; i++)
	{
		rgba[i * 4 + 0] = r;
		rgba[i * 4 + 1] = g;
		rgba[i * 4 + 2] = b;
		rgba[i * 4 + 3] = a;
	}
	Draw_PushQuad4 (st, xy, uv, rgba);
}


/*
** Small drawing helpers
*/

// binds a font texture; sharp fonts are switched to nearest sampling
static void Draw_LoadFont (image_t *font, qboolean sharp)
{
	GL_Bind (font->texnum);
	if (sharp)
	{
		qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	}
}

// 2D drawing is blended, never alpha-tested: edges of scaled pictures and text stay smooth
static void Draw_BeginBlend (void)
{
	qglEnable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
}

// draws glyph (0..255) of a 16x16-cell font as an 8x8 square at (left, top)
static void Draw_FontCell (image_t *font, int left, int top, int glyph)
{
	const float	cellSize = 0.0625f;
	float		cellTop, cellLeft;

	cellTop = (glyph >> 4) * 0.0625f;
	cellLeft = (glyph & 15) * 0.0625f;

	GL_Bind (font->texnum);

	qglBegin (GL_QUADS);
	qglTexCoord2f (cellLeft, cellTop);
	qglVertex2f (left, top);
	qglTexCoord2f (cellLeft + cellSize, cellTop);
	qglVertex2f (left+8, top);
	qglTexCoord2f (cellLeft + cellSize, cellTop + cellSize);
	qglVertex2f (left+8, top+8);
	qglTexCoord2f (cellLeft, cellTop + cellSize);
	qglVertex2f (left, top+8);
	qglEnd ();
}

// draws a whole picture stretched over a width x height rectangle at (left, top)
static void Draw_PicQuad (image_t *image, int left, int top, int width, int height)
{
	GL_Bind (image->texnum);
	qglBegin (GL_QUADS);
	qglTexCoord2f (image->sl, image->tl);
	qglVertex2f (left, top);
	qglTexCoord2f (image->sh, image->tl);
	qglVertex2f (left+width, top);
	qglTexCoord2f (image->sh, image->th);
	qglVertex2f (left+width, top+height);
	qglTexCoord2f (image->sl, image->th);
	qglVertex2f (left, top+height);
	qglEnd ();
}

// draws an untextured rectangle in the current colour
static void Draw_SolidQuad (int left, int top, int width, int height)
{
	qglBegin (GL_QUADS);
	qglVertex2f (left, top);
	qglVertex2f (left+width, top);
	qglVertex2f (left+width, top+height);
	qglVertex2f (left, top+height);
	qglEnd ();
}

// draws a picture blended at the given opacity
static void Draw_FadedPic (image_t *image, int left, int top, int width, int height, float opacity)
{
	if (scrap_dirty)
	{
		Draw_Flush2D ();
		Scrap_Upload ();
	}

	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { image->texnum, 1, 1, 0, 1, 0, GL_MODULATE };
		Draw_PushRect (&st, (float)left, (float)top, (float)(left + width), (float)(top + height),
			image->sl, image->tl, image->sh, image->th, 1.0f, 1.0f, 1.0f, opacity);
		return;
	}

	Draw_BeginFade (opacity);
	Draw_PicQuad (image, left, top, width, height);
	Draw_EndFade ();
}

// draws a picture without a fade: blended, or with r_picblend 0 its see-through edges cut by the alpha test, as the
// original game did
static void Draw_PlainPic (image_t *image, int left, int top, int width, int height)
{
	if (r_picblend->value)
	{
		Draw_FadedPic (image, left, top, width, height, 1.0f);
		return;
	}

	if (scrap_dirty)
	{
		Draw_Flush2D ();
		Scrap_Upload ();
	}

	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { image->texnum, 1, 0, 1, 0, 0, GL_REPLACE };
		Draw_PushRect (&st, (float)left, (float)top, (float)(left + width), (float)(top + height),
			image->sl, image->tl, image->sh, image->th, 1.0f, 1.0f, 1.0f, 1.0f);
		return;
	}

	qglEnable (GL_ALPHA_TEST);
	Draw_PicQuad (image, left, top, width, height);
	qglDisable (GL_ALPHA_TEST);
}


/*
===============
Draw_InitLocal
===============
*/
void Draw_InitLocal (void)
{
	GLS_SetPendingFlush (NULL);
	draw2d_count = 0;
	memset (&draw2d_vbo, 0, sizeof (draw2d_vbo));
	memset (&draw2d_ibo, 0, sizeof (draw2d_ibo));

	// console and HUD fonts; the small ones are not filtered so they stay sharp
	draw_chars_smooth = false;
	draw_chars_high = false;

	draw_chars = GL_FindImage ("pics/conchars.tga", it_pic);
	if (!draw_chars)
		draw_chars = r_notexture;
	Draw_LoadFont (draw_chars, true);

	font_alt = GL_FindImage ("pics/conchars2.tga", it_pic);
	if (!font_alt)
		font_alt = draw_chars;
	Draw_LoadFont (font_alt, true);

	font_note = GL_FindImage ("pics/conchars3.tga", it_pic);
	if (!font_note)
		font_note = draw_chars;
	Draw_LoadFont (font_note, true);

	// the large scoreboard font keeps the default (smoothed) filtering
	font_score = GL_FindImage ("pics/conchars_high_11x11.tga", it_pic);
	if (!font_score)
		font_score = draw_chars;
	Draw_LoadFont (font_score, false);

	if (r_hires && r_hires->value)
	{
		if (draw_chars != r_notexture && draw_chars->upload_width > 128)
		{
			GL_Bind (draw_chars->texnum);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			draw_chars_smooth = true;
		}
		else if (font_score != draw_chars && font_score->upload_width >= 256)
		{
			GL_Bind (font_score->texnum);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
			draw_chars_high = true;
		}
		if (font_note != draw_chars && font_note->upload_width > 128)
		{
			GL_Bind (font_note->texnum);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		}
	}

	r_hires_font = ri.Cvar_Get ("r_hires_font", "1", CVAR_ARCHIVE);
	r_2dbatch = ri.Cvar_Get ("r_2dbatch", "1", 0);
	ri.Cvar_Get ("r_conchar_high", "0", 0);
	ri.Cvar_Set ("r_conchar_high", (draw_chars_high && r_hires_font && r_hires_font->value != 0.0f) ? "1" : "0");
	{
		cvar_t *gen = ri.Cvar_Get ("_r_2d_gen", "0", 0);
		if (gen)
			ri.Cvar_SetValue ("_r_2d_gen", (float)((int)gen->value + 1));
	}
}

static qboolean Draw_HiResFontEnabled (void)
{
	return draw_chars_high && font_score != NULL && font_score != draw_chars &&
		(!r_hires_font || r_hires_font->value != 0.0f);
}

static void Draw_HiResGlyphUV (int base, float *u0, float *v0, float *u1, float *v1)
{
	int	idx = base - 32;
	int	row = idx / 11;
	int	col = idx % 11;

	*u0 = (col * 23.0f + 0.5f) * (1.0f / 256.0f);
	*u1 = (col * 23.0f + 18.5f) * (1.0f / 256.0f);
	*v0 = (row * 23.0f + 0.0f) * (1.0f / 256.0f);
	*v1 = (row * 23.0f + 22.0f) * (1.0f / 256.0f);
}

static void Draw_BindHiResGlyph (int base, float *u0, float *v0, float *u1, float *v1)
{
	Draw_HiResGlyphUV (base, u0, v0, u1, v1);
	GL_Bind (font_score->texnum);
}



/*
================
Draw_Char

Draws one 8*8 graphics character with 0 being transparent.
It can be clipped to the top of the screen to allow the console to be
smoothly scrolled off.
================
*/
static void Draw_Char_Internal (int x, int y, int ch, const float *tint, float italic_shear)
{
	int			base, row, col;
	float		u0, u1, v0, v1;
	float		x0, y0, x1, y1;
	qboolean	use_high, modulate;

	ch &= 255;
	base = ch & 127;

	if (base == 32)
		return;		// space

	if (y <= -9)
		return;			// totally off screen

	use_high = Draw_HiResFontEnabled ();
	if (use_high)
	{
		if (ch == 10)
			return;
		if (ch == 11)
			base = '_';
		else if (base < 32 || base > 126)
			use_high = false;
	}

	if (Draw_BatchEnabled ())
	{
		float		r = 1.0f, g = 1.0f, b = 1.0f;
		float		xy[8], uv[8], rgba[16];
		draw2d_state_t st;
		int			i;

		if (tint)
		{
			r = tint[0]; g = tint[1]; b = tint[2];
		}
		else if (use_high && (ch & 128) != 0)
		{
			r = 1.0f; g = 0.86f; b = 0.45f;
		}

		if (use_high)
		{
			Draw_HiResGlyphUV (base, &u0, &v0, &u1, &v1);
			x0 = (float)x;
			x1 = x0 + 7.2f;
			y0 = (float)y;
			y1 = y0 + 8.8f;
			st.texnum = font_score->texnum;
		}
		else
		{
			if (!draw_chars)
				return;
			row = ch >> 4;
			col = ch & 15;
			u0 = col * 0.0625f;
			v0 = row * 0.0625f;
			u1 = u0 + 0.0625f;
			v1 = v0 + 0.0625f;
			x0 = (float)x;
			x1 = x0 + 8.0f;
			y0 = (float)y;
			y1 = y0 + 8.0f;
			st.texnum = draw_chars->texnum;
		}

		st.textured = 1;
		st.blend = 1;
		st.alpha_test = 0;
		st.use_color = 1;
		st.smooth_shade = 0;
		st.texenv = GL_MODULATE;

		xy[0] = x0 + italic_shear; xy[1] = y0;
		xy[2] = x1 + italic_shear; xy[3] = y0;
		xy[4] = x1;                xy[5] = y1;
		xy[6] = x0;                xy[7] = y1;
		uv[0] = u0; uv[1] = v0;
		uv[2] = u1; uv[3] = v0;
		uv[4] = u1; uv[5] = v1;
		uv[6] = u0; uv[7] = v1;
		for (i = 0; i < 4; i++)
		{
			rgba[i * 4 + 0] = r;
			rgba[i * 4 + 1] = g;
			rgba[i * 4 + 2] = b;
			rgba[i * 4 + 3] = 1.0f;
		}
		Draw_PushQuad4 (&st, xy, uv, rgba);
		return;
	}

	if (!use_high && !draw_chars_smooth && !tint && italic_shear == 0.0f)
	{
		Draw_BeginBlend ();
		Draw_FontCell (draw_chars, x, y, ch);
		qglDisable (GL_BLEND);
		return;
	}

	modulate = (tint != NULL) || (use_high && (ch & 128) != 0);
	if (modulate)
	{
		GL_TexEnv (GL_MODULATE);
		if (tint)
			qglColor3f (tint[0], tint[1], tint[2]);
		else
			qglColor3f (1.0f, 0.86f, 0.45f);
	}

	if (use_high)
	{
		Draw_BindHiResGlyph (base, &u0, &v0, &u1, &v1);

		x0 = (float)x;
		x1 = x0 + 7.2f;
		y0 = (float)y;
		y1 = y0 + 8.8f;
	}
	else
	{
		if (!draw_chars)
		{
			if (modulate)
			{
				GL_TexEnv (GL_REPLACE);
				qglColor3f (1, 1, 1);
			}
			return;
		}
		row = ch >> 4;
		col = ch & 15;

		u0 = col * 0.0625f;
		v0 = row * 0.0625f;
		u1 = u0 + 0.0625f;
		v1 = v0 + 0.0625f;

		x0 = (float)x;
		x1 = x0 + 8.0f;
		y0 = (float)y;
		y1 = y0 + 8.0f;

		GL_Bind (draw_chars->texnum);
	}

	Draw_BeginBlend ();

	qglBegin (GL_QUADS);
	qglTexCoord2f (u0, v0);
	qglVertex2f (x0 + italic_shear, y0);
	qglTexCoord2f (u1, v0);
	qglVertex2f (x1 + italic_shear, y0);
	qglTexCoord2f (u1, v1);
	qglVertex2f (x1, y1);
	qglTexCoord2f (u0, v1);
	qglVertex2f (x0, y1);
	qglEnd ();

	qglDisable (GL_BLEND);

	if (modulate)
	{
		GL_TexEnv (GL_REPLACE);
		qglColor3f (1, 1, 1);
	}
}

void Draw_Char (int x, int y, int ch)
{
	Draw_Char_Internal (x, y, ch, NULL, 0.0f);
}

/*
================
Draw_CharColor

Refexport slot 36: Draw_Char tinted by rgb (0..1), the way Draw_ScoreChar colours its font.
The console draws its warnings and errors with it.
================
*/
void Draw_CharColor (int x, int y, int ch, const float *tint)
{
	Draw_Char_Internal (x, y, ch, tint, 0.0f);
}

/*
================
Draw_CharColorItalic

Draws one character tinted by (r, g, b) with its top edge sheared right by 2 virtual pixels
for crisp real-geometry italic rendering on both hi-res and classic char atlases.
================
*/
void Draw_CharColorItalic (int x, int y, int ch, float r, float g, float b)
{
	float tint[3];

	tint[0] = r;
	tint[1] = g;
	tint[2] = b;
	Draw_Char_Internal (x, y, ch, tint, 2.0f);
}

/*
=============
Draw_FindPic
=============
*/
image_t	*Draw_FindPic (char *name)
{
	image_t *gl;
	char	fullname[MAX_QPATH];

	if (name[0] != '/' && name[0] != '\\')
	{
		Com_sprintf (fullname, sizeof(fullname), "pics/%s.pcx", name);
		gl = GL_FindImage (fullname, it_pic);
		if (!gl)
		{
			Com_sprintf (fullname, sizeof(fullname), "pics/%s.tga", name);
			gl = GL_FindImage (fullname, it_pic);
		}
	}
	else
		gl = GL_FindImage (name+1, it_pic);

	if (!gl)
	{
		const char *base = strrchr (name, '/');
		if (!base)
			base = strrchr (name, '\\');
		base = base ? (base + 1) : name;
		if (!Q_stricmp (base, "kpx_logo.tga"))
		{
			const char	*key = (name[0] == '/' || name[0] == '\\') ? (name + 1) : fullname;
			size_t		nbytes = (size_t)KPX_LOGO_WIDTH * KPX_LOGO_HEIGHT * 4;
			byte		*tmp = (byte *)malloc (nbytes);

			if (tmp)
			{
				memcpy (tmp, kpx_logo_rgba, nbytes);
				gl = GL_LoadPic ((char *)key, tmp, KPX_LOGO_WIDTH, KPX_LOGO_HEIGHT, it_pic, 32);
				free (tmp);
			}
		}
		else if (!Q_stricmp (base, "kpx_autobal_hdr.tga") || !Q_stricmp (base, "kpx_autobal_hdr"))
		{
			const char	*key = (name[0] == '/' || name[0] == '\\') ? (name + 1) : fullname;
			size_t		nbytes = (size_t)KPX_AUTOBAL_HDR_W * KPX_AUTOBAL_HDR_H * 4;
			byte		*tmp = (byte *)malloc (nbytes);

			if (tmp)
			{
				memcpy (tmp, kpx_autobal_hdr_rgba, nbytes);
				gl = GL_LoadPic ((char *)key, tmp, KPX_AUTOBAL_HDR_W, KPX_AUTOBAL_HDR_H, it_pic, 32);
				free (tmp);
				if (gl)
				{
					GL_Bind (gl->texnum);
					qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
					qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
					qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
					qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
				}
			}
		}
		else if (!Q_stricmp (base, "kpx_autobal_red.tga") || !Q_stricmp (base, "kpx_autobal_red")
			|| !Q_stricmp (base, "kpx_autobal_gold.tga") || !Q_stricmp (base, "kpx_autobal_gold")
			|| !Q_stricmp (base, "kpx_autobal_blue.tga") || !Q_stricmp (base, "kpx_autobal_blue"))
		{
			/* Synthesise team-tinted Weathered Alley Notice cardstock from shared LIA channels */
			static const float pal_red[4][3]  = { {0.23f,0.04f,0.03f}, {0.56f,0.12f,0.10f}, {0.74f,0.21f,0.16f}, {0.06f,0.02f,0.02f} };
			static const float pal_gold[4][3] = { {0.24f,0.15f,0.02f}, {0.57f,0.40f,0.08f}, {0.76f,0.57f,0.15f}, {0.07f,0.04f,0.01f} };
			static const float pal_blue[4][3] = { {0.05f,0.11f,0.22f}, {0.14f,0.29f,0.50f}, {0.25f,0.44f,0.67f}, {0.02f,0.04f,0.07f} };
			const float (*pal)[3] = pal_red;
			const char	*key = (name[0] == '/' || name[0] == '\\') ? (name + 1) : fullname;
			size_t		npix = (size_t)KPX_AUTOBAL_CARD_W * KPX_AUTOBAL_CARD_H;
			byte		*tmp;

			if (!Q_stricmp (base, "kpx_autobal_gold.tga") || !Q_stricmp (base, "kpx_autobal_gold"))
				pal = pal_gold;
			else if (!Q_stricmp (base, "kpx_autobal_blue.tga") || !Q_stricmp (base, "kpx_autobal_blue"))
				pal = pal_blue;

			tmp = (byte *)malloc (npix * 4);
			if (tmp)
			{
				size_t	i;
				for (i = 0; i < npix; i++)
				{
					float	l = (float)kpx_autobal_card_lia[i * 3 + 0] * (1.0f / 255.0f);
					float	k = (float)kpx_autobal_card_lia[i * 3 + 1] * (1.0f / 255.0f);
					int		c;
					for (c = 0; c < 3; c++)
					{
						float	paper, val;
						if (l < 0.5f)
						{
							float t = l * 2.0f;
							paper = pal[0][c] * (1.0f - t) + pal[1][c] * t;
						}
						else
						{
							float t = (l - 0.5f) * 2.0f;
							paper = pal[1][c] * (1.0f - t) + pal[2][c] * t;
						}
						val = paper * (1.0f - k) + pal[3][c] * k;
						if (val < 0.0f) val = 0.0f;
						else if (val > 1.0f) val = 1.0f;
						tmp[i * 4 + c] = (byte)(val * 255.0f + 0.5f);
					}
					tmp[i * 4 + 3] = kpx_autobal_card_lia[i * 3 + 2];
				}
				gl = GL_LoadPic ((char *)key, tmp, KPX_AUTOBAL_CARD_W, KPX_AUTOBAL_CARD_H, it_pic, 32);
				free (tmp);
				if (gl)
				{
					GL_Bind (gl->texnum);
					qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
					qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
					qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
					qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
				}
			}
		}
		else
		{
			/* Embedded PNG-compressed Kingpin UI assets (Timer Option 7 medallion/digits + Vote Menu chrome) */
			static const struct {
				const char			*tga_name;
				const char			*stem_name;
				const unsigned char	*png;
				int					png_len;
			} kpx_ui_pngs[] = {
				{ "kpx_cd_t7_red.tga",       "kpx_cd_t7_red",       kpx_cd_t7_red_png,       (int)sizeof(kpx_cd_t7_red_png) },
				{ "kpx_cd_t7_blue.tga",      "kpx_cd_t7_blue",      kpx_cd_t7_blue_png,      (int)sizeof(kpx_cd_t7_blue_png) },
				{ "kpx_cd_t7_gold.tga",      "kpx_cd_t7_gold",      kpx_cd_t7_gold_png,      (int)sizeof(kpx_cd_t7_gold_png) },
				{ "kpx_cd_d1.tga",           "kpx_cd_d1",           kpx_cd_d1_png,           (int)sizeof(kpx_cd_d1_png) },
				{ "kpx_cd_d2.tga",           "kpx_cd_d2",           kpx_cd_d2_png,           (int)sizeof(kpx_cd_d2_png) },
				{ "kpx_cd_d3.tga",           "kpx_cd_d3",           kpx_cd_d3_png,           (int)sizeof(kpx_cd_d3_png) },
				{ "kpx_cd_d4.tga",           "kpx_cd_d4",           kpx_cd_d4_png,           (int)sizeof(kpx_cd_d4_png) },
				{ "kpx_cd_d5.tga",           "kpx_cd_d5",           kpx_cd_d5_png,           (int)sizeof(kpx_cd_d5_png) },
				{ "kpx_cd_go.tga",           "kpx_cd_go",           kpx_cd_go_png,           (int)sizeof(kpx_cd_go_png) },
				{ "kpx_vote_paper.tga",      "kpx_vote_paper",      kpx_vote_paper_png,      (int)sizeof(kpx_vote_paper_png) },
				{ "kpx_vote_crown.tga",      "kpx_vote_crown",      kpx_vote_crown_png,      (int)sizeof(kpx_vote_crown_png) },
				{ "kpx_vote_hdrbg.tga",      "kpx_vote_hdrbg",      kpx_vote_hdrbg_png,      (int)sizeof(kpx_vote_hdrbg_png) },
				{ "kpx_vote_title_main.tga", "kpx_vote_title_main", kpx_vote_title_main_png, (int)sizeof(kpx_vote_title_main_png) },
				{ "kpx_vote_title_map.tga",  "kpx_vote_title_map",  kpx_vote_title_map_png,  (int)sizeof(kpx_vote_title_map_png) },
				{ "kpx_vote_title_srv.tga",  "kpx_vote_title_srv",  kpx_vote_title_srv_png,  (int)sizeof(kpx_vote_title_srv_png) },
				{ "kpx_vote_title_kick.tga", "kpx_vote_title_kick", kpx_vote_title_kick_png, (int)sizeof(kpx_vote_title_kick_png) },
				{ "kpx_vote_title_bots.tga", "kpx_vote_title_bots", kpx_vote_title_bots_png, (int)sizeof(kpx_vote_title_bots_png) },
				{ "kpx_vote_title_addbot.tga","kpx_vote_title_addbot",kpx_vote_title_addbot_png,(int)sizeof(kpx_vote_title_addbot_png) },
				{ "kpx_vote_title_opts.tga", "kpx_vote_title_opts", kpx_vote_title_opts_png, (int)sizeof(kpx_vote_title_opts_png) },
				{ "kpx_vote_title_dbg.tga",  "kpx_vote_title_dbg",  kpx_vote_title_dbg_png,  (int)sizeof(kpx_vote_title_dbg_png) }
			};
			int		ui_i;

			for (ui_i = 0; ui_i < (int)(sizeof(kpx_ui_pngs) / sizeof(kpx_ui_pngs[0])); ui_i++)
			{
				if (!Q_stricmp (base, (char *)kpx_ui_pngs[ui_i].tga_name)
					|| !Q_stricmp (base, (char *)kpx_ui_pngs[ui_i].stem_name))
				{
					const char	*key = (name[0] == '/' || name[0] == '\\') ? (name + 1) : fullname;
					const char	*reason = NULL;
					int			pw = 0, ph = 0;
					byte		*rgba = GL_DecodeImage (kpx_ui_pngs[ui_i].png, kpx_ui_pngs[ui_i].png_len, &pw, &ph, &reason);

					if (rgba && pw > 0 && ph > 0)
					{
						gl = GL_LoadPic ((char *)key, rgba, pw, ph, it_pic, 32);
						if (gl)
						{
							GL_Bind (gl->texnum);
							qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
							qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
							qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
							qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
						}
					}
					if (rgba)
						free (rgba);
					break;
				}
			}

			if (!gl)
			{
			/* Embedded monochrome 32x32 RGBA KPX HUD icons (Option 1 Bot/Health + Option A Armor) */
			static const struct {
				const char			*tga_name;
				const char			*stem_name;
				const unsigned char	*rgba;
			} kpx_hud_icons[] = {
				{ "kpx_bot_icon.tga", "kpx_bot_icon", kpx_bot_icon_rgba },
				{ "kpx_hp_icon.tga",  "kpx_hp_icon",  kpx_hp_icon_rgba  },
				{ "kpx_armor_lh.tga", "kpx_armor_lh", kpx_armor_lh_rgba },
				{ "kpx_armor_hh.tga", "kpx_armor_hh", kpx_armor_hh_rgba },
				{ "kpx_armor_lb.tga", "kpx_armor_lb", kpx_armor_lb_rgba },
				{ "kpx_armor_hb.tga", "kpx_armor_hb", kpx_armor_hb_rgba },
				{ "kpx_armor_ll.tga", "kpx_armor_ll", kpx_armor_ll_rgba },
				{ "kpx_armor_hl.tga", "kpx_armor_hl", kpx_armor_hl_rgba }
			};
			int		ic;

			for (ic = 0; ic < (int)(sizeof(kpx_hud_icons) / sizeof(kpx_hud_icons[0])); ic++)
			{
				if (!Q_stricmp (base, (char *)kpx_hud_icons[ic].tga_name)
					|| !Q_stricmp (base, (char *)kpx_hud_icons[ic].stem_name))
				{
					const char	*key = (name[0] == '/' || name[0] == '\\') ? (name + 1) : fullname;
					byte		tmp[KPX_HUD_ICON_WIDTH * KPX_HUD_ICON_HEIGHT * 4];

					memcpy (tmp, kpx_hud_icons[ic].rgba, sizeof(tmp));
					gl = GL_LoadPic ((char *)key, tmp,
						KPX_HUD_ICON_WIDTH, KPX_HUD_ICON_HEIGHT, it_pic, 32);
					if (gl)
					{
						GL_Bind (gl->texnum);
						qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP);
						qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP);
						qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
						qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
					}
					break;
				}
			}
			}
		}
	}

	return gl;
}

/*
=============
Draw_GetPicSize
=============
*/
void Draw_GetPicSize (int *w, int *h, char *pic)
{
	image_t *gl;

	gl = Draw_FindPic (pic);
	if (!gl)
	{
		*w = *h = -1;
		return;
	}
	*w = gl->width;
	*h = gl->height;
}

// switches to blended, colour-modulated drawing at the given opacity
static void Draw_BeginFade (float opacity)
{
	Draw_BeginBlend ();
	GL_TexEnv (GL_MODULATE);
	qglColor4f (1, 1, 1, opacity);
}

// back to unblended drawing with a full-intensity colour
static void Draw_EndFade (void)
{
	qglDisable (GL_BLEND);
	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	GL_TexEnv (GL_REPLACE);
	qglColor4f (1, 1, 1, 1);
}

void Draw_StretchPicFaded (int x, int y, int width, int height, char *name, float opacity)
{
	image_t *image;

	image = Draw_FindPic (name);
	if (!image)
	{
		ri.Con_Printf (PRINT_ALL, "Can't find pic: %s\n", name);
		return;
	}

	Draw_FadedPic (image, x, y, width, height, opacity);
}

void Draw_AltChar (int x, int y, int ch)
{
	if (Draw_HiResFontEnabled ())
	{
		int base = ch & 127;

		if (base == 32 || y <= -9)
			return;
		if (base > 32 && base <= 126)
		{
			float	u0, u1, v0, v1;
			float	x0 = (float)x, y0 = (float)y;

			if (Draw_BatchEnabled ())
			{
				float c = (ch & 128) ? 0.58f : 0.96f;
				draw2d_state_t st = { font_score->texnum, 1, 1, 0, 1, 0, GL_MODULATE };
				Draw_HiResGlyphUV (base, &u0, &v0, &u1, &v1);
				Draw_PushRect (&st, x0, y0, x0 + 7.2f, y0 + 8.8f, u0, v0, u1, v1, c, c, c, 1.0f);
				return;
			}

			Draw_BindHiResGlyph (base, &u0, &v0, &u1, &v1);
			GL_TexEnv (GL_MODULATE);
			if (ch & 128)
				qglColor3f (0.58f, 0.58f, 0.58f);
			else
				qglColor3f (0.96f, 0.96f, 0.96f);
			Draw_BeginBlend ();

			qglBegin (GL_QUADS);
			qglTexCoord2f (u0, v0);
			qglVertex2f (x0, y0);
			qglTexCoord2f (u1, v0);
			qglVertex2f (x0 + 7.2f, y0);
			qglTexCoord2f (u1, v1);
			qglVertex2f (x0 + 7.2f, y0 + 8.8f);
			qglTexCoord2f (u0, v1);
			qglVertex2f (x0, y0 + 8.8f);
			qglEnd ();

			qglDisable (GL_BLEND);
			GL_TexEnv (GL_REPLACE);
			qglColor3f (1, 1, 1);
			return;
		}
	}

	// this font only has capitals
	if ( (ch >= 'a' && ch <= 'z') || (ch >= 0xe1 && ch <= 0xfa) )
		ch -= 32;

	ch &= 255;

	if ( (ch&127) == 32 )
		return;

	if (y <= -8)
		return;

	if (Draw_BatchEnabled ())
	{
		float cellTop = (ch >> 4) * 0.0625f;
		float cellLeft = (ch & 15) * 0.0625f;
		draw2d_state_t st = { font_alt->texnum, 1, 1, 0, 1, 0, GL_MODULATE };
		Draw_PushRect (&st, (float)x, (float)y, (float)(x + 8), (float)(y + 8),
			cellLeft, cellTop, cellLeft + 0.0625f, cellTop + 0.0625f, 1.0f, 1.0f, 1.0f, 1.0f);
		return;
	}

	Draw_BeginFade (1);
	Draw_FontCell (font_alt, x, y, ch);
	Draw_EndFade ();
}

void Draw_NoteChar (int x, int y, int ch)
{
	ch &= 255;

	if ( (ch&127) == 32 )
		return;

	if (y <= -8)
		return;

	if (Draw_BatchEnabled ())
	{
		float cellTop = (ch >> 4) * 0.0625f;
		float cellLeft = (ch & 15) * 0.0625f;
		draw2d_state_t st = { font_note->texnum, 1, 1, 0, 1, 0, GL_MODULATE };
		Draw_PushRect (&st, (float)x, (float)y, (float)(x + 8), (float)(y + 8),
			cellLeft, cellTop, cellLeft + 0.0625f, cellTop + 0.0625f, 1.0f, 1.0f, 1.0f, 1.0f);
		return;
	}

	Draw_BeginBlend ();
	Draw_FontCell (font_note, x, y, ch);
	qglDisable (GL_BLEND);
}

void Draw_ScoreChar (int x, int y, int ch, const float *color, float scale, float opacity)
{
	int		cell, cellRow, cellColumn;
	float	texTop, texLeft, texSize, quadSize;

	// the font starts at the space character, 11 cells per row
	cell = (ch & 127) - 32;
	if (cell <= 0)
		return;

	if (y <= -11)
		return;

	cellRow = cell / 11;
	cellColumn = cell % 11;
	texTop = cellRow * 0.08984375f;		// 23/256 cell pitch
	texLeft = cellColumn * 0.08984375f;
	texSize = 0.08695652f;				// 2/23 of a cell's texture extent

	quadSize = scale * 22;

	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { font_score->texnum, 1, 1, 0, 1, 0, GL_MODULATE };
		Draw_PushRect (&st, (float)x, (float)y, (float)x + quadSize, (float)y + quadSize,
			texLeft, texTop, texLeft + texSize, texTop + texSize,
			color[0], color[1], color[2], opacity);
		return;
	}

	Draw_BeginFade (opacity);
	qglColor4f (color[0], color[1], color[2], opacity);

	GL_Bind (font_score->texnum);

	qglBegin (GL_QUADS);
	qglTexCoord2f (texLeft, texTop);
	qglVertex2f (x, y);
	qglTexCoord2f (texLeft + texSize, texTop);
	qglVertex2f (x+quadSize, y);
	qglTexCoord2f (texLeft + texSize, texTop + texSize);
	qglVertex2f (x+quadSize, y+quadSize);
	qglTexCoord2f (texLeft, texTop + texSize);
	qglVertex2f (x, y+quadSize);
	qglEnd ();

	Draw_EndFade ();
}

void Draw_PicFaded (int x, int y, char *name, float opacity)
{
	image_t *image;

	image = Draw_FindPic (name);
	if (!image)
		return;

	Draw_FadedPic (image, x, y, image->width, image->height, opacity);
}

/*
================
Draw_PicColor

Refexport slot 38: the picture recoloured by brightness. Each texel draws as its largest
channel times rgba[0..2] (0..1); its alpha is multiplied by rgba[3].
================
*/
void Draw_PicColor (int x, int y, char *name, const float *rgba)
{
	image_t *image, *tinted;

	image = Draw_FindPic (name);
	if (!image)
		return;

	if (scrap_dirty)
	{
		Draw_Flush2D ();
		Scrap_Upload ();
	}

	tinted = GL_TintBase (image);
	if (!tinted)
		tinted = image;

	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { tinted->texnum, 1, 1, 0, 1, 0, GL_MODULATE };
		Draw_PushRect (&st, (float)x, (float)y, (float)(x + image->width), (float)(y + image->height),
			tinted->sl, tinted->tl, tinted->sh, tinted->th, rgba[0], rgba[1], rgba[2], rgba[3]);
		return;
	}

	Draw_BeginFade (rgba[3]);
	qglColor4f (rgba[0], rgba[1], rgba[2], rgba[3]);
	Draw_PicQuad (tinted, x, y, image->width, image->height);
	Draw_EndFade ();
}

void Draw_StretchPic (int x, int y, int width, int height, char *name)
{
	image_t *image;

	image = Draw_FindPic (name);
	if (!image)
	{
		ri.Con_Printf (PRINT_ALL, "Can't find pic: %s\n", name);
		return;
	}

	Draw_PlainPic (image, x, y, width, height);
}


/*
=============
Draw_Pic
=============
*/
void Draw_Pic (int x, int y, char *name)
{
	image_t *image;

	image = Draw_FindPic (name);
	if (!image)
	{
		ri.Con_Printf (PRINT_ALL, "Can't find pic: %s\n", name);
		return;
	}

	Draw_PlainPic (image, x, y, image->width, image->height);
}

/*
=============
Draw_TileClear

This repeats a 64*64 tile graphic to fill the screen around a sized down
refresh window.
=============
*/
void Draw_TileClear (int x, int y, int w, int h, char *pic)
{
	image_t	*image;

	image = Draw_FindPic (pic);
	if (!image)
	{
		ri.Con_Printf (PRINT_ALL, "Can't find pic: %s\n", pic);
		return;
	}

	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { image->texnum, 1, 0, 0, 0, 0, GL_REPLACE };
		Draw_PushRect (&st, (float)x, (float)y, (float)(x + w), (float)(y + h),
			x / 64.0f, y / 64.0f, (x + w) / 64.0f, (y + h) / 64.0f, 1.0f, 1.0f, 1.0f, 1.0f);
		return;
	}

	GL_Bind (image->texnum);
	qglBegin (GL_QUADS);
	qglTexCoord2f (x/64.0, y/64.0);
	qglVertex2f (x, y);
	qglTexCoord2f ( (x+w)/64.0, y/64.0);
	qglVertex2f (x+w, y);
	qglTexCoord2f ( (x+w)/64.0, (y+h)/64.0);
	qglVertex2f (x+w, y+h);
	qglTexCoord2f ( x/64.0, (y+h)/64.0 );
	qglVertex2f (x, y+h);
	qglEnd ();
}


/*
=============
Draw_Fill

Fills a box of pixels with a single color
=============
*/
void Draw_Fill (int x, int y, int width, int height, int paletteIndex)
{
	byte	*color;

	if ( (unsigned)paletteIndex > 255)
	{
		ri.Sys_Error (ERR_FATAL, "Draw_Fill: bad color");
		return;
	}

	color = (byte *)&d_8to24table[paletteIndex];

	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { 0, 0, 0, 0, 1, 0, GL_REPLACE };
		Draw_PushRect (&st, (float)x, (float)y, (float)(x + width), (float)(y + height),
			0.0f, 0.0f, 0.0f, 0.0f, color[0] / 255.0f, color[1] / 255.0f, color[2] / 255.0f, 1.0f);
		return;
	}

	qglDisable (GL_TEXTURE_2D);

	qglColor3f (color[0]/255.0f, color[1]/255.0f, color[2]/255.0f);
	Draw_SolidQuad (x, y, width, height);
	qglColor3f (1, 1, 1);

	qglEnable (GL_TEXTURE_2D);
}

//=============================================================================

void Draw_FillColor (int x, int y, int width, int height, float red, float green, float blue, float opacity)
{
	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { 0, 0, 1, 0, 1, 1, GL_MODULATE };
		Draw_PushRect (&st, (float)x, (float)y, (float)(x + width), (float)(y + height),
			0.0f, 0.0f, 0.0f, 0.0f, red, green, blue, opacity);
		return;
	}

	qglDisable (GL_TEXTURE_2D);
	Draw_BeginBlend ();
	GL_TexEnv (GL_MODULATE);
	qglColor4f (red, green, blue, opacity);

	Draw_SolidQuad (x, y, width, height);

	Draw_EndFade ();
	qglEnable (GL_TEXTURE_2D);
}

void Draw_QuadRGBA (const float *xy, const float *rgba)
{
	int i;

	if (!xy || !rgba)
		return;

	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { 0, 0, 1, 0, 1, 1, GL_MODULATE };
		Draw_PushQuad4 (&st, xy, NULL, rgba);
		return;
	}

	qglDisable (GL_TEXTURE_2D);
	Draw_BeginBlend ();
	GL_TexEnv (GL_MODULATE);
	qglShadeModel (GL_SMOOTH);

	qglBegin (GL_QUADS);
	for (i = 0; i < 4; i++)
	{
		qglColor4f (rgba[i * 4 + 0], rgba[i * 4 + 1], rgba[i * 4 + 2], rgba[i * 4 + 3]);
		qglVertex2f (xy[i * 2 + 0], xy[i * 2 + 1]);
	}
	qglEnd ();

	qglShadeModel (GL_FLAT);
	Draw_EndFade ();
	qglEnable (GL_TEXTURE_2D);
}

void Draw_ImageQuad (struct image_s *img, const float *xy, const float *uv, const float *rgba)
{
	int	i;

	if (!img || !img->texnum || !img->registration_sequence || !xy || !uv)
		return;

	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { img->texnum, 1, 1, 0, 1, 0, GL_MODULATE };
		float c[16];
		float r = rgba ? rgba[0] : 1.0f;
		float g = rgba ? rgba[1] : 1.0f;
		float b = rgba ? rgba[2] : 1.0f;
		float a = rgba ? rgba[3] : 1.0f;
		for (i = 0; i < 4; i++)
		{
			c[i * 4 + 0] = r;
			c[i * 4 + 1] = g;
			c[i * 4 + 2] = b;
			c[i * 4 + 3] = a;
		}
		Draw_PushQuad4 (&st, xy, uv, c);
		return;
	}

	GL_Bind (img->texnum);
	Draw_BeginBlend ();
	GL_TexEnv (GL_MODULATE);
	if (rgba)
		qglColor4f (rgba[0], rgba[1], rgba[2], rgba[3]);
	else
		qglColor4f (1.0f, 1.0f, 1.0f, 1.0f);

	qglBegin (GL_QUADS);
	for (i = 0; i < 4; i++)
	{
		qglTexCoord2f (uv[i * 2 + 0], uv[i * 2 + 1]);
		qglVertex2f (xy[i * 2 + 0], xy[i * 2 + 1]);
	}
	qglEnd ();

	qglDisable (GL_BLEND);
	GL_TexEnv (GL_REPLACE);
	qglColor4f (1.0f, 1.0f, 1.0f, 1.0f);
}



void Draw_FadeScreen (void)
{
	if (Draw_BatchEnabled ())
	{
		draw2d_state_t st = { 0, 0, 1, 0, 1, 1, GL_MODULATE };
		Draw_PushRect (&st, 0.0f, 0.0f, (float)vid.width, (float)vid.height,
			0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.8f);
		return;
	}

	Draw_BeginBlend ();
	qglDisable (GL_TEXTURE_2D);
	qglColor4f (0, 0, 0, 0.8f);
	Draw_SolidQuad (0, 0, vid.width, vid.height);
	qglColor4f (1, 1, 1, 1);
	qglEnable (GL_TEXTURE_2D);
	qglDisable (GL_BLEND);
}


//====================================================================


/*
=============
Draw_StretchRaw
=============
*/
void Draw_StretchRaw (int x, int y, int width, int height, int cols, int rows, byte *data)
{
	static unsigned			rgbaFrame[256*256];
	int			texRow, texColumn, texRows, sourceRow;
	int			sourceColumn, columnStep;
	float		rowScale, texBottom;
	byte		*sourceLine;

	Draw_Flush2D ();
	GL_Bind (0);

	// taller frames are squashed into 256 texture rows; columns always map to 256
	if (rows <= 256)
	{
		rowScale = 1;
		texRows = rows;
	}
	else
	{
		rowScale = rows / 256.0f;
		texRows = 256;
	}
	texBottom = rows * rowScale / 256;
	columnStep = cols * 0x10000 / 256;		// 16.16 fixed point

	for (texRow = 0; texRow < texRows; texRow++)
	{
		unsigned	*texLine = &rgbaFrame[texRow*256];

		sourceRow = (int)(texRow * rowScale);
		if (sourceRow > rows)
			break;
		sourceLine = data + cols * sourceRow;
		sourceColumn = columnStep >> 1;
		for (texColumn = 0; texColumn < 256; texColumn++, sourceColumn += columnStep)
			texLine[texColumn] = r_rawpalette[sourceLine[sourceColumn >> 16]];
	}
	qglTexImage2D (GL_TEXTURE_2D, 0, 3, 256, 256, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgbaFrame);

	// unfiltered, so video frames stay crisp
	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

	qglBegin (GL_QUADS);
	qglTexCoord2f (0, 0);
	qglVertex2f (x, y);
	qglTexCoord2f (1, 0);
	qglVertex2f (x+width, y);
	qglTexCoord2f (1, texBottom);
	qglVertex2f (x+width, y+height);
	qglTexCoord2f (0, texBottom);
	qglVertex2f (x, y+height);
	qglEnd ();
}


// multitexture unit enums (qgl.h), set when multitexture is initialised
int		gl_texture0;
int		gl_texture1;
