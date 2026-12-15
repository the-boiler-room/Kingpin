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
gl_cgltf.c: the glTF 2.0 parser of the glTF replacement models (gl_rmgltf.c).

Parser: cgltf v1.15 (Johannes Kuhlmann et al.), vendored as cgltf.h with the upstream fixes CREDITS.md lists.
  version : 1.15 (CGLTF_VERSION 1.15, single header)
  licence : MIT, see the end of cgltf.h
Only this file defines CGLTF_IMPLEMENTATION; gl_rmgltf.c includes cgltf.h for the declarations. The renderer parses from
memory (the buffer ri.FS_LoadFile returns, so files inside .pak work): cgltf_parse, then cgltf_load_buffers for the GLB's own
BIN chunk and base64 data: URIs. Reading a file next to the .glb is not supported: the file read callback the loader passes
always fails (gl_rmgltf.c, Gltf_NoRead).
*/

#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <math.h>

#define CGLTF_IMPLEMENTATION

// cgltf is third-party code: silence its warnings here only
#if defined _MSC_VER
#pragma warning (push, 0)
#elif defined __GNUC__
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#endif
#include "cgltf.h"
#if defined _MSC_VER
#pragma warning (pop)
#elif defined __GNUC__
#pragma GCC diagnostic pop
#endif
