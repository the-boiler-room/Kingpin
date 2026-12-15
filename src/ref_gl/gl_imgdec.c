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

#include "gl_imgdec.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_MAX_DIMENSIONS 8192

// stb_image is third-party code: silence its warnings here only
#if defined _MSC_VER
#pragma warning (push, 0)
#elif defined __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb_image.h"
#if defined _MSC_VER
#pragma warning (pop)
#elif defined __GNUC__
#pragma GCC diagnostic pop
#endif

/*
A PNG file whose chunks, up to the last one, each with the length its header declares, fit inside the file. The decoder grows its image data buffer
to the length of an IDAT chunk's header before it reads the data, so a short file that declares a long chunk is refused here.
*/
static int GL_PNGChunksFit (const unsigned char *buf, int len)
{
	static const unsigned char	signature[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
	unsigned	length;
	int			pos;

	if (len < 8 || memcmp (buf, signature, 8))
		return 1;		// not a PNG: the decoder says what it is
	for (pos = 8 ; len - pos >= 8 ; pos += 12 + (int)length)
	{
		length = (unsigned)buf[pos] << 24 | (unsigned)buf[pos + 1] << 16 | (unsigned)buf[pos + 2] << 8 | buf[pos + 3];
		if (length > (unsigned)(len - pos - 8))
			return 0;
		if (length > (unsigned)(len - pos - 12) || !memcmp (buf + pos + 4, "IEND", 4))
			break;		// the last chunk has no room for its checksum, or is the end: the decoder stops there
	}
	return 1;
}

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
	if (!GL_PNGChunksFit (buf, len))
	{
		if (reason)
			*reason = "a chunk is longer than the file";
		return NULL;
	}
	pixels = stbi_load_from_memory (buf, len, width, height, &channels, 4);
	if (!pixels && reason)
		*reason = stbi_failure_reason ();
	return pixels;
}
