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

#define R_LOG_AREA	LA_MODEL		// this file's prints are in this log area (R_Printf, gl_local.h)
#include "gl_local.h"
#include "gl_clarity.h"
#include "gl_core.h"
#include "gl_rmodel.h"
#include "gl_prof.h"
#include "gl_crash.h"
#include "gl_imgdec.h"
#include "gl_imgasync.h"

#ifndef GL_GENERATE_MIPMAP
#define GL_GENERATE_MIPMAP 0x8191
#endif

image_t		*gltextures;
int			numgltextures;
int			max_gltextures;
int			base_textureid;		// unused with glGenTextures, kept for symbol compatibility

static byte			 intensitytable[256];
static unsigned char gammatable[256];
static unsigned char skytable[256];		// gammatable with the exponent raised by GAMMA_SKY_EXTRA: the gamma of the it_sky images

cvar_t		*intensity;

unsigned	d_8to24table[256];

static qboolean GL_Upload8 (byte *data, int width, int height,  qboolean mipmap, qboolean is_sky );
static qboolean GL_Upload32 (unsigned *data, int width, int height,  qboolean mipmap);

// palette of the last 8-bit image uploaded with its own palette (GL_Upload8Own)
unsigned	own_palette_rgba[256];

// state of the image being loaded
char		gl_loading_name[64];	// its name as the caller gave it to GL_FindImage

// the largest texture the upload functions produce. 256 for everything the original loaders
// (LoadTGA, LoadPCX) decode, as in retail; GL_FindImage raises it while it uploads an image GL_DecodeImage decoded.
// Above 256x256 the scratch buffers of the upload functions come from the heap (the stack arrays stay for the common case).
#define	UPLOAD_STACK_TEXELS	(256*256)
static int gl_upload_cap = 256;

// community-patch parity: images of any size and non-power-of-two. GL_LoadPic decides per upload:
// gl_upload_decoded  the pixels came from GL_DecodeImage (a PNG / JPEG); set by GL_LoadDecoded
// gl_upload_hires    the file came from the hires/ overlay; set by GL_FindImage
// gl_upload_modern   this upload may exceed 256 (cap GL_DecodedCap): everything except an original-format 2D pic (it_pic) at its
//                    original name. Stock pics exceed 256 (pics/conback.tga 640x480, logo.tga 512x512, ...) and keep retail's
//                    power-of-two rescale and 256 cap; every other image, stock or not, is uploaded at its own size
// gl_upload_npot     upload at the image's own size (gl_pow2 0, GL 2.0): modern uploads only
static int gl_upload_decoded, gl_upload_hires, gl_upload_modern, gl_upload_npot;
// the tables GL_LightScaleTexture runs over an image whose .props leaves `texture scale` auto, as the community patch picks them
typedef enum
{
	LIGHT_CLASS_DEFAULT,	// intensity and gamma; gamma only when not mipmapped
	LIGHT_CLASS_NONE,		// one of the unscaled_pics: neither table
	LIGHT_CLASS_SPRITE,		// an it_sprite image (sprite frames, player and MDX skins): gamma only
	LIGHT_CLASS_SKY			// an it_sky image (the sky faces, and the effect pictures loaded as it_sky): skytable only
} lightclass_t;

static lightclass_t gl_upload_lightclass;	// the image being uploaded; GL_LightClass

// the console fonts, console background, and KPX embedded banner art, uploaded as they are
static const char *const unscaled_pics[] = {
	"pics/conchars.tga", "pics/conchars3.tga", "pics/conchars_high_11x11.tga", "pics/conback.tga",
	"pics/kpx_autobal_red.tga", "pics/kpx_autobal_gold.tga", "pics/kpx_autobal_blue.tga", "pics/kpx_autobal_hdr.tga"
};
static int gl_upload_maxsize;	// defined with GL_LightScaleTexture

static lightclass_t GL_LightClass (const image_t *image)
{
	int		i;

	if (!image)
		return LIGHT_CLASS_DEFAULT;
	if (image->type == it_sky)
		return LIGHT_CLASS_SKY;
	if (image->type == it_sprite)
		return LIGHT_CLASS_SPRITE;
	if (image->type == it_pic)
	{
		if (Q_strncasecmp ((char *)image->name, "pics/kpx_cd_", 12) == 0
			|| Q_strncasecmp ((char *)image->name, "pics/kpx_vote_", 14) == 0)
			return LIGHT_CLASS_NONE;
		for (i = 0 ; i < (int)(sizeof(unscaled_pics) / sizeof(unscaled_pics[0])) ; i++)
			if (!Q_stricmp ((char *)image->name, (char *)unscaled_pics[i]))
				return LIGHT_CLASS_NONE;
	}
	return LIGHT_CLASS_DEFAULT;
}
// texture clarity: set by GL_FindImage_ for the one image it loads. scope: 0 off, 1 the default scope (only an original-format
// image: not decoded, not hires), 2 the image's own .props asked for it (any image). The strengths are the cvars' unless the .props wrote them.
static int gl_upload_clarity_scope;
static float gl_upload_clarity, gl_upload_clarity_sharpen, gl_upload_clarity_radius;
static int GL_DecodedCap (void);
static image_t *gl_upload_target;
static int gl_evicted_wall_count;
cvar_t	*gl_pow2;

/* Bounded CPU RGBA LRU cache for player/armor/hand skins & pics to eliminate mid-combat glGetTexImage stalls */
#define GL_CPUCACHE_SLOTS		32
#define GL_CPUCACHE_MAX_BYTES	(12u * 1024u * 1024u)
#define GL_CPUCACHE_MAX_SINGLE	(1024u * 1024u)

typedef struct
{
	int				used;
	int				texnum;
	int				regseq;
	int				w, h;
	unsigned int	stamp;
	size_t			bytes;
	byte			*rgba;
} gl_cpucache_entry_t;

static gl_cpucache_entry_t	gl_cpucache[GL_CPUCACHE_SLOTS];
static size_t				gl_cpucache_total;
static unsigned int			gl_cpucache_clock;

static void GL_CpuCacheEvictSlot (int idx)
{
	if (!gl_cpucache[idx].used)
		return;
	if (gl_cpucache[idx].rgba)
		free (gl_cpucache[idx].rgba);
	if (gl_cpucache_total >= gl_cpucache[idx].bytes)
		gl_cpucache_total -= gl_cpucache[idx].bytes;
	else
		gl_cpucache_total = 0;
	memset (&gl_cpucache[idx], 0, sizeof(gl_cpucache[idx]));
}

static void GL_CpuCacheClear (void)
{
	int i;
	for (i = 0; i < GL_CPUCACHE_SLOTS; i++)
		GL_CpuCacheEvictSlot (i);
	gl_cpucache_total = 0;
	gl_cpucache_clock = 0;
}

static void GL_CpuCachePrune (void)
{
	int i;
	for (i = 0; i < GL_CPUCACHE_SLOTS; i++)
	{
		if (gl_cpucache[i].used && gl_cpucache[i].regseq != registration_sequence)
			GL_CpuCacheEvictSlot (i);
	}
}

static void GL_CpuCacheDropTex (int texnum)
{
	int i;
	if (texnum <= 0)
		return;
	for (i = 0; i < GL_CPUCACHE_SLOTS; i++)
	{
		if (gl_cpucache[i].used && gl_cpucache[i].texnum == texnum)
			GL_CpuCacheEvictSlot (i);
	}
}

static void GL_CpuCachePut (int texnum, int regseq, const byte *rgba, int w, int h)
{
	size_t	bytes;
	int		i, slot = -1;
	byte	*copy;

	if (texnum <= 0 || !rgba || w <= 0 || h <= 0)
		return;
	bytes = (size_t)w * (size_t)h * 4u;
	if (bytes == 0 || bytes > GL_CPUCACHE_MAX_SINGLE)
		return;

	for (i = 0; i < GL_CPUCACHE_SLOTS; i++)
	{
		if (gl_cpucache[i].used && gl_cpucache[i].texnum == texnum)
		{
			GL_CpuCacheEvictSlot (i);
			slot = i;
			break;
		}
	}

	while (gl_cpucache_total + bytes > GL_CPUCACHE_MAX_BYTES)
	{
		int oldest = -1;
		for (i = 0; i < GL_CPUCACHE_SLOTS; i++)
		{
			if (!gl_cpucache[i].used)
				continue;
			if (oldest < 0 || gl_cpucache[i].stamp < gl_cpucache[oldest].stamp)
				oldest = i;
		}
		if (oldest < 0)
			break;
		GL_CpuCacheEvictSlot (oldest);
	}

	if (slot < 0)
	{
		for (i = 0; i < GL_CPUCACHE_SLOTS; i++)
		{
			if (!gl_cpucache[i].used)
			{
				slot = i;
				break;
			}
		}
	}
	if (slot < 0)
	{
		int oldest = 0;
		for (i = 1; i < GL_CPUCACHE_SLOTS; i++)
			if (gl_cpucache[i].stamp < gl_cpucache[oldest].stamp)
				oldest = i;
		GL_CpuCacheEvictSlot (oldest);
		slot = oldest;
	}

	copy = (byte *)malloc (bytes);
	if (!copy)
		return;
	memcpy (copy, rgba, bytes);
	gl_cpucache[slot].used = 1;
	gl_cpucache[slot].texnum = texnum;
	gl_cpucache[slot].regseq = regseq;
	gl_cpucache[slot].w = w;
	gl_cpucache[slot].h = h;
	gl_cpucache[slot].stamp = ++gl_cpucache_clock;
	gl_cpucache[slot].bytes = bytes;
	gl_cpucache[slot].rgba = copy;
	gl_cpucache_total += bytes;
}

static byte *GL_CpuCacheGet (int texnum, int regseq, int *out_w, int *out_h)
{
	int		i;
	byte	*copy;

	if (texnum <= 0)
		return NULL;
	for (i = 0; i < GL_CPUCACHE_SLOTS; i++)
	{
		if (gl_cpucache[i].used && gl_cpucache[i].texnum == texnum && gl_cpucache[i].regseq == regseq)
		{
			copy = (byte *)malloc (gl_cpucache[i].bytes);
			if (!copy)
				return NULL;
			memcpy (copy, gl_cpucache[i].rgba, gl_cpucache[i].bytes);
			gl_cpucache[i].stamp = ++gl_cpucache_clock;
			*out_w = gl_cpucache[i].w;
			*out_h = gl_cpucache[i].h;
			return copy;
		}
	}
	return NULL;
}

// in place, to max(1, w/2) x max(1, h/2), a 2x2 box with the last row / column repeated (GL_MipMap needs even sizes)
static void GL_MipMapNPOT (byte *in, int w, int h)
{
	int		nw = w > 1 ? w >> 1 : 1, nh = h > 1 ? h >> 1 : 1;
	int		x, y, c, x0, x1, y0, y1;
	byte	*out = in;

	for (y = 0 ; y < nh ; y++)
	{
		y0 = y * 2 < h ? y * 2 : h - 1;
		y1 = y0 + 1 < h ? y0 + 1 : h - 1;
		for (x = 0 ; x < nw ; x++, out += 4)
		{
			x0 = x * 2 < w ? x * 2 : w - 1;
			x1 = x0 + 1 < w ? x0 + 1 : w - 1;
			for (c = 0 ; c < 4 ; c++)
				out[c] = (in[(y0*w+x0)*4+c] + in[(y0*w+x1)*4+c] + in[(y1*w+x0)*4+c] + in[(y1*w+x1)*4+c]) >> 2;
		}
	}
}

// sets the upload mode for one GL_LoadPic; returns the cap to restore afterwards
static int GL_BeginUpload (image_t *image, int width, int height)
{
	int		oldcap = gl_upload_cap;
	imagetype_t	type = image->type;

	gl_upload_target = image;
	gl_upload_lightclass = GL_LightClass (image);
	gl_upload_modern = gl_upload_decoded || gl_upload_hires || type != it_pic
		|| (image && (Q_strncasecmp (image->name, "pics/kpx_autobal_", 17) == 0
			|| Q_strncasecmp (image->name, "pics/kpx_cd_", 12) == 0
			|| Q_strncasecmp (image->name, "pics/kpx_vote_", 14) == 0));	// stock images above 256 / NPOT at full size too (patch parity)
	if (gl_upload_modern && !gl_upload_maxsize && !gl_upload_decoded)
		gl_upload_cap = GL_DecodedCap ();		// GL_LoadDecoded sets the cap of a decoded image itself
	gl_upload_npot = gl_upload_modern && gl_pow2 && !gl_pow2->value && glcaps.version_major >= 2;
	return oldcap;
}

static void GL_EndUpload (int oldcap)
{
	gl_upload_cap = oldcap;
	gl_upload_modern = gl_upload_npot = 0;
	gl_upload_lightclass = LIGHT_CLASS_DEFAULT;
	gl_upload_target = NULL;
}


int		gl_solid_format = 3;
int		gl_alpha_format = 4;

int		gl_filter_min = GL_LINEAR_MIPMAP_NEAREST;
int		gl_filter_max = GL_LINEAR;

void GL_EnableMultitexture( qboolean enable )
{
	if ( !qglSelectTextureSGIS )
		return;

	if ( enable )
	{
		GL_SelectTexture( GL_TEXTURE1_SGIS );
		qglEnable( GL_TEXTURE_2D );
		GL_TexEnv( GL_REPLACE );
	}
	else
	{
		GL_SelectTexture( GL_TEXTURE1_SGIS );
		qglDisable( GL_TEXTURE_2D );
		GL_TexEnv( GL_REPLACE );
	}
	GL_SelectTexture( GL_TEXTURE0_SGIS );
	GL_TexEnv( GL_REPLACE );
}

void GL_SelectTexture( GLenum texture )
{
	int tmu;

	if ( !qglSelectTextureSGIS )
		return;

	if ( texture == GL_TEXTURE0_SGIS )
		tmu = 0;
	else
		tmu = 1;

	if ( tmu == gl_state.currenttmu )
		return;

	gl_state.currenttmu = tmu;

	if ( tmu == 0 )
		qglSelectTextureSGIS( GL_TEXTURE0_SGIS );
	else
		qglSelectTextureSGIS( GL_TEXTURE1_SGIS );
}

static int gl_texenv_lastmodes[2] = { -1, -1 };

void GL_ResetTexEnv( void )
{
	gl_texenv_lastmodes[0] = -1;
	gl_texenv_lastmodes[1] = -1;
}

void GL_TexEnv( GLenum mode )
{
	if ( mode != gl_texenv_lastmodes[gl_state.currenttmu] )
	{
		qglTexEnvf( GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, mode );
		gl_texenv_lastmodes[gl_state.currenttmu] = mode;
	}
}

void GL_Bind (int texnum)
{
	if (gl_nobind->value && draw_chars)		// performance evaluation option
		texnum = draw_chars->texnum;
	if ( gl_state.currenttextures[gl_state.currenttmu] == texnum)
		return;
	gl_state.currenttextures[gl_state.currenttmu] = texnum;
	qglBindTexture (GL_TEXTURE_2D, texnum);
}

void GL_MBind( GLenum target, int texnum )
{
	GL_SelectTexture( target );
	if ( target == GL_TEXTURE0_SGIS )
	{
		if ( gl_state.currenttextures[0] == texnum )
			return;
	}
	else
	{
		if ( gl_state.currenttextures[1] == texnum )
			return;
	}
	GL_Bind( texnum );
}

typedef struct
{
	char *name;
	int	minimize, maximize;
} glmode_t;

glmode_t modes[] = {
	{"GL_NEAREST", GL_NEAREST, GL_NEAREST},
	{"GL_LINEAR", GL_LINEAR, GL_LINEAR},
	{"GL_NEAREST_MIPMAP_NEAREST", GL_NEAREST_MIPMAP_NEAREST, GL_NEAREST},
	{"GL_LINEAR_MIPMAP_NEAREST", GL_LINEAR_MIPMAP_NEAREST, GL_LINEAR},
	{"GL_NEAREST_MIPMAP_LINEAR", GL_NEAREST_MIPMAP_LINEAR, GL_NEAREST},
	{"GL_LINEAR_MIPMAP_LINEAR", GL_LINEAR_MIPMAP_LINEAR, GL_LINEAR}
};

#define NUM_GL_MODES (sizeof(modes) / sizeof (glmode_t))


/*
===============
GL_SetAnisotropy

Sets the anisotropic filtering level of the bound texture from its filters: gl_anisotropy (1 = off) when
both blend texels, off when either takes the nearest texel (with anisotropy above 1 a driver may use a filter
of its own instead of a nearest one).
===============
*/
static float GL_AnisoForFilter (int min, int mag)
{
	float a = 1.0f;

	if (!glcaps.max_anisotropy)
		return 1.0f;
	if (mag == GL_LINEAR && (min == GL_LINEAR || min == GL_LINEAR_MIPMAP_NEAREST || min == GL_LINEAR_MIPMAP_LINEAR))
	{
		a = gl_anisotropy->value;
		if (a < 1.0f)
			a = 1.0f;
		if (a > glcaps.max_anisotropy)
			a = glcaps.max_anisotropy;
	}
	return a;
}

static void GL_SetAnisotropyForFilter (int min, int mag, image_t *image)
{
	float a;

	if (!glcaps.max_anisotropy)
		return;
	a = GL_AnisoForFilter (min, mag);
	if (image && image->aniso_applied == a)
		return;
	qglTexParameterf (GL_TEXTURE_2D, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY_EXT */, a);
	if (image)
		image->aniso_applied = a;
}

// the bound texture's filters and the anisotropy they allow
static void GL_SetFilter (int min, int mag)
{
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
	GL_SetAnisotropyForFilter (min, mag, gl_upload_target);
}

// the bound image's filters: its own fixed ones, else gl_texturemode; an image with one level only gets no mipmap filter
// (a fixed one is of the NEAREST family, so GL_NEAREST; gl_texturemode's is its magnification filter without mipmaps)
static void GL_ImageFilters (const image_t *image, int *out_min, int *out_mag)
{
	int		min = image->filter_min ? image->filter_min : gl_filter_min;
	int		mag = image->filter_mag ? image->filter_mag : gl_filter_max;

	if (image->single_level)
		min = image->filter_min ? GL_NEAREST : gl_filter_max;
	*out_min = min;
	*out_mag = mag;
}

static void GL_SetImageFilter (image_t *image)
{
	int		min, mag;

	GL_ImageFilters (image, &min, &mag);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag);
	GL_SetAnisotropyForFilter (min, mag, image);
}

void GL_UpdateAnisotropy (void)
{
	int		i;
	image_t	*glt;

	gl_anisotropy->modified = false;
	if (!glcaps.max_anisotropy)
		return;
	for (i=0, glt=gltextures ; i<numgltextures ; i++, glt++)
	{
		if (glt->texnum > 0 && glt->type != it_pic && glt->type != it_sky && !glt->rc_evicted_2d
			&& !glt->pending && (!r_notexture || glt == r_notexture || glt->texnum != r_notexture->texnum))
		{
			int		min, mag;
			float	want;

			GL_ImageFilters (glt, &min, &mag);
			want = GL_AnisoForFilter (min, mag);
			if (glt->aniso_applied != want)
			{
				GL_Bind (glt->texnum);
				qglTexParameterf (GL_TEXTURE_2D, 0x84FE /* GL_TEXTURE_MAX_ANISOTROPY_EXT */, want);
				glt->aniso_applied = want;
			}
		}
	}
	RC_UpdateTexParams ();
}

/*
===============
GL_TextureMode
===============
*/
void GL_TextureMode (char *modename)
{
	int		mode, index;
	image_t	*image;

	for (mode = 0 ; mode < NUM_GL_MODES ; mode++)
		if (!Q_stricmp (modes[mode].name, modename))
			break;

	if (mode == NUM_GL_MODES)
	{
		R_Printf (PRINT_ALL, "bad filter name\n");
		return;
	}

	gl_filter_min = modes[mode].minimize;
	gl_filter_max = modes[mode].maximize;

	// re-filter every mipmapped texture; an image with its own fixed filter keeps it
	for (index = 0, image = gltextures ; index < numgltextures ; index++, image++)
	{
		if (image->texnum <= 0 || image->type == it_pic || image->type == it_sky || image->rc_evicted_2d
			|| image->pending || (r_notexture && image != r_notexture && image->texnum == r_notexture->texnum))
			continue;
		GL_Bind (image->texnum);
		GL_SetImageFilter (image);
	}
	RC_UpdateTexParams ();
}

/*
===============
GL_ImageList_f
===============
*/
void GL_ImageList_f (void)
{
	int		index, texels;
	image_t	*image;
	char	*letter;

	RLOGF (LA_MODEL, LL_INFO, "------------------\n");	// a plain print would be taken for an init ruler (debug)
	texels = 0;

	for (index = 0, image = gltextures ; index < numgltextures ; index++, image++)
	{
		if (image->texnum <= 0)
			continue;

		if (image->type == it_wall)		// walls: four bytes a texel, plus about a third for the mip levels
			texels = (int)(texels + image->upload_width * image->upload_height * 4 * 1.3);
		else
			texels += image->upload_width * image->upload_height;

		switch (image->type)
		{
		case it_skin:	letter = "M";	break;
		case it_kp_1:	letter = "S";	break;
		case it_wall:	letter = "W";	break;
		case it_pic:	letter = "P";	break;
		default:		letter = " ";	break;
		}
		R_Printf (PRINT_ALL, "%s %c %4i %4i : %s\n", letter, image->hires ? 'H' : ' ', image->upload_width, image->upload_height, image->name);
	}
	R_Printf (PRINT_ALL, "Total texel count (counting mipmaps aprox): %i\n", texels);
}


/*
=============================================================================

  scrap allocation

  Allocate all the little status bar obejcts into a single texture
  to crutch up inefficient hardware / drivers

=============================================================================
*/

#define	MAX_SCRAPS		1
#define	BLOCK_WIDTH		256
#define	BLOCK_HEIGHT	256

int			scrap_allocated[MAX_SCRAPS][BLOCK_WIDTH];
byte		scrap_texels[MAX_SCRAPS][BLOCK_WIDTH*BLOCK_HEIGHT];
qboolean	scrap_dirty;

// returns a texture number and the position inside it
int Scrap_AllocBlock (int w, int h, int *x, int *y)
{
	int		i, j;
	int		best, best2;
	int		texnum;

	for (texnum=0 ; texnum<MAX_SCRAPS ; texnum++)
	{
		best = BLOCK_HEIGHT;

		for (i=0 ; i<BLOCK_WIDTH-w ; i++)
		{
			best2 = 0;

			for (j=0 ; j<w ; j++)
			{
				if (scrap_allocated[texnum][i+j] >= best)
					break;
				if (scrap_allocated[texnum][i+j] > best2)
					best2 = scrap_allocated[texnum][i+j];
			}
			if (j == w)
			{	// this is a valid spot
				*x = i;
				*y = best = best2;
			}
		}

		if (best + h > BLOCK_HEIGHT)
			continue;

		for (i=0 ; i<w ; i++)
			scrap_allocated[texnum][*x + i] = best + h;

		return texnum;
	}

	return -1;
//	Sys_Error ("Scrap_AllocBlock: full");
}

int			scrap_uploads;
static GLuint	scrap_texnum;

static GLuint GL_ScrapTexNum (void)
{
	if (!scrap_texnum)
		qglGenTextures (1, &scrap_texnum);
	return scrap_texnum;
}

void Scrap_Upload (void)
{
	scrap_uploads++;
	GL_Bind (GL_ScrapTexNum ());
	GL_Upload8 (scrap_texels[0], BLOCK_WIDTH, BLOCK_HEIGHT, false, false );
	scrap_dirty = false;
}

/*
=================================================================

PCX LOADING

=================================================================
*/


/*
==============
LoadPCX
==============
*/
void LoadPCX (char *filename, byte **pic, byte **palette, int *width, int *height)
{
	byte	*filedata, *pixels, *rowstart;
	const byte	*packed, *end;
	pcx_t	*pcx;
	int		filelen, column, row, columns, rows, databyte, runlength;

	*pic = NULL;
	*palette = NULL;

	filelen = ri.FS_LoadFile (filename, (void **)&filedata);
	if (!filedata)
	{
		R_Printf (PRINT_DEVELOPER, "Bad pcx file %s\n", filename);
		return;
	}

	// the header, the palette in the last 768 bytes, and the packed rows between them
	pcx = (pcx_t *)filedata;
	if (filelen < (int)offsetof (pcx_t, data) + 768
		|| pcx->manufacturer != 0x0a || pcx->version != 5 || pcx->encoding != 1 || pcx->bits_per_pixel != 8
		|| pcx->xmax >= 640 || pcx->ymax >= 480)
	{
		R_Printf (PRINT_ALL, "Bad pcx file %s\n", filename);
		ri.FS_FreeFile (filedata);
		return;
	}

	columns = pcx->xmax + 1;
	rows = pcx->ymax + 1;
	pixels = malloc ((size_t)columns * rows);
	*palette = malloc (768);
	if (!pixels || !*palette)
	{
		R_Printf (PRINT_ALL, "WARNING: LoadPCX: out of memory loading %s\n", filename);
		free (pixels);
		free (*palette);
		*pic = NULL;
		*palette = NULL;
		ri.FS_FreeFile (filedata);
		return;
	}
	*pic = pixels;
	memcpy (*palette, filedata + filelen - 768, 768);
	if (width)
		*width = columns;
	if (height)
		*height = rows;

	// run-length decode: a byte with both top bits set gives a count (low 6 bits) for the byte that follows; a run
	// goes no further than the end of its row
	packed = &pcx->data;
	end = filedata + filelen - 768;
	for (row = 0, rowstart = pixels ; row < rows ; row++, rowstart += columns)
	{
		for (column = 0 ; column < columns ; )
		{
			if (packed >= end)
				goto malformed;
			databyte = *packed++;
			if ((databyte & 0xC0) == 0xC0)
			{
				runlength = databyte & 0x3F;
				if (packed >= end)
					goto malformed;
				databyte = *packed++;
			}
			else
				runlength = 1;
			while (runlength-- > 0 && column < columns)
				rowstart[column++] = databyte;
		}
	}

	ri.FS_FreeFile (filedata);
	return;

malformed:
	R_Printf (PRINT_DEVELOPER, "PCX file %s was malformed", filename);
	free (*pic);
	free (*palette);
	*pic = NULL;
	*palette = NULL;
	ri.FS_FreeFile (filedata);
}

/*
=========================================================

TARGA LOADING

=========================================================
*/

typedef struct _TargaHeader {
	unsigned char 	id_length, colormap_type, image_type;
	unsigned short	colormap_index, colormap_length;
	unsigned char	colormap_size;
	unsigned short	x_origin, y_origin, width, height;
	unsigned char	pixel_size, attributes;
} TargaHeader;

/*
=============
Files for the image loads

The load of an image (GL_ResolveImage and what it calls) runs on the main thread, or on the persistent loader thread of
gl_imgasync.c for the job it was given. On the thread there is no engine to ask: the files are the ones the main thread
read into the job, and what the load prints is kept in the job.
=============
*/
static _Thread_local gl_imgjob_t	*gl_tjob;		// the job this thread is loading, NULL on the main thread

// ri.FS_LoadFile, or the job's buffer of the file (valid until the job is freed)
static int GL_ReadFile (const char *path, void **buf)
{
	int		i;

	if (!gl_tjob)
		return ri.FS_LoadFile ((char *)path, buf);
	if (buf)
		*buf = NULL;
	for (i = 0 ; i < gl_tjob->nfiles ; i++)
		if (!strcmp (gl_tjob->files[i].path, path))
		{
			if (buf && gl_tjob->files[i].len >= 0)
				*buf = gl_tjob->files[i].data;
			return gl_tjob->files[i].len;
		}
	return -1;
}

static void GL_FreeFileBuf (void *buf)
{
	if (!gl_tjob)
		ri.FS_FreeFile (buf);
}

// ri.FS_FileGamedir
static int GL_FileRank (const char *path)
{
	int		i;

	if (!gl_tjob)
		return ri.FS_FileGamedir ((char *)path);
	for (i = 0 ; i < gl_tjob->nfiles ; i++)
		if (!strcmp (gl_tjob->files[i].path, path))
			return gl_tjob->files[i].rank;
	return -1;
}

// R_Printf, or a line for the job
static void GL_Printf (int level, const char *fmt, ...) KP_PRINTF (2, 3);
static void GL_Printf (int level, const char *fmt, ...)
{
	char		text[1024];
	gl_joblog_t	*log;
	va_list		args;

	va_start (args, fmt);
	if (!gl_tjob)
	{
		_vsnprintf (text, sizeof(text) - 1, fmt, args);
		text[sizeof(text) - 1] = 0;
		R_Printf (level, "%s", text);
	}
	else if (gl_tjob->nlogs < GLJ_LOGS)
	{
		log = &gl_tjob->logs[gl_tjob->nlogs++];
		log->level = level;
		_vsnprintf (log->text, sizeof(log->text) - 1, fmt, args);
		log->text[sizeof(log->text) - 1] = 0;
	}
	va_end (args);
}

// the cvar developer
static int GL_Developer (void)
{
	static cvar_t	*cvar;

	if (gl_tjob)
		return gl_tjob->developer;
	if (!cvar)
		cvar = ri.Cvar_Get ("developer", "0", 0);
	return cvar->value != 0;
}

// the load on the loader thread found a file it cannot read: it stops, and the main thread loads the image
static qboolean GL_LoadGaveUp (void)
{
	return gl_tjob && gl_tjob->failed;
}


/*
=============
LoadTGA
=============
*/
// a little-endian 16-bit value
static unsigned short TGA_Short (const byte *bytes)
{
	return (unsigned short)(bytes[0] | (bytes[1] << 8));
}

// one pixel from B, G, R (, A) source order to R, G, B, A; returns the next source pixel
static const byte *TGA_Pixel (const byte *src, int pixelbits, byte *rgba)
{
	rgba[0] = src[2];
	rgba[1] = src[1];
	rgba[2] = src[0];
	if (pixelbits == 32)
	{
		rgba[3] = src[3];
		return src + 4;
	}
	rgba[3] = 255;
	return src + 3;
}

enum { TGA_OK, TGA_BAD_TYPE, TGA_BAD_FORMAT, TGA_BAD_SIZE, TGA_SHORT, TGA_NOMEM };

// the largest width or height LoadTGA decodes (the PNG / JPEG decoder takes the same)
#define	TGA_MAX_DIM		8192

// the largest image of a player skin part that ended early, which is given back as all-zero pixels
#define	TGA_SHORT_MAX_BYTES		(16 * 1024 * 1024)

// reads the 18-byte header of the TGA file in filedata: TGA_OK for a type LoadTGA decodes, else what is wrong with it
// (*info: the image type of TGA_BAD_TYPE)
static int TGA_Header (const byte *filedata, int filelen, TargaHeader *header, unsigned *info)
{
	if (!filedata || filelen < 18)
		return TGA_SHORT;

	header->id_length = filedata[0];
	header->colormap_type = filedata[1];
	header->image_type = filedata[2];
	header->colormap_index = TGA_Short (filedata + 3);
	header->colormap_length = TGA_Short (filedata + 5);
	header->colormap_size = filedata[7];
	header->x_origin = TGA_Short (filedata + 8);
	header->y_origin = TGA_Short (filedata + 10);
	header->width = TGA_Short (filedata + 12);
	header->height = TGA_Short (filedata + 14);
	header->pixel_size = filedata[16];
	header->attributes = filedata[17];

	if (header->image_type != 2 && header->image_type != 10)
	{
		*info = header->image_type;
		return TGA_BAD_TYPE;
	}
	if (header->colormap_type != 0 || (header->pixel_size != 32 && header->pixel_size != 24))
		return TGA_BAD_FORMAT;
	if (!header->width || !header->height || header->width > TGA_MAX_DIM || header->height > TGA_MAX_DIM)
		return TGA_BAD_SIZE;
	return TGA_OK;
}

/*
Decodes the TGA file in filedata (type 2 or 10, 24 or 32 bits) into *pic, malloc'ed RGBA, top row first. The pixels are
allocated once the file is known to hold them (an image of run-length packets: to hold as many packets as its size needs, at
most 128 pixels each). A file that ends early (TGA_SHORT) gives no pixels, except that with zero_short the pixels are all zero,
with the size of its header (for at most TGA_SHORT_MAX_BYTES). It prints nothing and calls nothing of the engine's. *info: the
image type of TGA_BAD_TYPE, the byte count of TGA_NOMEM.
*/
static int TGA_Decode (const byte *filedata, int filelen, qboolean zero_short, byte **pic, int *width, int *height, unsigned *info)
{
	TargaHeader	header;
	byte		*pixels, *dest;
	const byte	*src, *end;
	int			status, columns, rows, row, column, packetcount, packetpixel, pixelbytes;
	size_t		size;
	byte		runcolor[4];

	*pic = NULL;
	*width = *height = 0;
	status = TGA_Header (filedata, filelen, &header, info);
	if (status == TGA_BAD_SIZE)
	{
		*width = header.width;
		*height = header.height;
	}
	if (status != TGA_OK)
		return status;
	src = filedata + 18;
	end = filedata + filelen;

	columns = header.width;
	rows = header.height;
	*width = columns;
	*height = rows;
	pixelbytes = header.pixel_size / 8;
	size = (size_t)columns * rows * 4;

	// the image id field, then the pixels, which the file must hold
	if (header.id_length > end - src)
	{
		if (zero_short && size <= TGA_SHORT_MAX_BYTES)
			*pic = calloc (1, size);
		return TGA_SHORT;
	}
	src += header.id_length;
	if (header.image_type == 2
		? (long long)(end - src) < (long long)pixelbytes * columns * rows
		: (long long)columns * rows > (long long)(end - src) * 32)
	{
		// a short file: a damaged install, or a player skin part that did not arrive whole
		if (zero_short && size <= TGA_SHORT_MAX_BYTES)
			*pic = calloc (1, size);
		return TGA_SHORT;
	}

	pixels = malloc (size);
	if (!pixels)
	{
		*info = (unsigned)size;
		return TGA_NOMEM;
	}
	*pic = pixels;

	if (header.image_type == 2)
	{
		// rows are stored bottom-up
		for (row = rows - 1 ; row >= 0 ; row--)
		{
			dest = pixels + (size_t)row * columns * 4;
			for (column = 0 ; column < columns ; column++, dest += 4)
				src = TGA_Pixel (src, header.pixel_size, dest);
		}
		return TGA_OK;
	}

	// run-length packets; a packet may continue on the next row up
	for (row = rows - 1 ; row >= 0 ; row--)
	{
		dest = pixels + (size_t)row * columns * 4;
		for (column = 0 ; column < columns ; )
		{
			int		packetheader, isrun;

			if (src >= end)
				goto truncated;
			packetheader = *src++;
			isrun = packetheader & 0x80;

			packetcount = 1 + (packetheader & 0x7f);
			if (isrun)
			{
				if (end - src < pixelbytes)
					goto truncated;
				src = TGA_Pixel (src, header.pixel_size, runcolor);
			}
			for (packetpixel = 0 ; packetpixel < packetcount ; packetpixel++)
			{
				if (isrun)
					memcpy (dest, runcolor, 4);
				else
				{
					if (end - src < pixelbytes)
						goto truncated;
					src = TGA_Pixel (src, header.pixel_size, dest);
				}
				dest += 4;
				if (++column == columns)
				{
					column = 0;
					if (row == 0)
						return TGA_OK;
					row--;
					dest = pixels + (size_t)row * columns * 4;
				}
			}
		}
	}
	return TGA_OK;

truncated:
	if (zero_short && size <= TGA_SHORT_MAX_BYTES)
		memset (pixels, 0, size);
	else
	{
		free (pixels);
		*pic = NULL;
	}
	return TGA_SHORT;
}

void LoadTGA (char *name, byte **pic, int *width, int *height)
{
	byte		*filedata;
	int			filelen, status, w, h, skinpart;
	unsigned	info = 0;
	char		skinpath[MAX_OSPATH];
	const char	*root;

	*pic = NULL;

	filelen = GL_ReadFile (name, (void **)&filedata);
	if (!filedata)
	{
		GL_Printf (PRINT_DEVELOPER, "Bad tga file %s\n", name);
		return;
	}
	skinpart = strstr (name, "legs_") || strstr (name, "body_") || strstr (name, "head_");
	status = TGA_Decode (filedata, filelen, skinpart, pic, &w, &h, &info);
	GL_FreeFileBuf (filedata);
	if (width)
		*width = w;
	if (height)
		*height = h;
	if (status == TGA_OK)
		return;

	if (gl_tjob)
	{
		// the main thread loads it, and says what is wrong with it
		gl_tjob->failed = 1;
		free (*pic);
		*pic = NULL;
		return;
	}

	switch (status)
	{
	case TGA_BAD_TYPE:
		R_Printf (PRINT_ALL, "WARNING: LoadTGA: unsupported targa image type %d in %s (only type 2 and 10 RGB supported)\n", (int)info, name);
		free (*pic);
		*pic = NULL;
		break;
	case TGA_BAD_FORMAT:
		R_Printf (PRINT_ALL, "WARNING: LoadTGA: unsupported targa format in %s (only 24 or 32 bit images without colormaps supported)\n", name);
		free (*pic);
		*pic = NULL;
		break;
	case TGA_BAD_SIZE:
		R_Printf (PRINT_ALL, "WARNING: LoadTGA: bad image size %ix%i in %s\n", w, h, name);
		free (*pic);
		*pic = NULL;
		break;
	case TGA_NOMEM:
		R_Printf (PRINT_ALL, "WARNING: LoadTGA: out of memory (%u bytes) loading %s\n", info, name);
		free (*pic);
		*pic = NULL;
		break;
	default:
		if (!skinpart)
		{
			R_Printf (PRINT_ALL, "WARNING: LoadTGA: corrupt or truncated tga file %s\n", name);
			free (*pic);
			*pic = NULL;
			break;
		}
		R_Printf (PRINT_ALL, "WARNING: LoadTGA: truncated player skin part %s; removing partial file\n", name);
		// remove the player skin part so that it is fetched again
		if (!strncmp (name, "players", 7))
		{
			root = Sys_HomeDir ();
			Com_sprintf (skinpath, sizeof(skinpath), "%s%smain/%s", root, root[0] ? "/" : "", name);
		}
		else
		{
			root = ri.FS_Gamedir ();
			Com_sprintf (skinpath, sizeof(skinpath), "%s/%s", root, name);
		}
		Sys_CasePath (skinpath, (int)strlen (root));
		remove (skinpath);
		break;
	}
}


/*
====================================================================

IMAGE FLOOD FILLING

====================================================================
*/


// writes raw RGBA texels to a file (debugging aid)
void GL_DumpImage (char *filename, byte *pixels, int width, int height)
{
	FILE	*file;

	file = fopen (filename, "wb");
	if (!file)
		return;
	fwrite (pixels, 4, width * height, file);
	fclose (file);
}

/*
=================
Mod_FloodFillSkin

Fill background pixels so mipmapping doesn't have haloes
=================
*/

typedef struct
{
	short		x, y;
} floodfill_t;

// must be a power of 2
#define FLOODFILL_FIFO_SIZE 0x1000
#define FLOODFILL_FIFO_MASK (FLOODFILL_FIFO_SIZE - 1)

#define FLOODFILL_STEP( off, dx, dy ) \
{ \
	if (pos[off] == fillcolor) \
	{ \
		pos[off] = 255; \
		fifo[inpt].x = x + (dx), fifo[inpt].y = y + (dy); \
		inpt = (inpt + 1) & FLOODFILL_FIFO_MASK; \
	} \
	else if (pos[off] != 255) fdc = pos[off]; \
}

void R_FloodFillSkin( byte *skin, int skinwidth, int skinheight )
{
	byte				fillcolor = *skin; // assume this is the pixel to fill
	floodfill_t			fifo[FLOODFILL_FIFO_SIZE];
	int					inpt = 0, outpt = 0;
	int					filledcolor = -1;
	int					i;

	if (filledcolor == -1)
	{
		filledcolor = 0;
		// attempt to find opaque black
		for (i = 0; i < 256; ++i)
			if (d_8to24table[i] == (255 << 0)) // alpha 1.0
			{
				filledcolor = i;
				break;
			}
	}

	// can't fill to filled color or to transparent color (used as visited marker)
	if ((fillcolor == filledcolor) || (fillcolor == 255))
	{
		//printf( "not filling skin from %d to %d\n", fillcolor, filledcolor );
		return;
	}

	fifo[inpt].x = 0, fifo[inpt].y = 0;
	inpt = (inpt + 1) & FLOODFILL_FIFO_MASK;

	while (outpt != inpt)
	{
		int			x = fifo[outpt].x, y = fifo[outpt].y;
		int			fdc = filledcolor;
		byte		*pos = &skin[x + skinwidth * y];

		outpt = (outpt + 1) & FLOODFILL_FIFO_MASK;

		if (x > 0)				FLOODFILL_STEP( -1, -1, 0 );
		if (x < skinwidth - 1)	FLOODFILL_STEP( 1, 1, 0 );
		if (y > 0)				FLOODFILL_STEP( -skinwidth, 0, -1 );
		if (y < skinheight - 1)	FLOODFILL_STEP( skinwidth, 0, 1 );
		skin[x + skinwidth * y] = fdc;
	}
}

//=======================================================


/*
================
GL_ResampleTexture
================
*/
void GL_ResampleTexture (unsigned *in, int inwidth, int inheight, unsigned *out,  int outwidth, int outheight)
{
	int		i, j;
	unsigned	*inrow, *inrow2;
	unsigned	frac, fracstep;
	unsigned	p1[4096], p2[4096];	// 4096 = the largest upload width (was 1024)
	byte		*pix1, *pix2, *pix3, *pix4;

	fracstep = inwidth*0x10000/outwidth;

	frac = fracstep>>2;
	for (i=0 ; i<outwidth ; i++)
	{
		p1[i] = 4*(frac>>16);
		frac += fracstep;
	}
	frac = 3*(fracstep>>2);
	for (i=0 ; i<outwidth ; i++)
	{
		p2[i] = 4*(frac>>16);
		frac += fracstep;
	}

	for (i=0 ; i<outheight ; i++, out += outwidth)
	{
		inrow = in + inwidth*(int)((i+0.25)*inheight/outheight);
		inrow2 = in + inwidth*(int)((i+0.75)*inheight/outheight);
		frac = fracstep >> 1;
		for (j=0 ; j<outwidth ; j++)
		{
			pix1 = (byte *)inrow + p1[j];
			pix2 = (byte *)inrow + p2[j];
			pix3 = (byte *)inrow2 + p1[j];
			pix4 = (byte *)inrow2 + p2[j];
			((byte *)(out+j))[0] = (pix1[0] + pix2[0] + pix3[0] + pix4[0])>>2;
			((byte *)(out+j))[1] = (pix1[1] + pix2[1] + pix3[1] + pix4[1])>>2;
			((byte *)(out+j))[2] = (pix1[2] + pix2[2] + pix3[2] + pix4[2])>>2;
			((byte *)(out+j))[3] = (pix1[3] + pix2[3] + pix3[3] + pix4[3])>>2;
		}
	}
}

/*
================
GL_LightScaleTexture

Scale up the pixel values in a texture to increase the
lighting range
================
*/
static int	gl_upload_raw;		// 1 = the texture being uploaded is data (glTF metallicRoughness), not colour: no gamma / intensity scaling
static int	gl_upload_single;	// set by the upload: only the first level was uploaded
static int	gl_upload_spec;		// the image gets a specular alpha channel (gl_test_specular): the upload rule of a world texture
static int	gl_upload_scale;	// the image's `texture scale`: 0 auto (by type, as 1999), 1 intensity + gamma, 2 gamma only, 3 raw
static int	gl_upload_maxsize;	// the image's `texture max size` (0: the default cap of its kind)

void GL_LightScaleTexture (unsigned *in, int inwidth, int inheight, qboolean only_gamma )
{
	if ( gl_upload_raw || gl_upload_scale == 3 || (!gl_upload_scale && gl_upload_lightclass == LIGHT_CLASS_NONE) )
		return;
	if ( gl_upload_lightclass == LIGHT_CLASS_SPRITE )
		only_gamma = 1;
	if ( gl_upload_scale == 1 )
		only_gamma = 0;
	else if ( gl_upload_scale == 2 )
		only_gamma = 1;
	if ( only_gamma )
	{
		int		i, c;
		byte	*p;
		const unsigned char	*table = (!gl_upload_scale && gl_upload_lightclass == LIGHT_CLASS_SKY) ? skytable : gammatable;

		p = (byte *)in;

		c = inwidth*inheight;
		for (i=0 ; i<c ; i++, p+=4)
		{
			p[0] = table[p[0]];
			p[1] = table[p[1]];
			p[2] = table[p[2]];
		}
	}
	else
	{
		int		i, c;
		byte	*p;

		p = (byte *)in;

		c = inwidth*inheight;
		for (i=0 ; i<c ; i++, p+=4)
		{
			p[0] = gammatable[intensitytable[p[0]]];
			p[1] = gammatable[intensitytable[p[1]]];
			p[2] = gammatable[intensitytable[p[2]]];
		}
	}
}

/*
================
GL_MipMap

Operates in place, quartering the size of the texture
================
*/
void GL_MipMap (byte *in, int width, int height)
{
	int		i, j;
	byte	*out;

	width <<=2;
	height >>= 1;
	out = in;
	for (i=0 ; i<height ; i++, in+=width)
	{
		for (j=0 ; j<width ; j+=8, out+=4, in+=8)
		{
			out[0] = (in[0] + in[4] + in[width+0] + in[width+4])>>2;
			out[1] = (in[1] + in[5] + in[width+1] + in[width+5])>>2;
			out[2] = (in[2] + in[6] + in[width+2] + in[width+6])>>2;
			out[3] = (in[3] + in[7] + in[width+3] + in[width+7])>>2;
		}
	}
}

int		upload_width, upload_height;


// the size an image of width x height is uploaded at; sets upload_width / upload_height
static void GL_UploadSize (int width, int height, qboolean mipmap, int *outwidth, int *outheight)
{
	int		scaled_width, scaled_height, maxsize;

	if (gl_upload_npot)
	{
		scaled_width = width;
		scaled_height = height;
	}
	else
	{
		for (scaled_width = 1 ; scaled_width < width ; scaled_width <<= 1)
			;
		if (gl_round_down->value && scaled_width > width && mipmap)
			scaled_width >>= 1;
		for (scaled_height = 1 ; scaled_height < height ; scaled_height <<= 1)
			;
		if (gl_round_down->value && scaled_height > height && mipmap)
			scaled_height >>= 1;
	}

	// let people sample down the world textures for speed
	if (mipmap)
	{
		scaled_width >>= (int)gl_picmip->value;
		scaled_height >>= (int)gl_picmip->value;
	}

	if (scaled_width > gl_upload_cap)
		scaled_width = gl_upload_cap;
	if (scaled_height > gl_upload_cap)
		scaled_height = gl_upload_cap;

	// gl_maxtexsize limits mipmapped images loaded from TGA / PCX files, keeping the aspect
	if (mipmap && !gl_upload_decoded && !gl_upload_hires && !gl_upload_maxsize && gl_maxtexsize)
	{
		maxsize = (int)gl_maxtexsize->value;
		if (scaled_width > maxsize)
		{
			scaled_height = scaled_height * maxsize / scaled_width;
			scaled_width = maxsize;
		}
		if (scaled_height > maxsize)
		{
			scaled_width = scaled_width * maxsize / scaled_height;
			scaled_height = maxsize;
		}
	}

	if (scaled_width < 1)
		scaled_width = 1;
	if (scaled_height < 1)
		scaled_height = 1;

	upload_width = *outwidth = scaled_width;
	upload_height = *outheight = scaled_height;
}

// scratch for an upload of width x height: the caller's fixed buffer when it is big enough, else a heap block
// (returned, for the caller to free) holding the RGBA texels
static byte *GL_UploadScratch (int width, int height, unsigned *fixed, unsigned **scaled)
{
	byte	*heap;

	*scaled = fixed;
	if (width * height <= UPLOAD_STACK_TEXELS)
		return NULL;

	if (width > gl_upload_cap || height > gl_upload_cap || gl_upload_cap <= 256)
		ri.Sys_Error (ERR_DROP, "GL_Upload32: too big");
	heap = malloc ((size_t)width * height * 4);
	if (!heap)
		ri.Sys_Error (ERR_DROP, "GL_Upload32: out of memory for a %ix%i texture", width, height);
	*scaled = (unsigned *)heap;
	return heap;
}

// the internal format: gl_alpha_format if any texel is not opaque
static int GL_UploadSamples (const unsigned *data, int count)
{
	const byte	*scan = (const byte *)data + 3;
	int			texelindex;

	for (texelindex = 0 ; texelindex < count ; texelindex++, scan += 4)
		if (*scan != 255)
			return gl_alpha_format;
	return gl_solid_format;
}

// In an image with alpha, a fully transparent texel takes the colour of an opaque neighbour (above, below, left, right: the
// first one found), so the filtering does not blend its own, usually black, colour into the edge. The community patch does
// this for images smaller than 256 x 256 only; here it is every size, so large hires textures have no dark fringes either
static void GL_BleedAlpha (unsigned *data, int width, int height, int samples)
{
	byte	*texels = (byte *)data;
	int		count = width * height, texelindex, source;

	if (samples != gl_alpha_format)
		return;
	for (texelindex = 0 ; texelindex < count ; texelindex++)
	{
		if (texels[texelindex * 4 + 3])
			continue;
		if (texelindex >= width && texels[(texelindex - width) * 4 + 3])
			source = texelindex - width;
		else if (texelindex + width < count && texels[(texelindex + width) * 4 + 3])
			source = texelindex + width;
		else if (texelindex > 0 && texels[(texelindex - 1) * 4 + 3])
			source = texelindex - 1;
		else if (texelindex + 1 < count && texels[(texelindex + 1) * 4 + 3])
			source = texelindex + 1;
		else
			continue;
		memcpy (texels + texelindex * 4, texels + source * 4, 3);
	}
}

// one mip level
static void GL_UploadLevel (int level, unsigned *texels, int width, int height, int samples)
{
	qglTexImage2D (GL_TEXTURE_2D, level, samples, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
}

// whether the texture's edges are transparent all round: at each pair of opposite edge texels (top and bottom,
// then left and right) at least one has an alpha under 32, except for (width + height) / 16 pairs
static qboolean GL_AlphaBorder (const unsigned *data, int width, int height)
{
	const byte	*alpha = (const byte *)data + 3;
	int			budget = (width + height) >> 4, x, y;

	for (x = 0; x < width; x++)
		if (alpha[x * 4] >= 32 && alpha[((height - 1) * width + x) * 4] >= 32 && --budget < 0)
			return false;
	for (y = 0; y < height; y++)
		if (alpha[y * width * 4] >= 32 && alpha[(y * width + width - 1) * 4] >= 32 && --budget < 0)
			return false;
	return true;
}

/*
===============
GL_UploadAlphaWall

The upload of an alpha-tested world texture: its first level only, sized and light-scaled as a
world texture, sampled with a nearest minification filter.
===============
*/
qboolean GL_UploadAlphaWall (unsigned *data, int width, int height, image_t *image)
{
	unsigned	fixed[UPLOAD_STACK_TEXELS];
	unsigned	*scaled;
	byte		*heap;
	int			scaled_width, scaled_height, samples;

	GL_UploadSize (width, height, true, &scaled_width, &scaled_height);
	heap = GL_UploadScratch (scaled_width, scaled_height, fixed, &scaled);
	samples = GL_UploadSamples (data, width * height);
	if (image)
		image->alpha_border = samples == gl_alpha_format && GL_AlphaBorder (data, width, height);

	if (scaled_width == width && scaled_height == height)
	{
		memcpy (scaled, data, (size_t)width * height * 4);
		GL_BleedAlpha (scaled, scaled_width, scaled_height, samples);
	}
	else if (samples == gl_alpha_format)
	{
		unsigned	*bled = (unsigned *)malloc ((size_t)width * height * 4);

		if (bled)
		{
			memcpy (bled, data, (size_t)width * height * 4);
			GL_BleedAlpha (bled, width, height, samples);
			GL_ResampleTexture (bled, width, height, scaled, scaled_width, scaled_height);
			free (bled);
		}
		else
			GL_ResampleTexture (data, width, height, scaled, scaled_width, scaled_height);
	}
	else
		GL_ResampleTexture (data, width, height, scaled, scaled_width, scaled_height);

	GL_LightScaleTexture (scaled, scaled_width, scaled_height, false);
	if (image && !image->pbr && !image->scrap
		&& r_worldfast && r_worldfast->value && r_worldtexarray && r_worldtexarray->value
		&& scaled_width <= 1024 && scaled_height <= 1024)
	{
		free (image->rc_cpu_rgba);
		image->rc_cpu_rgba = (byte *)malloc ((size_t)scaled_width * (size_t)scaled_height * 4u);
		if (image->rc_cpu_rgba)
		{
			memcpy (image->rc_cpu_rgba, scaled, (size_t)scaled_width * (size_t)scaled_height * 4u);
			image->rc_cpu_w = scaled_width;
			image->rc_cpu_h = scaled_height;
		}
	}
	GL_UploadLevel (0, scaled, scaled_width, scaled_height, samples);

	if (heap)
		free (heap);

	gl_upload_single = true;
	GL_SetFilter (GL_NEAREST, gl_filter_max);
	if (image)
		image->filter_min = GL_NEAREST;		// kept when gl_texturemode changes

	return samples == gl_alpha_format;
}

// the clarity filter on the texels about to be scaled for light (mipmaps are built from the filtered level)
static void GL_UploadClarity (unsigned *texels, int w, int h)
{
	if (gl_upload_clarity_scope == 1 && (gl_upload_decoded || gl_upload_hires))
		return;
	GL_ClarityTexture ((unsigned char *)texels, w, h, gl_upload_clarity, gl_upload_clarity_sharpen, gl_upload_clarity_radius, gl_clarity_limit);
}

/*
===============
GL_Upload32

Returns has_alpha
===============
*/
static qboolean GL_Upload32 (unsigned *data, int width, int height, qboolean mipmap)
{
	unsigned	fixed[UPLOAD_STACK_TEXELS];
	unsigned	*scaled;
	byte		*heap, *texel;
	int			scaled_width, scaled_height, samples, level, texelindex, texelcount, brightest;
	qboolean	use_hw_mip = false;

	GL_UploadSize (width, height, mipmap, &scaled_width, &scaled_height);
	heap = GL_UploadScratch (scaled_width, scaled_height, fixed, &scaled);
	samples = GL_UploadSamples (data, width * height);

	if (scaled_width == width && scaled_height == height)
	{
		memcpy (scaled, data, (size_t)width * height * 4);
		GL_BleedAlpha (scaled, scaled_width, scaled_height, samples);
	}
	else if (samples == gl_alpha_format)
	{
		unsigned	*bled = (unsigned *)malloc ((size_t)width * height * 4);

		if (bled)
		{
			memcpy (bled, data, (size_t)width * height * 4);
			GL_BleedAlpha (bled, width, height, samples);
			GL_ResampleTexture (bled, width, height, scaled, scaled_width, scaled_height);
			free (bled);
		}
		else
			GL_ResampleTexture (data, width, height, scaled, scaled_width, scaled_height);
	}
	else
		GL_ResampleTexture (data, width, height, scaled, scaled_width, scaled_height);

	// specular test: an opaque world texture gets an alpha channel from its brightness
	if (gl_test_specular && gl_test_specular->value && gl_upload_spec && samples == gl_solid_format)
	{
		texelcount = scaled_width * scaled_height;
		for (texelindex = 0, texel = (byte *)scaled ; texelindex < texelcount ; texelindex++, texel += 4)
		{
			brightest = texel[0];
			if (texel[1] > brightest)
				brightest = texel[1];
			if (texel[2] > brightest)
				brightest = texel[2];
			brightest = (int)(brightest * brightest * 0.0625f);
			texel[3] = brightest > 255 ? 255 : brightest;
		}
		samples = gl_alpha_format;
	}

	if (gl_upload_clarity_scope)
		GL_UploadClarity (scaled, scaled_width, scaled_height);

	GL_LightScaleTexture (scaled, scaled_width, scaled_height, !mipmap);

	if (gl_upload_target && !gl_upload_target->pbr && !gl_upload_target->scrap)
	{
		if ((gl_upload_target->type == it_wall || (int)gl_upload_target->type == IT_ALPHA_WALL)
			&& r_worldfast && r_worldfast->value && r_worldtexarray && r_worldtexarray->value
			&& scaled_width <= 1024 && scaled_height <= 1024)
		{
			free (gl_upload_target->rc_cpu_rgba);
			gl_upload_target->rc_cpu_rgba = (byte *)malloc ((size_t)scaled_width * (size_t)scaled_height * 4u);
			if (gl_upload_target->rc_cpu_rgba)
			{
				memcpy (gl_upload_target->rc_cpu_rgba, scaled, (size_t)scaled_width * (size_t)scaled_height * 4u);
				gl_upload_target->rc_cpu_w = scaled_width;
				gl_upload_target->rc_cpu_h = scaled_height;
			}
		}
		else if (gl_upload_target->type == it_skin || gl_upload_target->type == it_sprite)
		{
			GL_CpuCachePut (gl_upload_target->texnum, gl_upload_target->registration_sequence,
				(const byte *)scaled, scaled_width, scaled_height);
		}
	}

	if (samples == gl_alpha_format && mipmap && qglMTexCoord2fSGIS && width > 8 && height > 8)
	{
		// an alpha texture gets a single level
		qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, scaled_width, scaled_height, 0, GL_RGBA, GL_UNSIGNED_BYTE, scaled);
		mipmap = false;
	}
	else
	{
		use_hw_mip = mipmap && gl_generatemipmap && gl_generatemipmap->value
			&& (glcaps.version_major > 1 || (glcaps.version_major == 1 && glcaps.version_minor >= 4));
		if (use_hw_mip)
			qglTexParameteri (GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_TRUE);
		GL_UploadLevel (0, scaled, scaled_width, scaled_height, samples);
		if (use_hw_mip)
			qglTexParameteri (GL_TEXTURE_2D, GL_GENERATE_MIPMAP, GL_FALSE);
	}

	if (mipmap && !use_hw_mip)
	{
		level = 0;
		while (scaled_width > 1 || scaled_height > 1)
		{
			if (gl_upload_npot && ((scaled_width & (scaled_width - 1)) || (scaled_height & (scaled_height - 1))))
				GL_MipMapNPOT ((byte *)scaled, scaled_width, scaled_height);
			else
				GL_MipMap ((byte *)scaled, scaled_width, scaled_height);
			scaled_width = scaled_width > 1 ? scaled_width >> 1 : 1;
			scaled_height = scaled_height > 1 ? scaled_height >> 1 : 1;
			level++;
			GL_UploadLevel (level, scaled, scaled_width, scaled_height, samples);
		}
	}

	if (heap)
		free (heap);

	gl_upload_single = !mipmap;
	if (mipmap)
		GL_SetFilter (gl_filter_min, gl_filter_max);
	else
	{
		qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, gl_filter_max);
		qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, gl_filter_max);
	}

	return samples == gl_alpha_format;
}

/*
===============
GL_Upload8

Returns has_alpha
===============
*/
/*
static qboolean IsPowerOf2( int value )
{
	int i = 1;


	while ( 1 )
	{
		if ( value == i )
			return true;
		if ( i > value )
			return false;
		i <<= 1;
	}
}
*/

#define	UPLOAD8_TEXELS	(512*256)

// the RGBA buffer for an 8-bit image: the fixed one, or (modern uploads only) a heap block
static unsigned *GL_Upload8Buffer (int width, int height, unsigned **heap)
{
	static unsigned	fixedrgba[UPLOAD8_TEXELS];

	*heap = NULL;
	if (width * height <= UPLOAD8_TEXELS)
		return fixedrgba;
	if (!gl_upload_modern)
		ri.Sys_Error (ERR_DROP, "GL_Upload8: too large");
	*heap = malloc ((size_t)width * height * 4);
	if (!*heap)
		ri.Sys_Error (ERR_DROP, "GL_Upload8: out of memory for a %ix%i image", width, height);
	return *heap;
}

// palette indices to RGBA; a transparent texel (255) takes the colour of an opaque neighbour so the filtering has no dark fringes
static void GL_Convert8 (const byte *data, int width, int height, const unsigned *table, unsigned *rgba)
{
	int		texelindex, texelcount, colorindex;

	texelcount = width * height;
	for (texelindex = 0 ; texelindex < texelcount ; texelindex++)
	{
		colorindex = data[texelindex];
		rgba[texelindex] = table[colorindex];
		if (colorindex != 255)
			continue;

		if (texelindex > width && data[texelindex - width] != 255)
			colorindex = data[texelindex - width];
		else if (texelindex < texelcount - width && data[texelindex + width] != 255)
			colorindex = data[texelindex + width];
		else if (texelindex > 0 && data[texelindex - 1] != 255)
			colorindex = data[texelindex - 1];
		else if (texelindex < texelcount - 1 && data[texelindex + 1] != 255)
			colorindex = data[texelindex + 1];
		else
			colorindex = 0;
		((byte *)&rgba[texelindex])[0] = ((const byte *)&table[colorindex])[0];
		((byte *)&rgba[texelindex])[1] = ((const byte *)&table[colorindex])[1];
		((byte *)&rgba[texelindex])[2] = ((const byte *)&table[colorindex])[2];
	}
}

static qboolean GL_Upload8 (byte *data, int width, int height, qboolean mipmap, qboolean is_sky)
{
	unsigned	*rgba, *heap;
	qboolean	has_alpha;

	rgba = GL_Upload8Buffer (width, height, &heap);
	GL_Convert8 (data, width, height, d_8to24table, rgba);
	has_alpha = GL_Upload32 (rgba, width, height, mipmap);
	if (heap)
		free (heap);
	return has_alpha;
}


qboolean GL_Upload8Own (byte *data, int width, int height, qboolean mipmap, qboolean is_sky, byte *palette)
{
	unsigned	*rgba, *heap;
	qboolean	has_alpha;
	int			entry;

	rgba = GL_Upload8Buffer (width, height, &heap);

	for (entry = 0 ; entry < 256 ; entry++)
		own_palette_rgba[entry] = (255u << 24) | palette[entry*3+0] | (palette[entry*3+1] << 8) | (palette[entry*3+2] << 16);
	own_palette_rgba[255] &= 0xffffff;		// 255 is transparent

	GL_Convert8 (data, width, height, own_palette_rgba, rgba);
	has_alpha = GL_Upload32 (rgba, width, height, mipmap);
	if (heap)
		free (heap);
	return has_alpha;
}


/*
================
GL_LoadPic

This is also used as an entry point for the generated r_notexture
================
*/
// a free image_t, named and typed for a new upload; caller is the function name used in the error
static image_t	*gl_upload_into;		// the image the next GL_NewImage fills in, once (a pending one that has loaded), else a free one

static image_t *GL_NewImage (char *caller, char *name, int width, int height, imagetype_t type)
{
	image_t	*image;
	int		slot;

	if (gl_upload_into)
	{
		slot = (int)(gl_upload_into - gltextures);
		gl_upload_into = NULL;
	}
	else
	{
		for (slot = 0, image = gltextures ; slot < numgltextures ; slot++, image++)
			if (!image->texnum)
				break;
		if (slot == numgltextures)
		{
			if (numgltextures == max_gltextures)
				ri.Sys_Error (ERR_DROP, "MAX_GLTEXTURES (%d)", max_gltextures);
			numgltextures++;
		}
	}
	image = &gltextures[slot];

	if (strlen (name) >= sizeof(image->name))
		ri.Sys_Error (ERR_DROP, "%s: \"%s\" is too long", caller, name);
	if (name != image->name)		// an image loaded on the loader thread comes back with its own name
		strcpy (image->name, name);
	image->registration_sequence = registration_sequence;
	image->filter_min = image->filter_mag = 0;
	image->single_level = false;
	image->alpha_border = false;
	image->pbr = 0;
	image->hires = false;
	image->levels = 0;
	image->lin_mean = 0;
	image->aniso_applied = 0.0f;
	image->rc_cpu_rgba = NULL;
	image->rc_cpu_w = image->rc_cpu_h = 0;
	image->rc_evicted_2d = false;
	image->pending = false;
	image->width = width;
	image->height = height;
	image->type = type;
	return image;
}

// the fields every texture upload sets
static void GL_UploadDone (image_t *image, qboolean has_alpha)
{
	image->has_alpha = has_alpha;
	image->single_level = gl_upload_single;
	image->upload_width = upload_width;		// after power of 2 and scales
	image->upload_height = upload_height;
	image->sl = 0;
	image->sh = 1;
	image->tl = 0;
	image->th = 1;
}

image_t *GL_LoadPic (char *name, byte *pic, int width, int height, imagetype_t type, int bits)
{
	image_t		*image;
	qboolean	mipmap, has_alpha;
	int			scrap_x, scrap_y, row, column, srcindex, block, savedcap;

	image = GL_NewImage ("Draw_LoadPic", name, width, height, type);

	if (type == it_skin && bits == 8)
		R_FloodFillSkin (pic, width, height);

	// small 8-bit pics go into the scrap
	if (type == it_pic && bits == 8 && width < 64 && height < 64)
	{
		block = Scrap_AllocBlock (width, height, &scrap_x, &scrap_y);
		if (block != -1)
		{
			scrap_dirty = true;
			for (row = 0, srcindex = 0 ; row < height ; row++)
				for (column = 0 ; column < width ; column++, srcindex++)
					scrap_texels[block][(scrap_y + row) * BLOCK_WIDTH + scrap_x + column] = pic[srcindex];
			image->texnum = (int)GL_ScrapTexNum ();
			image->scrap = true;
			image->has_alpha = true;
			image->sl = (scrap_x + 0.01) / (float)BLOCK_WIDTH;
			image->sh = (scrap_x + width - 0.01) / (float)BLOCK_WIDTH;
			image->tl = (scrap_y + 0.01) / (float)BLOCK_WIDTH;
			image->th = (scrap_y + height - 0.01) / (float)BLOCK_WIDTH;
			return image;
		}
	}

	{
		GLuint	tid = 0;

		qglGenTextures (1, &tid);
		image->scrap = false;
		image->texnum = (int)tid;
	}
	GL_Bind (image->texnum);

	mipmap = type != it_pic && type != it_sky;
	savedcap = GL_BeginUpload (image, width, height);
	if (bits == 8)
	{
		if (type == it_sprite)
			has_alpha = GL_Upload8 (pic, width, height, true, true);
		else
			has_alpha = GL_Upload8 (pic, width, height, mipmap, false);
	}
	else if ((int)type == IT_ALPHA_WALL)
		has_alpha = GL_UploadAlphaWall ((unsigned *)pic, width, height, image);
	else
		has_alpha = GL_Upload32 ((unsigned *)pic, width, height, mipmap);
	GL_EndUpload (savedcap);

	GL_UploadDone (image, has_alpha);
	return image;
}


/*
================
GL_RegisterRawRGBA

Refexport extension: registers (or retrieves by name) a 32-bit raw RGBA UI texture
with no gamma/intensity scaling, full decoded/NPOT size cap, and linear filtering.
Uses it_pic so GL_FreeUnusedImages never evicts it mid-session, while GL_FreeImages
and GL_ShutdownImages release it cleanly.
================
*/
image_t *GL_RegisterRawRGBA (const char *name, int width, int height, const byte *rgba, qboolean repeat)
{
	image_t	*image;
	int		i;
	int		saved_raw, saved_decoded, saved_cap;
	int		wrap_mode;

	if (!name || !name[0] || !rgba || width <= 0 || height <= 0)
		return NULL;
	if (strlen (name) >= sizeof(image->name))
		return NULL;

	for (i = 0, image = gltextures; i < numgltextures; i++, image++)
	{
		if (!image->registration_sequence)
			continue;
		if (image->type == it_pic && !image->pbr && !Q_stricmp (image->name, (char *)name))
		{
			image->registration_sequence = registration_sequence;
			return image;
		}
	}

	saved_raw = gl_upload_raw;
	saved_decoded = gl_upload_decoded;
	saved_cap = gl_upload_cap;

	gl_upload_raw = 1;
	gl_upload_decoded = 1;
	gl_upload_cap = GL_DecodedCap ();

	image = GL_LoadPic ((char *)name, (byte *)rgba, width, height, it_pic, 32);

	gl_upload_raw = saved_raw;
	gl_upload_decoded = saved_decoded;
	gl_upload_cap = saved_cap;

	if (image)
	{
		wrap_mode = repeat ? GL_REPEAT
			: ((glcaps.version_major > 1 || (glcaps.version_major == 1 && glcaps.version_minor >= 2))
				? 0x812F /* GL_CLAMP_TO_EDGE */ : GL_CLAMP);
		GL_Bind (image->texnum);
		qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, (GLfloat)wrap_mode);
		qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, (GLfloat)wrap_mode);
		qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	}
	return image;
}


image_t *GL_LoadPicPalette (char *name, byte *pic, int width, int height, imagetype_t type, int bits, byte *palette)
{
	image_t		*image;
	qboolean	has_alpha;
	int			savedcap;

	image = GL_NewImage ("Draw_LoadPicWithPalette", name, width, height, type);
	if (bits != 8)
		ri.Sys_Error (ERR_DROP, "Draw_LoadPicWithPalette: %s\n was loaded", name);

	{
		GLuint	tid = 0;

		qglGenTextures (1, &tid);
		image->scrap = false;
		image->texnum = (int)tid;
	}
	GL_Bind (image->texnum);

	savedcap = GL_BeginUpload (image, width, height);
	has_alpha = GL_Upload8Own (pic, width, height, type != it_pic && type != it_sky, type == it_sprite, palette);
	GL_EndUpload (savedcap);

	GL_UploadDone (image, has_alpha);
	return image;
}


/*
================
GL_LoadWal
================
*/
image_t *GL_LoadWal (char *name)
{
	miptex_t	*mt;
	int			width, height, ofs, len;
	image_t		*image;

	len = ri.FS_LoadFile (name, (void **)&mt);
	if (!mt)
	{
		R_Printf (PRINT_ALL, "GL_FindImage: can't load %s\n", name);
		return r_notexture;
	}

	// the header, and the first mip level inside the file
	if (len >= (int)sizeof(*mt))
	{
		width = LittleLong (mt->width);
		height = LittleLong (mt->height);
		ofs = LittleLong (mt->offsets[0]);
	}
	else
		width = height = ofs = 0;
	if (width < 1 || height < 1 || ofs < 0 || ofs > len || (long long)width * height > len - ofs)
	{
		R_Printf (PRINT_ALL, "GL_FindImage: bad wal file %s\n", name);
		ri.FS_FreeFile ((void *)mt);
		return r_notexture;
	}

	image = GL_LoadPic (name, (byte *)mt + ofs, width, height, it_wall, 8);

	ri.FS_FreeFile ((void *)mt);

	return image;
}

/*
===============
PNG / JPEG replacements
===============
*/

static int gl_decoded_cap = 0;

// Largest texture a decoded image may be uploaded at: the driver's limit, at most 4096
static int GL_DecodedCap (void)
{
	if (!gl_decoded_cap)
	{
		qglGetIntegerv (GL_MAX_TEXTURE_SIZE, &gl_decoded_cap);
		if (gl_decoded_cap > 4096)
			gl_decoded_cap = 4096;
		if (gl_decoded_cap < 256)
			gl_decoded_cap = 256;
	}
	return gl_decoded_cap;
}

// any texel of the RGBA pixels that is not opaque
static qboolean GL_HasAlpha (const byte *rgba, int count)
{
	int		i;

	for (i = 0 ; i < count ; i++)
		if (rgba[i * 4 + 3] != 255)
			return true;
	return false;
}

// The original TGA / PCX named `name`: does it exist, its size and whether it has any non-opaque texel.
// (alpha decides has_alpha, which selects the translucent / reflective rendering paths.)
static qboolean GL_OriginalInfo (char *name, int *w, int *h, qboolean *has_alpha)
{
	byte	*pic, *palette;
	int		i, c;

	if (GL_ReadFile (name, NULL) <= 0)
		return false;

	pic = palette = NULL;
	*has_alpha = false;
	if (!strcmp (name + strlen (name) - 4, ".pcx"))
	{
		LoadPCX (name, &pic, &palette, w, h);
		if (!pic)
			return false;
		c = *w * *h;
		for (i=0 ; i<c ; i++)
			if (pic[i] == 255)		// GL_Upload8: palette index 255 is transparent
			{
				*has_alpha = true;
				break;
			}
	}
	else
	{
		LoadTGA (name, &pic, w, h);
		if (!pic)
			return false;
		*has_alpha = GL_HasAlpha (pic, *w * *h);
	}
	free (pic);
	if (palette)
		free (palette);
	return true;
}

// Decodes the file `path` (PNG or JPEG) from the file system; NULL when it does not exist or does not decode
static byte *GL_DecodeFile (char *path, int *w, int *h)
{
	byte		*buf, *pixels;
	int			len;
	const char	*reason;

	len = GL_ReadFile (path, (void **)&buf);
	if (len <= 0 || !buf)
		return NULL;
	pixels = GL_DecodeImage (buf, len, w, h, &reason);
	GL_FreeFileBuf (buf);
	if (!pixels)
		GL_Printf (PRINT_ALL, "GL_FindImage: can't decode %s: %s\n", path, reason ? reason : "unknown error");
	return pixels;
}

/*
The files that can stand in for a requested X.tga / X.pcx, in the order they are tried: X.png and X.jpg beside it, then (with
the hires overlay of the community patch) hires/X.tga, hires/X.png and hires/X.jpg.
*/
typedef struct
{
	char	path[GLJ_PATH];
	int		hires;			// under hires/
	int		jpeg;			// a JPEG never replaces an original that has alpha
	int		tga;			// read as any TGA (LoadTGA), not decoded by GL_DecodeImage
} gl_overlay_t;

static int GL_OverlayPaths (const char *name, int len, int hires, gl_overlay_t *list)
{
	static const char	*exts[3] = { ".tga", ".png", ".jpg" };
	int		k, n = 0;

	if (len + 6 >= GLJ_PATH)
		return 0;
	for (k = 1 ; k < 3 ; k++)
	{
		memcpy (list[n].path, name, len - 4);
		strcpy (list[n].path + len - 4, exts[k]);
		list[n].hires = list[n].tga = 0;
		list[n].jpeg = k == 2;
		n++;
	}
	if (!hires || !strncmp (name, "hires/", 6))
		return n;
	for (k = 0 ; k < 3 ; k++)
	{
		strcpy (list[n].path, "hires/");
		memcpy (list[n].path + 6, name, len - 4);
		strcpy (list[n].path + 6 + len - 4, exts[k]);
		list[n].hires = 1;
		list[n].tga = k == 0;
		list[n].jpeg = k == 2;
		n++;
	}
	return n;
}

cvar_t	*r_hires;		// the hires/ overlay: r_hires 0 skips it (takes effect for images loaded afterwards: vid_restart)

/*
For a requested X.tga / X.pcx, the first of its replacements (GL_OverlayPaths) that exists and decodes. A replacement is only
taken from the same or a higher-priority game directory than the original (a mod's own file always wins over main's
replacement or hires/ file); a JPEG never replaces an original that has alpha.
res->logw / logh get the size the image reports (image->width / height): the original's when it exists, so world texture
coordinates and HUD layout keep their alignment, else the decoded size. False: use the original.
*/
static qboolean GL_FindOverlay (char *name, int len, int hires, gl_imgres_t *res)
{
	gl_overlay_t	list[GLJ_OVERLAYS];
	int			n, k, orank, rrank, w, h, ow = 0, oh = 0;
	byte		*pixels;
	qboolean	oalpha = false, have_orig = false, alpha, known = false;

	n = GL_OverlayPaths (name, len, hires, list);
	for (k = 0 ; k < n ; k++)
	{
		if (GL_ReadFile (list[k].path, NULL) <= 0)
			continue;

		orank = GL_FileRank (name);
		rrank = GL_FileRank (list[k].path);
		if (orank >= 0 && rrank < orank)
		{
			GL_Printf (PRINT_DEVELOPER, "GL_FindImage: %s ignored, %s comes from a higher-priority game directory\n", list[k].path, name);
			continue;
		}

		if (!known)
		{
			have_orig = GL_OriginalInfo (name, &ow, &oh, &oalpha);
			known = true;
			if (GL_LoadGaveUp ())
				return false;
		}
		if (list[k].jpeg && have_orig && oalpha)
		{
			GL_Printf (PRINT_DEVELOPER, "GL_FindImage: %s ignored: JPEG cannot replace %s, which has alpha\n", list[k].path, name);
			continue;
		}

		pixels = NULL;
		if (list[k].tga)
			LoadTGA (list[k].path, &pixels, &w, &h);		// the original loader: a hires TGA is read as any TGA
		else
			pixels = GL_DecodeFile (list[k].path, &w, &h);
		if (GL_LoadGaveUp ())
			return false;
		if (!pixels)
			continue;

		if (GL_Developer () && have_orig)
		{
			alpha = GL_HasAlpha (pixels, w * h);
			if (alpha != oalpha)
				GL_Printf (PRINT_DEVELOPER, "GL_FindImage: warning: %s %s alpha, the original %s %s\n",
					list[k].path, alpha ? "has" : "has no", name, oalpha ? "has alpha" : "has none");
		}

		res->kind = !list[k].hires ? GLR_DECODED : list[k].tga ? GLR_HIRES_TGA : GLR_HIRES_DECODED;
		res->pixels = pixels;
		res->w = w;
		res->h = h;
		res->logw = have_orig ? ow : w;
		res->logh = have_orig ? oh : h;
		GL_Printf (PRINT_DEVELOPER, "GL_FindImage: %s replaces %s (decoded %ix%i, reported %ix%i)\n", list[k].path, name, w, h, res->logw, res->logh);
		return true;
	}
	return false;
}

// the replacement beside the original (no hires/) as decoded RGBA, for GL_DecodePath / GL_DecodeImageCPU_; NULL: use the original
static byte *GL_FindReplacement (char *name, int len, int *w, int *h, int *logw, int *logh)
{
	gl_imgres_t	res;

	memset (&res, 0, sizeof(res));
	if (!GL_FindOverlay (name, len, 0, &res))
		return NULL;
	*w = res.w;
	*h = res.h;
	*logw = res.logw;
	*logh = res.logh;
	return res.pixels;
}

// Uploads decoded RGBA pixels through GL_LoadPic (the TGA path) with the raised size cap
static image_t *GL_LoadDecoded (char *name, byte *pixels, int w, int h, int logw, int logh, imagetype_t type)
{
	image_t	*image;

	gl_upload_cap = gl_upload_maxsize ? gl_upload_maxsize : GL_DecodedCap ();
	gl_upload_decoded = 1;
	image = GL_LoadPic (name, pixels, w, h, type, 32);
	gl_upload_decoded = 0;
	gl_upload_cap = 256;
	image->width = logw;
	image->height = logh;
	R_Printf (PRINT_DEVELOPER, "GL_FindImage: %s uploaded at %ix%i, has_alpha %i\n", name, image->upload_width, image->upload_height, image->has_alpha);
	return image;
}

/*
Finds the file an image is loaded from (the name's own PNG / JPEG, a replacement of a TGA / PCX, the hires/ overlay, then the
file itself) and decodes it into res. The loader thread runs this too (GL_ImageJobRun), which is why it uses GL_ReadFile and
its kin. False: nothing to load.
*/
static qboolean GL_ResolveImage (char *name, int namelen, gl_imgres_t *res)
{
	char	*extension = name + namelen - 4;

	memset (res, 0, sizeof(*res));
	if (!strcmp (extension, ".pcx") || !strcmp (extension, ".tga"))
	{
		if (GL_FindOverlay (name, namelen, gl_tjob ? gl_tjob->hires : (r_hires && r_hires->value), res))
			return true;
		if (GL_LoadGaveUp ())
			return false;
	}
	if (!strcmp (extension, ".png") || !strcmp (extension, ".jpg"))
	{
		res->pixels = GL_DecodeFile (name, &res->w, &res->h);
		res->kind = GLR_DECODED;
		res->logw = res->w;
		res->logh = res->h;
	}
	else if (!strcmp (extension, ".pcx"))
	{
		LoadPCX (name, &res->pixels, &res->palette, &res->w, &res->h);
		res->kind = GLR_PCX;
	}
	else if (!strcmp (extension, ".tga"))
	{
		LoadTGA (name, &res->pixels, &res->w, &res->h);
		res->kind = GLR_TGA;
	}
	return res->pixels != NULL;
}

static void GL_FreeResult (gl_imgres_t *res)
{
	free (res->pixels);
	free (res->palette);
	memset (res, 0, sizeof(*res));
}

/*
What GL_FindImage_ is loading: the image's .props and its decoded pixels/palette. An error during the load leaves it with
a long jump, past the frees after it, so they are kept here, and the next load (GL_LoadRelease at its start) and the
shutdown free what the last one left.
*/
static rm_propset_t	*gl_load_props;
static gl_imgres_t	gl_load_res;

static void GL_UploadClear (void);

static void GL_LoadRelease (void)
{
	gl_upload_into = NULL;
	gl_upload_target = NULL;
	gl_upload_hires = 0;
	gl_upload_decoded = 0;
	gl_upload_modern = 0;
	gl_upload_npot = 0;
	gl_upload_lightclass = LIGHT_CLASS_DEFAULT;
	GL_UploadClear ();
	free (gl_load_props);
	gl_load_props = NULL;
	GL_FreeResult (&gl_load_res);
}

// Uploads what GL_ResolveImage found as the image `name`
static image_t *GL_FinishLoad (const gl_imgres_t *res, char *name, imagetype_t type)
{
	image_t	*image;

	switch (res->kind)
	{
	case GLR_TGA:
		return GL_LoadPic (name, res->pixels, res->w, res->h, type, 32);
	case GLR_PCX:
		return GL_LoadPicPalette (name, res->pixels, res->w, res->h, type, 8, res->palette);
	case GLR_DECODED:
		return GL_LoadDecoded (name, res->pixels, res->w, res->h, res->logw, res->logh, type);
	case GLR_HIRES_TGA:
		gl_upload_hires = 1;
		image = GL_LoadPic (name, res->pixels, res->w, res->h, type, 32);
		gl_upload_hires = 0;
		image->hires = true;
		image->width = res->logw;
		image->height = res->logh;
		return image;
	case GLR_HIRES_DECODED:
		gl_upload_hires = 1;
		image = GL_LoadDecoded (name, res->pixels, res->w, res->h, res->logw, res->logh, type);
		gl_upload_hires = 0;
		image->hires = true;
		return image;
	default:
		return NULL;
	}
}

/*
===============
GL_LoadEmbedded

An image embedded in a model file (PNG or JPEG bytes inside a .glb): decoded and uploaded as a skin under the given
name (not searched for: every call makes an image). NULL when it does not decode.
===============
*/
image_t *GL_LoadEmbedded (char *name, const byte *data, int len)
{
	int			w, h;
	const char	*reason;
	byte		*pixels;
	image_t		*image;

	pixels = GL_DecodeImage (data, len, &w, &h, &reason);
	if (!pixels)
	{
		R_Printf (PRINT_ALL, "GL_LoadEmbedded: can't decode %s: %s\n", name, reason ? reason : "unknown error");
		return NULL;
	}
	image = GL_LoadDecoded (name, pixels, w, h, w, h, it_skin);
	free (pixels);
	return image;
}

// map overlay: a decoded base-colour image of an overlay material, uploaded with the world texture rule (it_wall) and the
// decoded-image size cap; registered under the given name (every call makes an image)
image_t *GL_LoadDecodedWall (char *name, byte *pixels, int w, int h)
{
	image_t	*image;

	gl_upload_spec = 1;
	image = GL_LoadDecoded (name, pixels, w, h, w, h, it_wall);
	gl_upload_spec = 0;
	return image;
}

// a wall image of a map overlay's emissive material: emitted light, uploaded with gamma only (no intensity), as gl_model.c uploads model emission
image_t *GL_LoadDecodedEmissive (char *name, byte *pixels, int w, int h)
{
	image_t	*image;

	gl_upload_scale = 2;
	image = GL_LoadDecodedWall (name, pixels, w, h);
	gl_upload_scale = 0;
	return image;
}

// a glTF sampler on the bound image: its wrap modes, and its NEAREST-family filters (the GL enums have the same values;
// the LINEAR family keeps gl_texturemode)
static void GL_SetSampler (image_t *image, const gl_embed_t *opt)
{
	if (opt->wrap_s == 33071 || opt->wrap_s == 33648)
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, opt->wrap_s == 33071 ? 0x812F /* GL_CLAMP_TO_EDGE */ : 0x8370 /* GL_MIRRORED_REPEAT */);
	if (opt->wrap_t == 33071 || opt->wrap_t == 33648)
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, opt->wrap_t == 33071 ? 0x812F : 0x8370);
	if (opt->min_filter == GL_NEAREST || opt->min_filter == GL_NEAREST_MIPMAP_NEAREST || opt->min_filter == GL_NEAREST_MIPMAP_LINEAR)
		image->filter_min = opt->min_filter;
	if (opt->mag_filter == GL_NEAREST)
		image->filter_mag = GL_NEAREST;
	GL_SetImageFilter (image);
}

/*
===============
GL_LoadEmbeddedEx

An image of a glTF material, uploaded with the material's own options: the base colour factor baked into the texels (display space:
the caller converts the linear factor with the sRGB transfer function), the image's texture scale, the sampler's wrap modes (glTF 2.0 3.8.4.3: MUST)
and NEAREST filters (3.8.4.2: SHOULD; the LINEAR family is the engine's gl_texturemode, which is what it always was). data NULL: a 4 x 4 image of the
colour opt->mul. Every call makes a new image (one per material slot).
===============
*/
image_t *GL_LoadEmbeddedEx (char *name, const byte *data, int len, const gl_embed_t *opt)
{
	int			w, h, i, k;
	const char	*reason = NULL;
	byte		*pixels;
	image_t		*image;
	int			mul = opt->mul[0] != 1 || opt->mul[1] != 1 || opt->mul[2] != 1 || opt->mul[3] != 1;

	if (data)
		pixels = GL_DecodeImage (data, len, &w, &h, &reason);
	else
	{
		w = h = 4;
		pixels = (byte *)malloc (w * h * 4);
		if (pixels)
			memset (pixels, 255, w * h * 4);
	}
	if (!pixels)
	{
		R_Printf (PRINT_ALL, "GL_LoadEmbedded: can't decode %s: %s\n", name, reason ? reason : "unknown error");
		return NULL;
	}
	if (mul)
		for (i = 0; i < w * h; i++)
			for (k = 0; k < 4; k++)
			{
				int		v = (int)(pixels[i * 4 + k] * opt->mul[k] + 0.5f);

				pixels[i * 4 + k] = (byte)(v < 0 ? 0 : v > 255 ? 255 : v);
			}
	gl_upload_scale = opt->scale;
	image = GL_LoadDecoded (name, pixels, w, h, w, h, it_skin);
	gl_upload_scale = 0;
	free (pixels);
	if (!image)
		return NULL;
	GL_Bind (image->texnum);
	GL_SetSampler (image, opt);
	return image;
}

/*
===============
GL_LoadEmbeddedData

GL_LoadEmbedded for an image that holds data, not colour (the glTF metallicRoughness texture): uploaded with no gamma or intensity scaling.
===============
*/
image_t *GL_LoadEmbeddedData (char *name, const byte *data, int len)
{
	image_t	*image;

	gl_upload_raw = 1;
	image = GL_LoadEmbedded (name, data, len);
	gl_upload_raw = 0;
	return image;
}

/*
=============================================================================

The uploads of a pbr material (shading = pbr). Each is its own image_t (image->pbr = the kind), never found by GL_FindImage:
an image name used both as a pbr colour and as a retail skin is uploaded twice, under the same name with and without the pbr kind.

COLOUR  base colour and emissive images: the texels pass the vid_gamma table (gammatable) and nothing else (no intensity), and are uploaded
        as GL_SRGB8_ALPHA8 (core in OpenGL 2.1), so the GPU decodes them to linear before filtering; the mip levels are built in linear light
        (decode, 2 x 2 box, exact encode). Alpha is linear and averaged as it is.
NORMAL  the normal map: raw; each mip texel is the 2 x 2 average of the decoded vectors, renormalised.
DATA    metallic-roughness and occlusion: raw, 2 x 2 box.
ENV     the environment image of the ambient specular term (env = engine / PATH): sRGB like COLOUR, without vid_gamma (it is a shape,
        divided by its own mean linear luminance, which is kept in image->lin_mean).
Resampling to the size cap (GL_DecodedCap) stays in byte space (assumed invisible: it only touches images above the cap).
=============================================================================
*/
static float	pbr_s2l[256];			// the exact sRGB decode of a byte
static int		pbr_tables;

static void GL_PbrTables (void)
{
	int		i;

	if (pbr_tables)
		return;
	for (i = 0; i < 256; i++)
		pbr_s2l[i] = RM_SrgbToLinear (i / 255.0f);
	pbr_tables = 1;
}

static byte GL_PbrEncode (float lin)
{
	int		v = (int)(RM_LinearToSrgb (lin) * 255.0f + 0.5f);

	return (byte)(v < 0 ? 0 : v > 255 ? 255 : v);
}

// the vid_gamma curve of gammatable, continuous, on a display value 0..1 (the colour factors of a pbr material)
float GL_GammaCurve (float x)
{
	float	g = vid_gamma->value;

	if (g == 1)
		return x;
	x = (float)pow ((x * 255 + 0.5) / 255.5, g);
	return x < 0 ? 0 : x > 1 ? 1 : x;
}

// the next mip level of a pbr upload, from `in` (w x h) into `out` (max (1, w/2) x max (1, h/2)); the last row / column repeats for odd sizes
static void GL_PbrMip (const byte *in, int w, int h, byte *out, int kind)
{
	int		nw = w > 1 ? w >> 1 : 1, nh = h > 1 ? h >> 1 : 1;
	int		x, y, k, c;

	for (y = 0; y < nh; y++)
		for (x = 0; x < nw; x++, out += 4)
		{
			int			x0 = x * 2 < w ? x * 2 : w - 1, y0 = y * 2 < h ? y * 2 : h - 1;
			int			x1 = x0 + 1 < w ? x0 + 1 : w - 1, y1 = y0 + 1 < h ? y0 + 1 : h - 1;
			const byte	*p[4];

			p[0] = in + (y0 * w + x0) * 4;
			p[1] = in + (y0 * w + x1) * 4;
			p[2] = in + (y1 * w + x0) * 4;
			p[3] = in + (y1 * w + x1) * 4;
			out[3] = (byte)((p[0][3] + p[1][3] + p[2][3] + p[3][3] + 2) >> 2);
			if (kind == PBR_IMG_COLOUR || kind == PBR_IMG_ENV)
			{
				for (c = 0; c < 3; c++)
					out[c] = GL_PbrEncode ((pbr_s2l[p[0][c]] + pbr_s2l[p[1][c]] + pbr_s2l[p[2][c]] + pbr_s2l[p[3][c]]) * 0.25f);
			}
			else if (kind == PBR_IMG_WATERN)
			{
				// the mean of the level-0 unit normals under the texel = the mean of the four (direction x length); its
				// length goes to A (Toksvig), its direction to RGB
				float	v[3] = { 0, 0, 0 }, l, n;

				for (k = 0; k < 4; k++)
				{
					float	d[3], dl;

					for (c = 0; c < 3; c++)
						d[c] = p[k][c] / 255.0f * 2 - 1;
					dl = (float)sqrt (d[0] * d[0] + d[1] * d[1] + d[2] * d[2]);
					if (dl < 1e-6f)
						continue;
					for (c = 0; c < 3; c++)
						v[c] += d[c] / dl * (p[k][3] / 255.0f);
				}
				for (c = 0; c < 3; c++)
					v[c] *= 0.25f;
				l = (float)sqrt (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
				n = l;
				if (n < 1e-6f)
				{
					v[0] = v[1] = 0;
					v[2] = n = 1;
				}
				for (c = 0; c < 3; c++)
				{
					int		b = (int)((v[c] / n * 0.5f + 0.5f) * 255.0f + 0.5f);

					out[c] = (byte)(b < 0 ? 0 : b > 255 ? 255 : b);
				}
				k = (int)(l * 255.0f + 0.5f);
				out[3] = (byte)(k < 1 ? 1 : k > 255 ? 255 : k);
			}
			else if (kind == PBR_IMG_RELIEF || kind == PBR_IMG_DETAIL)
			{
				// the plain mean of the four vectors, NOT renormalised (the diffuse relief is linear in the normal, so the linear mean
				// is its exact prefilter, and every level keeps the map's mean vector). Rounded with a 2 x 2 ordered dither (0..3 added before the
				// shift): unbiased, so the deep levels do not drift from the mean as a plain round-half-up would (+1/8 byte per level)
				int		d = ((y & 1) << 1) | (x & 1);

				for (c = 0; c < 3; c++)
					out[c] = (byte)((p[0][c] + p[1][c] + p[2][c] + p[3][c] + d) >> 2);
				out[3] = 255;
			}
			else if (kind == PBR_IMG_NORMAL)
			{
				float	v[3] = { 0, 0, 0 }, l;

				for (k = 0; k < 4; k++)
					for (c = 0; c < 3; c++)
						v[c] += p[k][c] / 255.0f * 2 - 1;
				l = (float)sqrt (v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
				if (l < 1e-6f)
				{
					v[0] = v[1] = 0;
					v[2] = l = 1;
				}
				for (c = 0; c < 3; c++)
				{
					int		b = (int)((v[c] / l * 0.5f + 0.5f) * 255.0f + 0.5f);

					out[c] = (byte)(b < 0 ? 0 : b > 255 ? 255 : b);
				}
			}
			else
				for (c = 0; c < 3; c++)
					out[c] = (byte)((p[0][c] + p[1][c] + p[2][c] + p[3][c] + 2) >> 2);
		}
}

image_t *GL_LoadPbr (char *name, const byte *rgba, int w, int h, int kind, const gl_embed_t *opt)
{
	image_t		*image;
	byte		*a, *b;
	int			i, cap = GL_DecodedCap (), uw = w, uh = h, level, alpha = 0;
	int			ifmt = (kind == PBR_IMG_COLOUR || kind == PBR_IMG_ENV) ? 0x8C43 /* GL_SRGB8_ALPHA8 */ : GL_RGBA8;

	GL_PbrTables ();
	if (strlen (name) >= sizeof(image->name) || w <= 0 || h <= 0)
		return NULL;
	if (uw > cap || uh > cap)
	{
		if (uw >= uh)
		{
			uh = uh * cap / uw;
			uw = cap;
		}
		else
		{
			uw = uw * cap / uh;
			uh = cap;
		}
		if (uw < 1)
			uw = 1;
		if (uh < 1)
			uh = 1;
	}
	a = (byte *)malloc ((size_t)uw * uh * 4);
	b = (byte *)malloc ((size_t)uw * uh * 4);
	if (!a || !b)
	{
		free (a);
		free (b);
		R_Printf (PRINT_ALL, "GL_LoadPbr: out of memory for %s (%ix%i)\n", name, uw, uh);
		return NULL;
	}
	if (uw != w || uh != h)
		GL_ResampleTexture ((unsigned *)rgba, w, h, (unsigned *)a, uw, uh);
	else
		memcpy (a, rgba, (size_t)w * h * 4);
	for (i = 0; i < uw * uh; i++)
	{
		if (kind == PBR_IMG_WATERN || kind == PBR_IMG_RELIEF || kind == PBR_IMG_DETAIL)
			a[i * 4 + 3] = 255;		// A is the Toksvig length, 1 at level 0 (the map's own alpha is not read)
		if (a[i * 4 + 3] != 255)
			alpha = 1;
		if (kind == PBR_IMG_COLOUR)
		{
			a[i * 4 + 0] = gammatable[a[i * 4 + 0]];
			a[i * 4 + 1] = gammatable[a[i * 4 + 1]];
			a[i * 4 + 2] = gammatable[a[i * 4 + 2]];
		}
	}

	// a free image_t (as GL_LoadPic)
	for (i = 0, image = gltextures; i < numgltextures; i++, image++)
		if (!image->texnum)
			break;
	if (i == numgltextures)
	{
		if (numgltextures == max_gltextures)
			ri.Sys_Error (ERR_DROP, "MAX_GLTEXTURES (%d)", max_gltextures);
		numgltextures++;
	}
	image = &gltextures[i];
	memset (image, 0, sizeof(*image));
	strcpy (image->name, name);
	image->registration_sequence = registration_sequence;
	image->width = w;
	image->height = h;
	image->type = it_skin;
	{
		GLuint	tid = 0;

		qglGenTextures (1, &tid);
		image->texnum = (int)tid;
	}
	image->upload_width = uw;
	image->upload_height = uh;
	image->sl = image->tl = 0;
	image->sh = image->th = 1;
	image->has_alpha = alpha;
	image->pbr = kind;
	if (kind == PBR_IMG_ENV)
		image->lin_mean = RM_MeanLinearLuminance (a, uw, uh);

	GL_Bind (image->texnum);
	level = 0;
	qglTexImage2D (GL_TEXTURE_2D, 0, ifmt, uw, uh, 0, GL_RGBA, GL_UNSIGNED_BYTE, a);
	while (uw > 1 || uh > 1)
	{
		byte	*t;

		GL_PbrMip (a, uw, uh, b, kind);
		uw = uw > 1 ? uw >> 1 : 1;
		uh = uh > 1 ? uh >> 1 : 1;
		level++;
		qglTexImage2D (GL_TEXTURE_2D, level, ifmt, uw, uh, 0, GL_RGBA, GL_UNSIGNED_BYTE, b);
		t = a;
		a = b;
		b = t;
	}
	image->levels = level + 1;
	free (a);
	free (b);
	gl_upload_target = image;
	GL_SetFilter (gl_filter_min, gl_filter_max);
	gl_upload_target = NULL;
	if (opt)
		GL_SetSampler (image, opt);
	R_Printf (PRINT_DEVELOPER, "GL_LoadPbr: %s uploaded as a pbr %s image at %ix%i, %i mip levels%s\n", name,
		kind == PBR_IMG_COLOUR ? "colour (sRGB, vid_gamma only)" : kind == PBR_IMG_NORMAL ? "normal" : kind == PBR_IMG_ENV ? "environment"
		: kind == PBR_IMG_WATERN ? "water ripple normal (Toksvig mips)" : kind == PBR_IMG_RELIEF ? "overlay relief normal (linear mips)"
		: kind == PBR_IMG_DETAIL ? "overlay detail colour (linear mips)" : "data",
		image->upload_width, image->upload_height, image->levels, name[0] != '*' ? " (an upload of the same file for retail shading is a separate image)" : "");
	return image;
}

// an existing pbr upload of a file (skin = PATH, env, mr texture = PATH) of this kind, touched for this registration; NULL when there is none
image_t *GL_FindPbr (const char *name, int kind)
{
	image_t	*image;
	int		i;

	for (i = 0, image = gltextures; i < numgltextures; i++, image++)
		if (image->texnum && image->pbr == kind && !strcmp (name, image->name))
		{
			image->registration_sequence = registration_sequence;
			return image;
		}
	return NULL;
}

// a PNG, JPEG, TGA or PCX file -> malloc'd RGBA; a requested X.tga / X.pcx takes its X.png / X.jpg replacement as GL_FindImage does
byte *GL_DecodePath (const char *path, int *w, int *h, const char **reason)
{
	char	name[MAX_QPATH];
	int		len = (int)strlen (path), lw, lh;
	byte	*pic = NULL, *pal = NULL, *out;

	*reason = "no such file";
	if (len < 5 || len >= MAX_QPATH)
		return NULL;
	strcpy (name, path);
	kp_strlwr (name);
	if (!strcmp (name + len - 4, ".tga") || !strcmp (name + len - 4, ".pcx"))
	{
		out = GL_FindReplacement (name, len, w, h, &lw, &lh);
		if (out)
			return out;
	}
	if (!strcmp (name + len - 4, ".png") || !strcmp (name + len - 4, ".jpg"))
	{
		if (ri.FS_LoadFile (name, NULL) > 0)
			*reason = "does not decode";
		return GL_DecodeFile (name, w, h);
	}
	if (!strcmp (name + len - 4, ".tga"))
	{
		LoadTGA (name, &pic, w, h);
		return pic;
	}
	if (!strcmp (name + len - 4, ".pcx"))
	{
		int		i;

		LoadPCX (name, &pic, &pal, w, h);
		if (pal)
			free (pal);
		if (!pic)
			return NULL;
		out = (byte *)malloc ((size_t)*w * *h * 4);
		if (out)
			for (i = 0; i < *w * *h; i++)
				memcpy (out + i * 4, &d_8to24table[pic[i]], 4);
		free (pic);
		return out;
	}
	*reason = "not a PNG, JPEG, TGA or PCX file";
	return NULL;
}

/*
===============
GL_FindImage

Finds or loads the given image
===============
*/
// Bounded negative cache for failed GL_FindImage_ lookups (e.g. 0-byte or missing intermission
// map preview PCX/TGA files probed every frame via Draw_FindPic). Prevents per-frame disk I/O
// and repeated "Bad pcx file" console spam; cleared on map registration, gamedir switch, and shutdown.
#define GL_NEGCACHE_SIZE	256

typedef struct
{
	char		name[MAX_QPATH];
	imagetype_t	type;
	unsigned	hash;
} gl_negcache_entry_t;

static gl_negcache_entry_t	gl_negcache[GL_NEGCACHE_SIZE];
static int					gl_negcache_count = 0;
static int					gl_negcache_next = 0;

static unsigned GL_NegCacheHash (const char *name, imagetype_t type)
{
	unsigned h = 2166136261u ^ (unsigned)type;
	while (*name)
	{
		unsigned char c = (unsigned char)*name++;
		if (c >= 'A' && c <= 'Z')
			c = (unsigned char)(c - 'A' + 'a');
		h ^= c;
		h *= 16777619u;
	}
	return h;
}

static qboolean GL_NegCacheFind (const char *name, imagetype_t type)
{
	unsigned	h;
	int			i;

	if (!name || !name[0] || gl_negcache_count <= 0)
		return false;
	h = GL_NegCacheHash (name, type);
	for (i = 0; i < gl_negcache_count; i++)
	{
		if (gl_negcache[i].hash == h && gl_negcache[i].type == type
			&& !Q_stricmp (gl_negcache[i].name, (char *)name))
			return true;
	}
	return false;
}

static void GL_NegCacheAdd (const char *name, imagetype_t type)
{
	unsigned	h;
	int			i, slot;
	size_t		len;

	if (!name || !name[0])
		return;
	len = strlen (name);
	if (len >= MAX_QPATH)
		return;
	h = GL_NegCacheHash (name, type);
	for (i = 0; i < gl_negcache_count; i++)
	{
		if (gl_negcache[i].hash == h && gl_negcache[i].type == type
			&& !Q_stricmp (gl_negcache[i].name, (char *)name))
			return;
	}
	if (gl_negcache_count < GL_NEGCACHE_SIZE)
	{
		slot = gl_negcache_count++;
	}
	else
	{
		slot = gl_negcache_next;
		gl_negcache_next = (gl_negcache_next + 1) % GL_NEGCACHE_SIZE;
	}
	memcpy (gl_negcache[slot].name, name, len + 1);
	gl_negcache[slot].type = type;
	gl_negcache[slot].hash = h;
}

void GL_ClearImageNegCache (void)
{
	gl_negcache_count = 0;
	gl_negcache_next = 0;
}

// the upload settings between loads: what GL_UploadSetup starts from, and what the uploads that do not go through it use
// (a glTF image, a map overlay's wall)
static void GL_UploadClear (void)
{
	gl_upload_scale = 0;
	gl_upload_maxsize = 0;
	gl_upload_cap = 256;
	gl_upload_clarity_scope = 0;
	gl_upload_spec = 0;
	gl_upload_decoded = gl_upload_hires = gl_upload_raw = 0;
}

// The upload settings of an image, from its own .props, the texture clarity settings and the rule it was asked for with (spec:
// a specular alpha channel): set before it is uploaded, cleared after
static void GL_UploadSetup (rm_propset_t *props, imagetype_t type, int spec)
{
	int		clarityset;

	GL_UploadClear ();
	gl_upload_spec = spec;

	// the image's own .props: upload scaling and size
	if (props)
	{
		RM_ImagePropsUpload (props, &gl_upload_scale, &gl_upload_maxsize);
		if (gl_upload_maxsize)
			gl_upload_cap = gl_upload_maxsize;
	}

	// texture clarity: the session's values, unless the .props sets them
	gl_upload_clarity = gl_clarity_value;
	gl_upload_clarity_radius = gl_clarity_radius;
	gl_upload_clarity_sharpen = gl_clarity_sharpen;
	if (props)
	{
		clarityset = RM_ImagePropsClarity (props, &gl_upload_clarity, &gl_upload_clarity_radius, &gl_upload_clarity_sharpen);
		if (clarityset)
		{
			if (!(clarityset & 1) && gl_upload_clarity <= 0)
				gl_upload_clarity = GL_CLARITY_PRESET;
			gl_upload_clarity_scope = gl_upload_clarity > 0 ? 2 : 0;	// a strength of 0 opts the image out
		}
	}
	if (!gl_upload_clarity_scope && type == it_wall && gl_upload_clarity > 0)
		gl_upload_clarity_scope = 1;
}

// the image's own .props can make its texture repeat or clamp
static void GL_ImageWrap (image_t *image)
{
	if (image->props && RM_ImagePropsWrap ((rm_propset_t *)image->props))
	{
		GL_Bind (image->texnum);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F /* GL_CLAMP_TO_EDGE */);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
	}
}

static image_t *GL_FindImage_ (char *name, imagetype_t type, int spec);
static image_t *GL_ImagePending (gl_imgjob_t *job, char *name, int namelen, imagetype_t type, int spec, rm_propset_t *props);
static image_t *GL_FindImageSpec (char *name, imagetype_t type, int spec)
{
	image_t	*r, *im;
	int		i, known = 0;
	double	t0;

	if (!Lag_Active () || !name)
		return GL_FindImage_ (name, type, spec);
	for (i = 0, im = gltextures; i < numgltextures; i++, im++)
		if (!strcmp (name, im->name))
		{
			known = 1;
			break;
		}
	if (known || GL_NegCacheFind (name, type))
		return GL_FindImage_ (name, type, spec);
	t0 = Prof_NowMs ();
	PROF_BEGIN (PROF_IMGLOAD);
	r = GL_FindImage_ (name, type, spec);
	PROF_END (PROF_IMGLOAD);
	PROF_COUNT (PROFC_IMAGE_LOADS, 1);
	Lag_Event ("image", name, Prof_NowMs () - t0);
	return r;
}

image_t	*GL_FindImage (char *name, imagetype_t type)
{
	return GL_FindImageSpec (name, type, 0);
}

// a texture of the world: a wall image that gets the specular alpha channel the world's upload rule gives (a texinfo without
// the alpha or the no-lightmap flag, as Mod_LoadTexinfo and the map overlays ask for it)
image_t	*GL_FindWorldImage (char *name)
{
	return GL_FindImageSpec (name, it_wall, 1);
}

static image_t *GL_FindImage_ (char *name, imagetype_t type, int spec)
{
	image_t			*image;
	gl_imgjob_t		*job;
	int				slot, namelen;

	if (!name)
		return NULL;
	namelen = (int)strlen (name);
	if (namelen < 5)
		return NULL;

	strncpy (gl_loading_name, name, sizeof(gl_loading_name) - 1);
	gl_loading_name[sizeof(gl_loading_name) - 1] = 0;

	// images are registered under the lower-case name
	kp_strlwr (name);

	// look for it (a pbr upload of the same file is a different image; skip failed non-pending
	// async slots still sharing r_notexture->texnum so removed/re-downloaded skins recover cleanly)
	for (slot = 0, image = gltextures ; slot < numgltextures ; slot++, image++)
	{
		if (!image->pbr && !Q_stricmp (name, image->name))
		{
			if (!image->pending && r_notexture && image->texnum == r_notexture->texnum)
				continue;
			image->registration_sequence = registration_sequence;
			if (image->rc_evicted_2d)
			{
				extern void GL_RestoreEvictedWall_ (image_t *img);
				GL_RestoreEvictedWall_ (image);
			}
			return image;
		}
	}

	if (GL_NegCacheFind (name, type))
		return NULL;

	GL_LoadRelease ();
	CR_Asset (name);
	gl_load_props = RM_ImagePropsLoad (name);

	// r_async: the persistent loader thread decodes the file, R_BeginFrame uploads it (a picture is loaded at once)
	if (type != it_pic && GL_ImageAsyncWanted () && (job = GL_ImageAsyncSlot ()) != NULL)
	{
		image = GL_ImagePending (job, name, namelen, type, spec, gl_load_props);
		if (image)
		{
			gl_load_props = NULL;		// the image owns it now
			GL_ImageAsyncSubmit ();
			return image;
		}
	}

	GL_UploadSetup (gl_load_props, type, spec);

	// load it: a PNG / JPEG standing in for the file, the hires overlay, then the file itself
	image = NULL;
	if (GL_ResolveImage (name, namelen, &gl_load_res))
		image = GL_FinishLoad (&gl_load_res, name, type);

	GL_UploadClear ();
	GL_FreeResult (&gl_load_res);

	if (!image)
	{
		GL_LoadRelease ();
		GL_NegCacheAdd (name, type);
		return NULL;
	}

	image->props = gl_load_props;
	gl_load_props = NULL;
	GL_ImageWrap (image);
	return image;
}



/*
===============
R_RegisterSkin
===============
*/
struct image_s *R_RegisterSkin (char *name)
{
	return GL_FindImage (name, it_sprite);
}


/*
================
Images on the loader thread (gl_imgasync.c)

A request that r_async lets through gets its image at once (GL_ImagePending): the image of its name with the missing-texture
picture in it and pending set, the size the file reports, the files it may read in a job. What is known only once the pixels
are (has_alpha, the upload size) is set by the upload; drawing shows the missing-texture picture until then, and KPX skin
synthesizers (pain/armor/hand) wait until pending clears before caching overlays. The persistent worker thread runs
GL_ImageJobRun on the job; R_BeginFrame (GL_ImageJobDone) uploads the result into that image, or loads the image on the main
thread when the worker could not.
================
*/

/*
Reads the files a job may need (the main thread's: the engine's file system is not thread safe). False: the image is loaded at
once, as before: the original is not there, or a TGA among the files has a header LoadTGA refuses.
*/
static qboolean GL_ImageJobFiles (gl_imgjob_t *job, char *name, int namelen)
{
	gl_overlay_t	list[GLJ_OVERLAYS];
	int				n, k;
	gl_jobfile_t	*f;
	TargaHeader		header;
	unsigned		info;

	n = GL_OverlayPaths (name, namelen, job->hires, list);
	for (k = 0 ; k <= n ; k++)
	{
		// the original first, then the files that can stand in for it
		f = &job->files[job->nfiles++];
		strcpy (f->path, k ? list[k - 1].path : name);
		f->data = NULL;
		f->rank = -1;
		f->len = ri.FS_LoadFile (f->path, (void **)&f->data);
		if (!k && f->len <= 0)
			return false;
		if (f->len <= 0 || !f->data)
		{
			if (f->data)
			{
				ri.FS_FreeFile (f->data);
				f->data = NULL;
			}
			f->len = -1;
			continue;
		}
		f->rank = ri.FS_FileGamedir (f->path);
		if (!k || list[k - 1].tga)
		{
			if (TGA_Header (f->data, f->len, &header, &info) != TGA_OK)
				return false;
			if (!k)
			{
				job->width = header.width;		// the size the image reports, whichever file replaces the original
				job->height = header.height;
			}
		}
	}
	return true;
}

void GL_ImageJobFree (gl_imgjob_t *job)
{
	int		i;

	for (i = 0 ; i < job->nfiles ; i++)
	{
		if (job->files[i].data)
		{
			ri.FS_FreeFile (job->files[i].data);
			job->files[i].data = NULL;
		}
	}
	job->nfiles = 0;
	job->nlogs = 0;
	job->failed = false;
	job->image = NULL;
	GL_FreeResult (&job->res);
}

/*
The request: the placeholder image for `name`, ready for GL_ImageAsyncSubmit; NULL (nothing to undo) when the image is to load
as before: the name is not a TGA (the community patch's loader takes the TGAs), it does not fit an image name (GL_NewImage
refuses it), or GL_ImageJobFiles says so.
*/
static image_t *GL_ImagePending (gl_imgjob_t *job, char *name, int namelen, imagetype_t type, int spec, rm_propset_t *props)
{
	image_t	*image;

	if (namelen >= (int)sizeof(job->name) || strcmp (name + namelen - 4, ".tga"))
		return NULL;
	strcpy (job->name, name);
	job->developer = GL_Developer ();
	job->hires = r_hires && r_hires->value != 0;
	if (!GL_ImageJobFiles (job, name, namelen))
	{
		GL_ImageJobFree (job);
		return NULL;
	}

	image = GL_NewImage ("GL_FindImage", name, job->width, job->height, type);
	image->texnum = r_notexture->texnum;		// the slot is taken, and it draws the missing-texture picture meanwhile
	image->scrap = false;
	image->has_alpha = false;
	image->upload_width = r_notexture->upload_width;
	image->upload_height = r_notexture->upload_height;
	image->sl = 0;
	image->sh = 1;
	image->tl = 0;
	image->th = 1;
	image->props = props;
	image->pending = true;
	job->spec_alpha = spec;
	job->image = image;
	return image;
}

// on the loader thread
void GL_ImageJobRun (gl_imgjob_t *job)
{
	gl_tjob = job;
	GL_ResolveImage (job->name, (int)strlen (job->name), &job->res);
	gl_tjob = NULL;
}

// the job is taken back: its files and pixels are freed and the image no longer waits
void GL_ImageJobDiscard (gl_imgjob_t *job)
{
	if (job->image)
		job->image->pending = false;
	GL_ImageJobFree (job);
}

// the main thread takes a finished job back: what the thread printed, then the upload into the image
void GL_ImageJobDone (gl_imgjob_t *job)
{
	image_t	*image = job->image;
	int		i, sequence;

	if (!image)
	{
		GL_ImageJobFree (job);
		return;
	}
	R_Printf (PRINT_DEVELOPER, "GL_FindImage: %s %s\n", image->name, job->failed || !job->res.pixels ? "was not decoded on the loader thread" : "decoded on the loader thread");
	image->pending = false;
	for (i = 0 ; i < job->nlogs ; i++)
		R_Printf (job->logs[i].level, "%s", job->logs[i].text);

	if (job->failed || !job->res.pixels)
	{
		// a file the thread could not decode: loaded here, which says what is wrong with it
		GL_ImageJobFree (job);
		GL_ResolveImage (image->name, (int)strlen (image->name), &job->res);
	}

	if (job->res.pixels)
	{
		int	spec_alpha = job->spec_alpha;

		sequence = image->registration_sequence;
		// Transfer pixels into gl_load_res and release job buffers before GL_FinishLoad so an
		// ERR_DROP longjmp inside GL_UploadScratch cannot leak job->files or job->res.
		GL_LoadRelease ();
		gl_load_res = job->res;
		memset (&job->res, 0, sizeof(job->res));
		GL_ImageJobFree (job);

		GL_UploadSetup ((rm_propset_t *)image->props, image->type, spec_alpha);
		gl_upload_into = image;
		GL_FinishLoad (&gl_load_res, image->name, image->type);
		gl_upload_into = NULL;
		GL_UploadClear ();
		GL_FreeResult (&gl_load_res);
		GL_ImageWrap (image);
		image->registration_sequence = sequence;
	}
	else
	{
		// Both worker and main-thread decode failed: mark with registration_sequence = -1
		// (non-zero so GL_FreeUnusedImages/GL_FreeImages/GL_ShutdownImages reclaim the slot
		// and free image->props, while held pointers safely share r_notexture->texnum until then).
		image->registration_sequence = -1;
		GL_ImageJobFree (job);
	}
}


/*
================
GL_DecodeImageCPU_

Decodes an image's file from VFS (matching GL_FindImage_'s replacement -> hires -> original
precedence) and applies the exact same resize, alpha-bleed, clarity, and light-scaling
transforms as GL_Upload32 / GL_UploadAlphaWall without touching OpenGL.
================
*/
static byte *GL_DecodeImageCPU_ (const image_t *image, int target_w, int target_h, qboolean is_wall_spec, int *out_w, int *out_h)
{
	char		name[MAX_QPATH];
	int			namelen, w = 0, h = 0, lw = 0, lh = 0, k;
	byte		*raw_rgba = NULL;
	byte		*pic8 = NULL, *pal = NULL;
	int			from_decoded = 0, from_hires = 0;
	int			sw, sh, samples;
	unsigned	*scaled = NULL;
	int			saved_scale = gl_upload_scale, saved_max = gl_upload_maxsize, saved_cap = gl_upload_cap;
	int			saved_cscope = gl_upload_clarity_scope, saved_spec = gl_upload_spec;
	int			saved_dec = gl_upload_decoded, saved_hires = gl_upload_hires, saved_raw = gl_upload_raw;
	int			saved_mod = gl_upload_modern, saved_npot = gl_upload_npot;
	lightclass_t saved_lc = gl_upload_lightclass;
	float		saved_cv = gl_upload_clarity, saved_cr = gl_upload_clarity_radius, saved_cs = gl_upload_clarity_sharpen;
	qboolean	mipmap;

	if (!image || !image->name[0] || image->name[0] == '*')
		return NULL;
	namelen = (int)strlen (image->name);
	if (namelen < 5 || namelen >= MAX_QPATH)
		return NULL;
	strcpy (name, image->name);
	kp_strlwr (name);

	{
		const char *ext = name + namelen - 4;
		if (!strcmp (ext, ".pcx") || !strcmp (ext, ".tga"))
		{
			raw_rgba = GL_FindReplacement (name, namelen, &w, &h, &lw, &lh);
			if (raw_rgba)
				from_decoded = 1;
		}
		if (!raw_rgba && (!strcmp (ext, ".pcx") || !strcmp (ext, ".tga"))
			&& r_hires && r_hires->value && namelen + 6 < MAX_QPATH + 16 && strncmp (name, "hires/", 6))
		{
			static const char *const hexts[3] = { ".tga", ".png", ".jpg" };
			char alt[MAX_QPATH + 16];
			int orank = ri.FS_FileGamedir (name);

			for (k = 0; k < 3; k++)
			{
				int rrank;
				strcpy (alt, "hires/");
				memcpy (alt + 6, name, namelen - 4);
				strcpy (alt + 6 + namelen - 4, hexts[k]);
				if (ri.FS_LoadFile (alt, NULL) <= 0)
					continue;
				rrank = ri.FS_FileGamedir (alt);
				if (orank >= 0 && rrank < orank)
					continue;
				if (k == 0)
					LoadTGA (alt, &raw_rgba, &w, &h);
				else
					raw_rgba = GL_DecodeFile (alt, &w, &h);
				if (raw_rgba)
				{
					from_hires = 1;
					if (k > 0)
						from_decoded = 1;
					break;
				}
			}
		}
		if (!raw_rgba && (!strcmp (ext, ".png") || !strcmp (ext, ".jpg")))
		{
			raw_rgba = GL_DecodeFile (name, &w, &h);
			if (raw_rgba)
				from_decoded = 1;
		}
		else if (!raw_rgba && !strcmp (ext, ".tga"))
		{
			LoadTGA (name, &raw_rgba, &w, &h);
		}
		else if (!raw_rgba && !strcmp (ext, ".pcx"))
		{
			LoadPCX (name, &pic8, &pal, &w, &h);
			if (pic8 && w > 0 && h > 0)
			{
				unsigned own_pal[256];
				int e;
				if (image->type == it_skin)
					R_FloodFillSkin (pic8, w, h);
				raw_rgba = (byte *)malloc ((size_t)w * (size_t)h * 4u);
				if (raw_rgba)
				{
					if (pal)
					{
						for (e = 0; e < 256; e++)
							own_pal[e] = (255u << 24) | pal[e * 3 + 0] | (pal[e * 3 + 1] << 8) | (pal[e * 3 + 2] << 16);
						own_pal[255] &= 0xffffff;
						GL_Convert8 (pic8, w, h, own_pal, (unsigned *)raw_rgba);
					}
					else
					{
						GL_Convert8 (pic8, w, h, d_8to24table, (unsigned *)raw_rgba);
					}
				}
			}
			free (pic8);
			free (pal);
		}
		else if (!raw_rgba && !strcmp (ext, ".wal"))
		{
			miptex_t *mt = NULL;
			int len = ri.FS_LoadFile (name, (void **)&mt);
			if (mt && len >= (int)sizeof(*mt))
			{
				int ww = LittleLong (mt->width);
				int hh = LittleLong (mt->height);
				int ofs = LittleLong (mt->offsets[0]);
				if (ww > 0 && hh > 0 && ofs >= 0 && ofs <= len && (long long)ww * hh <= len - ofs)
				{
					raw_rgba = (byte *)malloc ((size_t)ww * (size_t)hh * 4u);
					if (raw_rgba)
					{
						GL_Convert8 ((const byte *)mt + ofs, ww, hh, d_8to24table, (unsigned *)raw_rgba);
						w = ww;
						h = hh;
					}
				}
			}
			if (mt)
				ri.FS_FreeFile (mt);
		}
	}

	if (!raw_rgba || w <= 0 || h <= 0)
	{
		free (raw_rgba);
		return NULL;
	}

	GL_UploadSetup ((rm_propset_t *)image->props, image->type, is_wall_spec ? 1 : 0);
	gl_upload_decoded = from_decoded;
	gl_upload_hires = from_hires;
	gl_upload_lightclass = GL_LightClass (image);
	mipmap = (image->type != it_pic && image->type != it_sky);

	if (target_w > 0 && target_h > 0)
	{
		sw = target_w;
		sh = target_h;
	}
	else
	{
		sw = w;
		sh = h;
	}

	samples = GL_UploadSamples ((const unsigned *)raw_rgba, w * h);
	scaled = (unsigned *)malloc ((size_t)sw * (size_t)sh * 4u);
	if (!scaled)
	{
		free (raw_rgba);
		goto restore_globals;
	}

	if (sw == w && sh == h)
	{
		memcpy (scaled, raw_rgba, (size_t)w * (size_t)h * 4u);
		GL_BleedAlpha (scaled, sw, sh, samples);
	}
	else
	{
		if (samples == gl_alpha_format)
			GL_BleedAlpha ((unsigned *)raw_rgba, w, h, samples);
		GL_ResampleTexture ((unsigned *)raw_rgba, w, h, scaled, sw, sh);
	}
	free (raw_rgba);
	raw_rgba = NULL;

	if (gl_test_specular && gl_test_specular->value && gl_upload_spec && samples == gl_solid_format)
	{
		int texelcount = sw * sh, ti;
		byte *texel = (byte *)scaled;
		for (ti = 0; ti < texelcount; ti++, texel += 4)
		{
			int br = texel[0];
			if (texel[1] > br) br = texel[1];
			if (texel[2] > br) br = texel[2];
			br = (int)(br * br * 0.0625f);
			texel[3] = (byte)(br > 255 ? 255 : br);
		}
	}

	if (gl_upload_clarity_scope)
		GL_UploadClarity (scaled, sw, sh);
	GL_LightScaleTexture (scaled, sw, sh, !mipmap);

	*out_w = sw;
	*out_h = sh;

restore_globals:
	gl_upload_scale = saved_scale;
	gl_upload_maxsize = saved_max;
	gl_upload_cap = saved_cap;
	gl_upload_clarity_scope = saved_cscope;
	gl_upload_spec = saved_spec;
	gl_upload_decoded = saved_dec;
	gl_upload_hires = saved_hires;
	gl_upload_raw = saved_raw;
	gl_upload_modern = saved_mod;
	gl_upload_npot = saved_npot;
	gl_upload_lightclass = saved_lc;
	gl_upload_clarity = saved_cv;
	gl_upload_clarity_radius = saved_cr;
	gl_upload_clarity_sharpen = saved_cs;
	return (byte *)scaled;
}

void GL_ReleaseWallCpuStaging (void)
{
	int i;

	if (!gltextures)
		return;
	for (i = 0; i < numgltextures; i++)
	{
		if (gltextures[i].rc_cpu_rgba)
		{
			free (gltextures[i].rc_cpu_rgba);
			gltextures[i].rc_cpu_rgba = NULL;
			gltextures[i].rc_cpu_w = 0;
			gltextures[i].rc_cpu_h = 0;
		}
	}
}

void GL_EvictWall2D (image_t *img)
{
	static const byte stub[4] = { 128, 128, 128, 255 };

	if (!img || !img->texnum || img->scrap || img->rc_evicted_2d || img == r_notexture
		|| img->pending || (r_notexture && img->texnum == r_notexture->texnum))
		return;
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglBindTexture (GL_TEXTURE_2D, (GLuint)img->texnum);
	gl_state.currenttextures[0] = -1;
	qglTexParameteri (GL_TEXTURE_2D, 0x813D /* GL_TEXTURE_MAX_LEVEL */, 0);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, stub);
	img->rc_evicted_2d = true;
	gl_evicted_wall_count++;
}

byte *GL_DecodeWallRGBA (image_t *image, int *out_w, int *out_h)
{
	if (!image)
		return NULL;
	if (image->rc_cpu_rgba && image->rc_cpu_w > 0 && image->rc_cpu_h > 0)
	{
		size_t sz = (size_t)image->rc_cpu_w * (size_t)image->rc_cpu_h * 4u;
		byte *copy = (byte *)malloc (sz);
		if (!copy)
			return NULL;
		memcpy (copy, image->rc_cpu_rgba, sz);
		*out_w = image->rc_cpu_w;
		*out_h = image->rc_cpu_h;
		return copy;
	}
	return GL_DecodeImageCPU_ (image, image->upload_width, image->upload_height,
		image->type == it_wall ? true : false, out_w, out_h);
}

void GL_RestoreEvictedWall_ (image_t *img)
{
	byte	*rgba;
	int		w = 0, h = 0;
	int		samples, saved_tmu = gl_state.currenttmu;

	if (!img || !img->rc_evicted_2d || !img->texnum)
		return;
	rgba = GL_DecodeImageCPU_ (img, img->upload_width, img->upload_height,
		img->type == it_wall ? true : false, &w, &h);
	if (!rgba || w <= 0 || h <= 0)
	{
		free (rgba);
		img->rc_evicted_2d = false;
		if (gl_evicted_wall_count > 0)
			gl_evicted_wall_count--;
		return;
	}

	samples = img->has_alpha ? gl_alpha_format : gl_solid_format;
	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglBindTexture (GL_TEXTURE_2D, (GLuint)img->texnum);
	gl_state.currenttextures[0] = -1;
	qglTexParameteri (GL_TEXTURE_2D, 0x813D /* GL_TEXTURE_MAX_LEVEL */, img->single_level ? 0 : 1000);
	qglTexImage2D (GL_TEXTURE_2D, 0, img->single_level && img->has_alpha ? GL_RGBA8 : samples,
		w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	if (!img->single_level)
	{
		if (qglGenerateMipmap)
			qglGenerateMipmap (GL_TEXTURE_2D);
		else
		{
			int mw = w, mh = h, level = 0;
			while (mw > 1 || mh > 1)
			{
				if ((mw & (mw - 1)) || (mh & (mh - 1)))
					GL_MipMapNPOT (rgba, mw, mh);
				else
					GL_MipMap (rgba, mw, mh);
				mw = mw > 1 ? mw >> 1 : 1;
				mh = mh > 1 ? mh >> 1 : 1;
				level++;
				qglTexImage2D (GL_TEXTURE_2D, level, samples, mw, mh, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
			}
		}
	}
	img->aniso_applied = 0.0f;
	GL_SetImageFilter (img);
	if (img->props && RM_ImagePropsWrap ((rm_propset_t *)img->props))
	{
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, 0x812F);
		qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F);
	}
	if (saved_tmu)
		GL_SelectTexture (GL_TEXTURE1_SGIS);
	free (rgba);
	img->rc_evicted_2d = false;
	if (gl_evicted_wall_count > 0)
		gl_evicted_wall_count--;
}

void GL_RestoreAllEvictedWalls (void)
{
	int i;

	if (gl_evicted_wall_count <= 0 || !gltextures)
		return;
	for (i = 0; i < numgltextures; i++)
	{
		if (gltextures[i].texnum > 0 && gltextures[i].rc_evicted_2d)
			GL_RestoreEvictedWall_ (&gltextures[i]);
	}
	gl_evicted_wall_count = 0;
}

/*
================
GL_ReadImageRGBA_CPU

Returns malloc'd RGBA texels for an image WITHOUT issuing a mid-frame glGetTexImage
GPU->CPU pipeline stall:
  1. Scrap pics are extracted directly from CPU scrap_texels + d_8to24table + gammatable.
  2. Recent skins/pics are served directly from the bounded CPU LRU cache.
  3. File-backed images are decoded from VFS on CPU with exact light-scale parity and cached.
  4. Only synthetic/embedded '*' textures evicted from the LRU fall back to glGetTexImage.
================
*/
byte *GL_ReadImageRGBA_CPU (const image_t *image, int *out_w, int *out_h)
{
	byte	*buf;
	int		w = 0, h = 0;

	if (!image || !image->texnum || image->pending || (r_notexture && image->texnum == r_notexture->texnum))
		return NULL;

	/* 1. Scrap pictures: read directly from CPU scrap_texels */
	if (image->scrap)
	{
		int x0 = (int)(image->sl * BLOCK_WIDTH);
		int y0 = (int)(image->tl * BLOCK_HEIGHT);
		int x1 = (int)ceil (image->sh * BLOCK_WIDTH);
		int y1 = (int)ceil (image->th * BLOCK_HEIGHT);
		int row, col;

		w = x1 - x0;
		h = y1 - y0;
		if (w < 1 || h < 1 || x0 < 0 || y0 < 0 || x0 + w > BLOCK_WIDTH || y0 + h > BLOCK_HEIGHT)
			return NULL;
		buf = (byte *)malloc ((size_t)w * (size_t)h * 4u);
		if (!buf)
			return NULL;
		for (row = 0; row < h; row++)
		{
			const byte *srow = &scrap_texels[0][(y0 + row) * BLOCK_WIDTH + x0];
			byte *drow = buf + (size_t)row * (size_t)w * 4u;
			for (col = 0; col < w; col++)
			{
				unsigned px = d_8to24table[srow[col]];
				drow[col * 4 + 0] = gammatable[(px >> 0) & 0xff];
				drow[col * 4 + 1] = gammatable[(px >> 8) & 0xff];
				drow[col * 4 + 2] = gammatable[(px >> 16) & 0xff];
				drow[col * 4 + 3] = (byte)((px >> 24) & 0xff);
			}
		}
		*out_w = w;
		*out_h = h;
		return buf;
	}

	/* 2. CPU skin LRU cache hit */
	buf = GL_CpuCacheGet (image->texnum, image->registration_sequence, &w, &h);
	if (buf)
	{
		*out_w = w;
		*out_h = h;
		return buf;
	}

	/* 3. CPU decode from VFS with exact light-scale parity */
	if (image->name[0] && image->name[0] != '*')
	{
		int tw = image->upload_width > 0 ? image->upload_width : image->width;
		int th = image->upload_height > 0 ? image->upload_height : image->height;
		buf = GL_DecodeImageCPU_ (image, tw, th, false, &w, &h);
		if (buf)
		{
			GL_CpuCachePut (image->texnum, image->registration_sequence, buf, w, h);
			*out_w = w;
			*out_h = h;
			return buf;
		}
	}

	/* 4. Last-resort fallback for synthetic / embedded '*' textures */
	{
		GLint gw = 0, gh = 0;
		GL_SelectTexture (GL_TEXTURE0_SGIS);
		qglBindTexture (GL_TEXTURE_2D, (GLuint)image->texnum);
		gl_state.currenttextures[0] = -1;
		qglGetTexLevelParameteriv (GL_TEXTURE_2D, 0, GL_TEXTURE_WIDTH, &gw);
		qglGetTexLevelParameteriv (GL_TEXTURE_2D, 0, GL_TEXTURE_HEIGHT, &gh);
		if (gw <= 0 || gh <= 0 || gw > 4096 || gh > 4096)
			return NULL;
		buf = (byte *)malloc ((size_t)gw * (size_t)gh * 4u);
		if (!buf)
			return NULL;
		while (qglGetError () != GL_NO_ERROR)
			;
		qglGetTexImage (GL_TEXTURE_2D, 0, GL_RGBA, GL_UNSIGNED_BYTE, buf);
		if (qglGetError () != GL_NO_ERROR)
		{
			free (buf);
			return NULL;
		}
		GL_CpuCachePut (image->texnum, image->registration_sequence, buf, (int)gw, (int)gh);
		*out_w = (int)gw;
		*out_h = (int)gh;
		return buf;
	}
}

/*
================
GL_UploadSynthesizedSkin

Uploads a runtime-synthesized RGBA skin (pain, armor wear, first-person hand)
with full mipmap chain and anisotropic filtering so distant players never shimmer.
================
*/
void GL_UploadSynthesizedSkin (GLuint texnum, const byte *rgba, int w, int h, int wrap_mode)
{
	if (!texnum || !rgba || w <= 0 || h <= 0)
		return;

	GL_SelectTexture (GL_TEXTURE0_SGIS);
	qglBindTexture (GL_TEXTURE_2D, texnum);
	gl_state.currenttextures[0] = -1;
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap_mode);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap_mode);
	qglTexImage2D (GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, rgba);

	if (qglGenerateMipmap)
	{
		qglGenerateMipmap (GL_TEXTURE_2D);
		GL_SetFilter (gl_filter_min, gl_filter_max);
	}
	else
	{
		byte *mip = (byte *)malloc ((size_t)w * (size_t)h * 4u);
		if (mip)
		{
			int mw = w, mh = h, level = 0;
			memcpy (mip, rgba, (size_t)w * (size_t)h * 4u);
			while (mw > 1 || mh > 1)
			{
				if ((mw & (mw - 1)) || (mh & (mh - 1)))
					GL_MipMapNPOT (mip, mw, mh);
				else
					GL_MipMap (mip, mw, mh);
				mw = mw > 1 ? mw >> 1 : 1;
				mh = mh > 1 ? mh >> 1 : 1;
				level++;
				qglTexImage2D (GL_TEXTURE_2D, level, GL_RGBA8, mw, mh, 0, GL_RGBA, GL_UNSIGNED_BYTE, mip);
			}
			free (mip);
			GL_SetFilter (gl_filter_min, gl_filter_max);
		}
		else
		{
			GL_SetFilter (GL_LINEAR, GL_LINEAR);
		}
	}
}

/*
================
GL_TintBase

The picture's brightness copy: grey texels equal to the largest of the original's
red, green and blue, with the original's alpha. Drawn modulated by a colour it
recolours the picture by brightness. Built on CPU without glGetTexImage readbacks.
================
*/
image_t *GL_TintBase (image_t *image)
{
	image_t	*copy;
	byte	*all, *out, *src, *dst;
	char	name[MAX_QPATH];
	int		w = 0, h = 0, row, column, m;

	if (image->tint && image->tint->texnum)
	{
		image->tint->registration_sequence = registration_sequence;
		return image->tint;
	}
	if (strlen (image->name) + 6 >= sizeof(name))
		return NULL;

	all = GL_ReadImageRGBA_CPU (image, &w, &h);
	if (!all || w < 1 || h < 1)
	{
		free (all);
		return NULL;
	}

	out = (byte *) malloc ((size_t)w * (size_t)h * 4u);
	if (!out)
	{
		free (all);
		return NULL;
	}
	for (row = 0; row < h; row++)
	{
		src = all + (size_t)row * (size_t)w * 4u;
		dst = out + (size_t)row * (size_t)w * 4u;
		for (column = 0; column < w; column++, src += 4, dst += 4)
		{
			m = src[0] > src[1] ? src[0] : src[1];
			if (src[2] > m)
				m = src[2];
			dst[0] = dst[1] = dst[2] = (byte)m;
			dst[3] = src[3];
		}
	}
	free (all);

	sprintf (name, "%s#tint", image->name);
	gl_upload_raw = 1;
	copy = GL_LoadPic (name, out, w, h, it_pic, 32);
	gl_upload_raw = 0;
	free (out);

	copy->width = image->width;
	copy->height = image->height;
	copy->tint_of = image;
	image->tint = copy;
	return copy;
}


/*
================
GL_FreeImage

Deletes the texture and clears the slot
================
*/
static void GL_FreeImage (image_t *image)
{
	if (image->tint_of)
		image->tint_of->tint = NULL;
	if (image->tint)
	{
		image->tint->tint_of = NULL;
		GL_FreeImage (image->tint);
		image->tint = NULL;
	}
	if (image->rc_cpu_rgba)
	{
		free (image->rc_cpu_rgba);
		image->rc_cpu_rgba = NULL;
	}
	if (image->rc_evicted_2d && gl_evicted_wall_count > 0)
		gl_evicted_wall_count--;
	if (!image->scrap && image->texnum > 0 && (image == r_notexture || image->texnum != r_notexture->texnum))
	{
		GLuint	tid = (GLuint)image->texnum;
		GL_CpuCacheDropTex (image->texnum);
		qglDeleteTextures (1, &tid);
	}
	if (image->props)
		free (image->props);
	memset (image, 0, sizeof(*image));
}

#ifdef KP_OPTIONAL_RAGDOLL
image_t *GL_GetPainSkin (image_t *base, int level)
{
	char		path[MAX_QPATH];
	const char	*dot;
	size_t		prefix_len;
	image_t		*pain;
	float		painVal;

	if (!base || (level != 1 && level != 2) || !base->name[0] || base == r_notexture || base->pending
		|| (r_notexture && base->texnum == r_notexture->texnum))
		return base;
	/* Observe the Visuals menu pain skins slider (r_painskins):
	 * 0 = off (never show pain skins), 1 = heavier pain skin (p2), 2 = both (p1 and p2). */
	painVal = r_painskins ? r_painskins->value : 1.0f;
	if (!(painVal > 0.0f))
		return base;
	if (painVal < 2.0f && level == 1)
		level = 2;
	if (base->pain_probed[level - 1])
	{
		if (base->pain_probed[level - 1] == 2
			&& r_painskins_fallback && r_painskins_fallback->value > 0.0f)
		{
			pain = R_BuildPainSkinOverlay (base, level);
			return pain ? pain : base;
		}
		pain = base->pain_skins[level - 1];
		if (!pain)
		{
			pain = R_BuildPainSkinOverlay (base, level);
			return pain ? pain : base;
		}
		if (pain->registration_sequence)
		{
			if (!pain->pending && r_notexture && pain->texnum == r_notexture->texnum)
			{
				base->pain_skins[level - 1] = NULL;
				pain = R_BuildPainSkinOverlay (base, level);
				return pain ? pain : base;
			}
			pain->registration_sequence = registration_sequence;
			if (pain->pending)
				return base;
			return pain;
		}
		base->pain_probed[level - 1] = 0;
		base->pain_skins[level - 1] = NULL;
	}
	dot = strrchr (base->name, '.');
	if (!dot || strlen (base->name) + 2 >= sizeof(path))
	{
		base->pain_probed[level - 1] = 1;
		pain = R_BuildPainSkinOverlay (base, level);
		return pain ? pain : base;
	}
	prefix_len = (size_t)(dot - base->name);
	Com_sprintf (path, sizeof(path), "%.*sp%d%s", (int)prefix_len, base->name, level, dot);
	{
		int base_rank = (ri.FS_FileGamedir) ? ri.FS_FileGamedir (base->name) : -1;
		int pain_rank = (ri.FS_FileGamedir) ? ri.FS_FileGamedir (path) : -1;
		int stale_mod_override = (base_rank >= 0 && pain_rank >= 0 && pain_rank < base_rank);

		if (stale_mod_override && r_painskins_fallback && r_painskins_fallback->value > 0.0f)
		{
			/* Base skin was overridden by a higher-priority mod (e.g. crash/pak1.pak)
			 * without matching *p1/*p2 in that mod; skip the mismatched lower-gamedir
			 * retail pain skin and synthesize an overlay on the mod's actual base skin. */
			base->pain_skins[level - 1] = NULL;
			base->pain_probed[level - 1] = 2;
			pain = R_BuildPainSkinOverlay (base, level);
			return pain ? pain : base;
		}
		pain = GL_FindImage (path, it_sprite);
		if (pain == r_notexture || (pain && !pain->pending && r_notexture && pain->texnum == r_notexture->texnum))
			pain = NULL;
		base->pain_skins[level - 1] = pain;
		base->pain_probed[level - 1] = stale_mod_override ? 2 : 1;
		if (pain && pain->pending)
			return base;
		if (!pain)
			pain = R_BuildPainSkinOverlay (base, level);
		return pain ? pain : base;
	}
}
#endif


/*
================
GL_FreeUnusedImages

Any image that was not touched on this registration sequence
will be freed.
================
*/
void GL_FreeUnusedImages (void)
{
	int		i;
	image_t	*image;

	GL_ImageAsyncFlush (true);		// the images the loader thread has in hand are uploaded before any is freed
	GL_ClearImageNegCache ();

	// never free r_notexture, the particle texture or the rail trail texture
	r_notexture->registration_sequence = registration_sequence;
	r_particletexture->registration_sequence = registration_sequence;
	r_lasertexture->registration_sequence = registration_sequence;

	for (i = 0, image = gltextures; i < numgltextures; i++, image++)
	{
#ifdef KP_OPTIONAL_RAGDOLL
		image->pain_skins[0] = NULL;
		image->pain_skins[1] = NULL;
		image->pain_probed[0] = 0;
		image->pain_probed[1] = 0;
#endif
		if (image->registration_sequence == registration_sequence)
			continue;		// used this sequence
		if (!image->registration_sequence)
			continue;		// free image_t slot
		if (image->type == it_pic)
			continue;		// don't free pics
		GL_FreeImage (image);
	}
	R_PruneUnusedPainSkins ();
	R_PruneUnusedArmorSkins ();
	R_PruneUnusedHandSkins ();
	GL_CpuCachePrune ();
}


/*
================
GL_FreeImages

Frees every image but the fonts and the renderer's own textures, so each loads again from the game directories when
it is next drawn or registered
================
*/
void GL_FreeImages (void)
{
	int		i;
	image_t	*image;

	GL_ImageAsyncFlush (false);		// the images the loader thread has in hand are dropped with the rest
	GL_ClearImageNegCache ();
	Mod_ClearNegCache ();
	GL_CpuCacheClear ();
	R_FlushPainSkinCache ();
	R_FlushArmorSkinCache ();
	R_FlushHandSkinCache ();
	SPR_ClearImages ();
	fire_overlay_image = NULL;
	refl_window_image = NULL;
	env_spec_image = NULL;
	env_refl_image = NULL;
	env_model_image = NULL;
	for (i = 0, image = gltextures; i < numgltextures; i++, image++)
	{
		if (!image->registration_sequence)
			continue;
		if (image == r_notexture || image == r_particletexture || image == r_lasertexture)
			continue;
		if (image == draw_chars || image == font_alt || image == font_note || image == font_score)
			continue;
		GL_FreeImage (image);
	}
	memset (scrap_allocated, 0, sizeof(scrap_allocated));
	memset (scrap_texels, 0, sizeof(scrap_texels));
	scrap_dirty = true;
	GL_ResetTexEnv ();
	gl_state.currenttextures[0] = gl_state.currenttextures[1] = -1;
}


/*
===============
Draw_GetPalette
===============
*/
int Draw_GetPalette (void)
{
	int		i;
	byte	*pic, *pal;
	int		width, height;

	LoadPCX ("pics/colormap.pcx", &pic, &pal, &width, &height);
	if (!pal)
	{
		ri.Sys_Error (ERR_FATAL, "Couldn't load pics/colormap.pcx");
		return -1;
	}

	for (i = 0; i < 256; i++)
		d_8to24table[i] = LittleLong ((255u << 24) | (pal[i*3+0] << 0) | (pal[i*3+1] << 8) | (pal[i*3+2] << 16));

	d_8to24table[255] &= LittleLong (0xffffff);	// 255 is transparent

	free (pic);
	free (pal);

	return 0;
}


#define	GAMMA_SKY_EXTRA	0.4f	// community patch: the it_sky images take the vid_gamma curve with this added to its exponent

// the table of the display gamma curve with the given exponent
static void GL_BuildGammaTable (unsigned char *table, float exponent)
{
	int		i;

	for (i = 0 ; i < 256 ; i++)
	{
		float inf;

		if (exponent == 1)
		{
			table[i] = i;
			continue;
		}
		inf = 255 * pow ((i+0.5)/255.5, exponent) + 0.5;
		if (inf < 0)
			inf = 0;
		if (inf > 255)
			inf = 255;
		table[i] = inf;
	}
}

/*
===============
GL_InitImages
===============
*/
void	GL_InitImages (void)
{
	int		i, j;
	float	g;

	GL_ClearImageNegCache ();
	Mod_ClearNegCache ();
	GL_CpuCacheClear ();
	gl_evicted_wall_count = 0;
	registration_sequence = 1;
	GL_ImageAsyncInit ();
	free (gltextures);
	max_gltextures = (kp_extlimits_world && kp_extlimits_world->value != 0) ? 32768 : MAX_GLTEXTURES;
	gltextures = (image_t *)calloc ((size_t)max_gltextures, sizeof(*gltextures));
	numgltextures = 0;
	scrap_texnum = 0;
	memset (scrap_allocated, 0, sizeof(scrap_allocated));
	scrap_dirty = false;
	gl_decoded_cap = 0;
	if (!gltextures)
		ri.Sys_Error (ERR_FATAL, "GL_InitImages: out of memory");

	GL_ClarityLatch ();

	// init intensity conversions: 1 to 2
	intensity = ri.Cvar_Get ("intensity", "2", 0);

	if ( intensity->value <= 1 )
		ri.Cvar_Set( "intensity", "1" );
	else if ( intensity->value > 2 )
		ri.Cvar_Set( "intensity", "2" );

	// the gamma curve starts at 0.5
	if ( vid_gamma->value < 0.5 )
		ri.Cvar_Set( "vid_gamma", "0.5" );
	g = vid_gamma->value;

	gl_state.inverse_intensity = 1 / intensity->value;

	Draw_GetPalette ();

	GL_BuildGammaTable (gammatable, g);
	GL_BuildGammaTable (skytable, g + GAMMA_SKY_EXTRA);

	for (i=0 ; i<256 ; i++)
	{
		j = i*intensity->value;
		if (j > 255)
			j = 255;
		intensitytable[i] = j;
	}
}


/*
===============
GL_ShutdownImages
===============
*/
void	GL_ShutdownImages (void)
{
	int		i;
	image_t	*image;

	GL_ImageAsyncShutdown ();
	GL_LoadRelease ();
	GL_ClearImageNegCache ();
	Mod_ClearNegCache ();
	GL_CpuCacheClear ();
	gl_evicted_wall_count = 0;
	if (gltextures)
	{
		for (i = 0, image = gltextures; i < numgltextures; i++, image++)
		{
			if (!image->registration_sequence)
				continue;		// free image_t slot
			GL_FreeImage (image);
		}
		free (gltextures);
		gltextures = NULL;
	}
	numgltextures = 0;
	max_gltextures = 0;
	if (scrap_texnum)
	{
		qglDeleteTextures (1, &scrap_texnum);
		scrap_texnum = 0;
	}
}
