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

/* Reads vertices, transforms and lights them, and hands their primitives to the clipper */

#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Software/SoftDirty.h"
#include "GPU/Software/SoftVertex.h"
#include "GPU/ge_constants.h"

typedef struct TransformUnit TransformUnit;

#ifdef __cplusplus
extern "C" {
#endif

/* NULL without enough memory */
TransformUnit *transform_unit_create(void);
void transform_unit_free(TransformUnit *unit);

/* dec is the decoder of vertex_type. bytes_read may be NULL. */
void transform_unit_submit(TransformUnit *unit, const VertexDecoder *dec, const void *vertices, const void *indices, GEPrimitiveType prim_type, int vertex_count, u32 vertex_type, int *bytes_read);
void transform_unit_submit_imm(TransformUnit *unit, const VertexDecoder *dec, const ClipVertexData *vert, u32 vertex_type);

void transform_unit_flush(TransformUnit *unit);
void transform_unit_flush_if_overlap(TransformUnit *unit, bool modifying, u32 addr, u32 stride, u32 w, u32 h);
void transform_unit_notify_clut(TransformUnit *unit, const void *src);
void transform_unit_notify_tex_flush(TransformUnit *unit);

void transform_unit_set_dirty(TransformUnit *unit, SoftDirty flags);
SoftDirty transform_unit_get_dirty(const TransformUnit *unit);

/* The screen position of clip coordinates. Sets the flag if that's out of range, and leaves it otherwise. */
ScreenCoords clip_to_screen(const float *clippos, bool *outside_range);

#ifdef __cplusplus
}
#endif
