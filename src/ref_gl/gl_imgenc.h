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

// gl_imgenc.c: the renderer's one image writer
#ifndef GL_IMGENC_H
#define GL_IMGENC_H

#define	GL_IMG_TGA	0
#define	GL_IMG_PNG	1
#define	GL_IMG_JPG	2

int GL_WriteImage (const char *path, const unsigned char *rgb, int w, int h, int bottomup, int format, int quality);

#endif
