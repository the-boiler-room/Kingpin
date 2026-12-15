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
// sha256.h: SHA-256 (FIPS 180-4), one implementation for the engine, the renderer and the tests
#ifndef SHA256_H
#define SHA256_H

#include <stddef.h>
#include <stdint.h>

#define SHA256_HEX	65		// 64 lower-case hex digits and a terminator

typedef struct
{
	uint32_t		h[8];
	unsigned char	buf[64];
	uint64_t		len;
	size_t			used;
} sha256_t;

void	SHA256_Init (sha256_t *c);
void	SHA256_Update (sha256_t *c, const void *data, size_t n);
void	SHA256_Hex (sha256_t *c, char *hex);
void	SHA256_Of (const void *data, size_t n, char *hex);

#endif
