/* Copyright (c) 2013- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#pragma once

/* Specialized, very limited depth-only rasterizer.
 * Meant to run in parallel with hardware rendering, in games that read back the depth buffer
 * for effects like lens flare.
 * So, we can be quite inaccurate without any issues, and skip a lot of functionality. */

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/ge_constants.h"

typedef struct depth_raster_t depth_raster_t;

#ifdef __cplusplus
extern "C" {
#endif

/* NULL if the game doesn't need it, or if this CPU is too slow for it. */
depth_raster_t *depth_raster_create(void);
void depth_raster_free(depth_raster_t *raster);

/* Queues a draw with the depth state as it is now. For vertices that aren't decoded: begin with how many there will be, then
 * transform each range of them, and end. begin is false if the draw has no use or room. */
bool depth_raster_begin(depth_raster_t *raster, GEPrimitiveType prim, int count, int numVerts);
void depth_raster_transform(depth_raster_t *raster, const void *verts, int lowerBound, int upperBound, const VertexDecoder *dec);
void depth_raster_end(depth_raster_t *raster, const u16 *inds);

/* The same all at once, of vertices that have been decoded */
void depth_raster_decoded(depth_raster_t *raster, GEPrimitiveType prim, const u8 *decoded, int numVerts, const VertexDecoder *dec, const u16 *inds, int count);

/* Draws what is queued. */
void depth_raster_flush(depth_raster_t *raster);

#ifdef __cplusplus
}
#endif
