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

/* Whether what a draw or a BBOX command covers can be seen at all, from its vertices */

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/TransformedVertex.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/ge_constants.h"

/* What bbox_visible() needs, for up to 1025 vertices */
#define BBOX_SCRATCH_SIZE (256 * 1024)

#ifdef __cplusplus
extern "C" {
#endif

/* It does the simplest and safest test possible: If all points of a bbox is outside a single of
 * our clipping planes, we reject the box. Tighter bounds would be desirable but would take more calculations.
 * The name is a slight misnomer, because any bounding shape will work, not just boxes. */
bool bbox_visible(u8 *scratch, const void *vdata, const void *inds, int count, const VertexDecoder *dec, u32 vertType);

/* This is a less accurate version, but faster. Can have more false positives. Also finds out what clipping the draw needs.
 * NOTE: This doesn't handle through-mode, morph or skinning. */
bool bbox_visible_fast(const float *cullMatrix, const void *vdata, const void *inds, int count, const VertexDecoder *dec, u32 vertType, ClipInfoFlags *flags);

/* Against the scissor, in through mode, without morph or skinning */
bool bbox_visible_through(GEPrimitiveType prim, const void *vdata, const void *inds, int count, const VertexDecoder *dec, u32 vertType, int *bytesRead, ClipInfoFlags *flags);

/* How far right and down a through mode draw reaches, within the scissor. False if that can't be told, or is nothing */
bool bbox_through_size(GEPrimitiveType prim, const void *vdata, const void *inds, int count, const VertexDecoder *dec, u32 vertType, int *width, int *height);

#ifdef __cplusplus
}
#endif
