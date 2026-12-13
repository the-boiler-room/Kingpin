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
gl_imgdec.c: PNG / JPEG decoding for the renderer.

Decoder: stb_image v2.34 (Sean Barrett et al.), vendored unmodified as stb_image.h.
  version : 2.34 (STBI_VERSION 1)
  SHA-256 : dfc2aadda6295f67f677587773f25e5bf8c8ad427ed0db7c518525c91e72e020
  licence : MIT / public domain (dual), see the end of stb_image.h
Only the PNG and JPEG decoders are compiled, and only memory decoding (the buffer ri.FS_LoadFile returns, so files inside
.pak work). Images above GL_IMGDEC_MAX_DIM in either direction are rejected by the decoder before any allocation.
*/

#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 8192

// stb_image is third-party code: silence its warnings here only
#pragma warning (push, 0)
#include "stb_image.h"
#pragma warning (pop)

/*
RGBA8, top row first, malloc'ed (free with free, as GL_FindImage frees LoadTGA's buffer); NULL on failure.
Always 4 channels: an image without alpha comes back with alpha 255 (what LoadTGA produces for 24-bit files).
16-bit PNG is reduced to 8 bits by the decoder; gamma chunks and colour profiles are ignored.
On failure *reason (if not NULL) points at the decoder's short reason string.
*/
unsigned char *GL_DecodeImage (const unsigned char *buf, int len, int *width, int *height, const char **reason)
{
	unsigned char	*pixels;
	int				channels;

	if (reason)
		*reason = NULL;
	if (!buf || len < 8)
	{
		if (reason)
			*reason = "file too short";
		return NULL;
	}
	pixels = stbi_load_from_memory (buf, len, width, height, &channels, 4);
	if (!pixels && reason)
		*reason = stbi_failure_reason ();
	return pixels;
}
