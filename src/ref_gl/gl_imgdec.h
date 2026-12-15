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

// gl_imgdec.c: the renderer's one PNG and JPEG decoder
#ifndef GL_IMGDEC_H
#define GL_IMGDEC_H

unsigned char *GL_DecodeImage (const unsigned char *buf, int len, int *width, int *height, const char **reason);

#endif
