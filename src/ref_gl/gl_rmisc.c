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
// r_misc.c

#include "gl_local.h"
#include "gl_vr.h"
#include "gl_imgenc.h"

/*
==================
R_InitParticleTexture
==================
*/
byte	dottexture[8][8] =
{
	{0,0,0,0,0,0,0,0},
	{0,0,1,1,0,0,0,0},
	{0,1,1,1,1,0,0,0},
	{0,1,1,1,1,0,0,0},
	{0,0,1,1,0,0,0,0},
	{0,0,0,0,0,0,0,0},
	{0,0,0,0,0,0,0,0},
	{0,0,0,0,0,0,0,0},
};

/*
==================
R_InitLaserTexture

The rail trail's texture, white with its shape in the alpha (a sine squared along the strip and across it). Left half, 16
columns by 16 rows: the strip, rising over the first 8 columns and flat after them. Right half: the flare, a bump that
peaks in the middle, brightened by half and clamped.
==================
*/
static void R_InitLaserTexture (void)
{
	int		column, row, a, strip;
	float	across, along;
	byte	pixels[16][32][4];

	for (row = 0; row < 16; row++)
	{
		across = sin (row * M_PI / 15);
		across *= across;
		strip = (int)(255 * across);
		for (column = 0; column < 32; column++)
		{
			along = sin ((column & 15) * M_PI / 15);
			along *= along;
			if (column < 8)
				a = (int)(along * across * 255);
			else if (column < 16)
				a = strip;
			else
				a = (int)(along * across * 255 * 1.5f);
			pixels[row][column][0] = 255;
			pixels[row][column][1] = 255;
			pixels[row][column][2] = 255;
			pixels[row][column][3] = (byte)(a > 255 ? 255 : a);
		}
	}
	r_lasertexture = GL_LoadPic ("***r_laser***", (byte *)pixels, 32, 16, it_kp_1, 32);
	GL_Bind (r_lasertexture->texnum);
	qglTexParameteri (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, 0x812F /* GL_CLAMP_TO_EDGE */);
}

void R_InitParticleTexture (void)
{
	int		column, row;
	byte	pixels[8][8][4];

	// particle texture: a plain dot, its shape carried by the alpha
	for (column = 0; column < 8; column++)
	{
		for (row = 0; row < 8; row++)
		{
			pixels[row][column][0] = 255;
			pixels[row][column][1] = 255;
			pixels[row][column][2] = 255;
			pixels[row][column][3] = dottexture[column][row] * 255;
		}
	}
	r_particletexture = GL_LoadPic ("***particle***", (byte *)pixels, 8, 8, it_kp_1, 32);

	// stand-in for missing textures: an opaque red dot pattern
	for (column = 0; column < 8; column++)
	{
		for (row = 0; row < 8; row++)
		{
			pixels[row][column][0] = dottexture[column&3][row&3] * 255;
			pixels[row][column][1] = 0;
			pixels[row][column][2] = 0;
			pixels[row][column][3] = 255;
		}
	}
	r_notexture = GL_LoadPic ("***r_notexture***", (byte *)pixels, 8, 8, it_wall, 32);

	R_InitLaserTexture ();
}


/* 
============================================================================== 
 
						SCREEN SHOTS 
 
============================================================================== 
*/ 

typedef struct _TargaHeader {
	unsigned char 	id_length, colormap_type, image_type;
	unsigned short	colormap_index, colormap_length;
	unsigned char	colormap_size;
	unsigned short	x_origin, y_origin, width, height;
	unsigned char	pixel_size, attributes;
} TargaHeader;


/* 
================== 
GL_ScreenShot_f
================== 
*/  
static void GL_ScreenShotBaseDir (char *out, size_t out_size)
{
	const char	*gd = ri.FS_Gamedir ();
	size_t		len;

	if (!gd || !gd[0])
	{
		Com_sprintf (out, (int)out_size, "./main");
		return;
	}
	Com_sprintf (out, (int)out_size, "%s", gd);
	len = strlen (out);
	while (len > 1 && (out[len - 1] == '/' || out[len - 1] == '\\'))
		out[--len] = 0;
	if (!strcmp (out, ".") || !strcmp (out, "/") || !strcmp (out, "\\"))
		Com_sprintf (out, (int)out_size, "./main");
}

// true if a screenshot with this name and number exists in any of the formats
static qboolean GL_ScreenShotTaken (const char *baseDir, const char *baseName, int number)
{
	static const char	*extensions[3] = { "tga", "png", "jpg" };
	char		path[MAX_OSPATH];
	FILE		*file;
	int			index;

	for (index = 0; index < 3; index++)
	{
		Com_sprintf (path, sizeof(path), "%s/scrnshot/%s%03i.%s", baseDir, baseName, number, extensions[index]);
		file = fopen (path, "rb");
		if (file)
		{
			fclose (file);
			return true;
		}
	}
	return false;
}

void GL_ScreenShot_f (void)
{
	static cvar_t	*qualityCvar;
	static cvar_t	*nameCvar;
	static cvar_t	*formatCvar;
	char		baseDir[MAX_OSPATH];
	char		baseName[64];
	char		fileName[80];
	char		path[MAX_OSPATH];
	const char	*extension;
	byte		*pixels;
	int			quality, format, number;
	qboolean	quiet;

	if (!qualityCvar)
	{
		qualityCvar = ri.Cvar_Get ("screenshot_quality", "95", CVAR_ARCHIVE);
		nameCvar = ri.Cvar_Get ("screenshot_name", "0", CVAR_ARCHIVE);
		formatCvar = ri.Cvar_Get ("screenshot_format", "", CVAR_ARCHIVE);
	}

	quiet = (ri.Cmd_Argc () > 1 && !Q_stricmp (ri.Cmd_Argv (1), "nomsg"));

	// output format: quality > 0 = JPEG; quality == 0 = TGA (MH Patch v12 default) unless screenshot_format is explicitly "png"
	quality = (int)qualityCvar->value;
	if (quality > 0)
	{
		format = GL_IMG_JPG;
		extension = "jpg";
	}
	else if (!Q_stricmp (formatCvar->string, "png"))
	{
		format = GL_IMG_PNG;
		extension = "png";
	}
	else
	{
		format = GL_IMG_TGA;
		extension = "tga";
	}

	// base name: "kingpin", or the map name when asked for
	strcpy (baseName, "kingpin");
	if (nameCvar->value && r_worldmodel && r_worldmodel->name[0])
	{
		char	*mapName, *suffix;

		mapName = strrchr (r_worldmodel->name, '/');
		mapName = mapName ? mapName + 1 : r_worldmodel->name;
		strncpy (baseName, mapName, sizeof(baseName) - 1);
		baseName[sizeof(baseName) - 1] = 0;
		suffix = strrchr (baseName, '.');
		if (suffix)
			*suffix = 0;
	}

	// create the game and scrnshot directories if they don't exist
	GL_ScreenShotBaseDir (baseDir, sizeof(baseDir));
	Sys_Mkdir (baseDir);
	Com_sprintf (path, sizeof(path), "%s/scrnshot", baseDir);
	Sys_Mkdir (path);

	// find the first number not taken in any of the formats
	for (number = 0; number < 1000; number++)
	{
		if (!GL_ScreenShotTaken (baseDir, baseName, number))
			break;
	}
	if (number == 1000)
	{
		ri.Con_Printf (PRINT_ALL, "SCR_ScreenShot_f: Couldn't create a file\n");
		return;
	}

	Com_sprintf (fileName, sizeof(fileName), "%s%03i.%s", baseName, number, extension);
	Com_sprintf (path, sizeof(path), "%s/scrnshot/%s", baseDir, fileName);

	pixels = malloc (vid.width * vid.height * 3);
	if (!pixels)
		return;

	qglPixelStorei (GL_PACK_ALIGNMENT, 1);
	qglReadPixels (0, 0, vid.width, vid.height, GL_RGB, GL_UNSIGNED_BYTE, pixels);

	if (!GL_WriteImage (path, pixels, vid.width, vid.height, 1, format, quality))
		ri.Con_Printf (PRINT_ALL, "SCR_ScreenShot_f: Couldn't write %s\n", fileName);
	else if (!quiet)
		ri.Con_Printf (PRINT_ALL, "Wrote %s\n", fileName);

	free (pixels);
}

/*
** GL_Strings_f
*/
void GL_Strings_f( void )
{
	ri.Con_Printf (PRINT_ALL, "GL_VENDOR: %s\n", gl_config.vendor_string );
	ri.Con_Printf (PRINT_ALL, "GL_RENDERER: %s\n", gl_config.renderer_string );
	ri.Con_Printf (PRINT_ALL, "GL_VERSION: %s\n", gl_config.version_string );
	ri.Con_Printf (PRINT_ALL, "GL_EXTENSIONS: %s\n", gl_config.extensions_string );
}

/*
** GL_SetDefaultState
*/
void GL_SetDefaultState (void)
{
	qglClearColor (1, 0, 0.5, 0.5);
	qglCullFace (GL_FRONT);
	qglEnable (GL_TEXTURE_2D);

	qglDisable (GL_ALPHA_TEST);
	qglAlphaFunc (GL_GREATER, 0.60f);

	qglDisable (GL_DEPTH_TEST);
	qglDisable (GL_CULL_FACE);
	qglDisable (GL_BLEND);

	qglColor4f (1, 1, 1, 1);

	qglPolygonMode (GL_FRONT_AND_BACK, GL_FILL);
	qglShadeModel (GL_FLAT);

	GL_TextureMode (gl_texturemode->string);

	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, gl_filter_min);
	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, gl_filter_max);

	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
	qglTexParameterf (GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

	qglBlendFunc (GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

	GL_ResetTexEnv ();
	GL_TexEnv (GL_REPLACE);

	if (qglPointParameterfEXT)
	{
		float	attenuations[3];

		attenuations[0] = gl_particle_att_a->value;
		attenuations[1] = gl_particle_att_b->value;
		attenuations[2] = gl_particle_att_c->value;

		qglEnable (GL_POINT_SMOOTH);
		qglPointParameterfEXT (GL_POINT_SIZE_MIN_EXT, gl_particle_min_size->value);
		qglPointParameterfEXT (GL_POINT_SIZE_MAX_EXT, gl_particle_max_size->value);
		qglPointParameterfvEXT (GL_DISTANCE_ATTENUATION_EXT, attenuations);
	}

	GL_UpdateSwapInterval ();
}

void GL_UpdateSwapInterval( void )
{
	if ( GL_VR_IsActive () )
	{
		gl_swapinterval->modified = false;
		QGL_SetSwapInterval (0);
		return;
	}
	if ( gl_swapinterval->modified )
	{
		gl_swapinterval->modified = false;

		if ( !gl_state.stereo_enabled ) 
		{
			int interval = (int)gl_swapinterval->value;

			if ( !QGL_SetSwapInterval( interval ) && interval < 0 )
			{
				ri.Con_Printf( PRINT_ALL, "gl_swapinterval %d (adaptive) needs " QGL_SWAP_CONTROL_TEAR ", using 1\n", interval );
				QGL_SetSwapInterval( 1 );
			}
		}
	}
}


/*
=================
R_LogQ

s quoted for a logfmt value (kplog.h) when it holds a space, quote, '=', backslash or control character
(as the exe's KPLog_Q); 8 rotating buffers
=================
*/
const char *R_LogQ (const char *s)
{
	static char		bufs[8][1024];
	static int		which;
	char			*o, *b;
	const unsigned char	*p;
	int				need;

	b = bufs[which++ & 7];
	if (!s)
		s = "";
	need = !*s;
	for (p = (const unsigned char *)s ; *p && !need ; p++)
		if (*p <= ' ' || *p == '"' || *p == '=' || *p == '\\' || *p >= 127)
			need = 1;
	if (!need)
	{
		Com_sprintf (b, sizeof(bufs[0]), "%s", (char *)s);
		return b;
	}
	o = b;
	*o++ = '"';
	for (p = (const unsigned char *)s ; *p && o < b + sizeof(bufs[0]) - 6 ; p++)
	{
		unsigned c = *p & 0x7f;

		if (c == '"' || c == '\\')
		{
			*o++ = '\\';
			*o++ = (char)c;
		}
		else if (c < ' ' || c == 127)
			o += sprintf (o, "\\x%02x", c);
		else
			*o++ = (char)c;
	}
	*o++ = '"';
	*o = 0;
	return b;
}
