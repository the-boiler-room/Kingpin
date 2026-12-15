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
gl_imgenc.c: the one image writer of the renderer (screenshots, r_shot, the r_fxtest / r_modeltest pictures).

Encoder: stb_image_write v1.19 (Sean Barrett et al.), vendored unmodified as stb_image_write.h.
  source  : https://github.com/nothings/stb, commit 6b5799bae8a1fe3792691ef4b72ae26434c3e799 (stb_image_write.h at that commit)
  SHA-256 : 5d89edc8bffd848f3e138b2a1dbec67aadbed591894bde16ade7c83dc233af9b
  licence : MIT / public domain (dual), see the end of stb_image_write.h
Only the PNG and JPEG writers are used, writing through a callback (no stdio in stb). TGA is written here, byte for byte as the
writers it replaces (uncompressed 24-bit, 18-byte header, no image id).
*/

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#define STBIW_WINDOWS_UTF8

// stb_image_write is third-party code: silence its warnings here only
#if defined _MSC_VER
#pragma warning (push, 0)
#elif defined __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "stb_image_write.h"
#if defined _MSC_VER
#pragma warning (pop)
#elif defined __GNUC__
#pragma GCC diagnostic pop
#endif

#include "gl_imgenc.h"

static void GL_ImgFileWrite (void *context, void *data, int size)
{
	fwrite (data, 1, size, (FILE *)context);
}

/*
rgb: w x h RGB8 pixels, rows bottom-up (glReadPixels order) when bottomup, else top-down. format GL_IMG_TGA / PNG / JPG; quality 1..100
for JPEG. Returns 1 when the file was written.
*/
int GL_WriteImage (const char *path, const unsigned char *rgb, int w, int h, int bottomup, int format, int quality)
{
	FILE			*f;
	unsigned char	*tmp = NULL;
	const unsigned char	*src = rgb;
	int				ok = 1, x, y;

	if (!rgb || w <= 0 || h <= 0)
		return 0;
	f = fopen (path, "wb");
	if (!f)
		return 0;

	if (format == GL_IMG_TGA)
	{
		// TGA keeps the input's row order: attribute 0x20 (top-left origin) for top-down rows, 0 for bottom-up
		unsigned char	hdr[18];
		unsigned char	*row = (unsigned char *)malloc ((size_t)w * 3);

		memset (hdr, 0, sizeof(hdr));
		hdr[2] = 2;
		hdr[12] = w & 255; hdr[13] = (w >> 8) & 255; hdr[14] = h & 255; hdr[15] = (h >> 8) & 255;
		hdr[16] = 24;
		hdr[17] = bottomup ? 0 : 0x20;
		fwrite (hdr, 1, 18, f);
		if (!row)
			ok = 0;
		for (y = 0; ok && y < h; y++)
		{
			const unsigned char	*s = rgb + (size_t)y * w * 3;

			for (x = 0; x < w; x++)
			{
				row[x * 3] = s[x * 3 + 2];
				row[x * 3 + 1] = s[x * 3 + 1];
				row[x * 3 + 2] = s[x * 3];
			}
			fwrite (row, 1, (size_t)w * 3, f);
		}
		free (row);
	}
	else
	{
		if (bottomup)
		{
			tmp = (unsigned char *)malloc ((size_t)w * h * 3);
			if (!tmp)
			{
				fclose (f);
				return 0;
			}
			for (y = 0; y < h; y++)
				memcpy (tmp + (size_t)y * w * 3, rgb + (size_t)(h - 1 - y) * w * 3, (size_t)w * 3);
			src = tmp;
		}
		if (format == GL_IMG_JPG)
			ok = stbi_write_jpg_to_func (GL_ImgFileWrite, f, w, h, 3, src, quality < 1 ? 1 : quality > 100 ? 100 : quality);
		else
			ok = stbi_write_png_to_func (GL_ImgFileWrite, f, w, h, 3, src, w * 3);
		free (tmp);
	}
	if (fclose (f) != 0)
		ok = 0;
	if (!ok)
		remove (path);
	return ok != 0;
}
