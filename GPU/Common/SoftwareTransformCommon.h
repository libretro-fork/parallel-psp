/* Copyright (c) 2012- PPSSPP Project. */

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

/* Software transform, for what the hardware backends can't draw as it is: rectangles, lines and points
 * as triangles, and triangles that need culling or clipping the way the GE does it */

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Common/TransformedVertex.h"
#include "GPU/Common/VertexDecoderCommon.h"

typedef enum SoftwareTransformAction
{
	SW_DRAW_INDEXED,
	SW_CLEAR,
	SW_CULLED /* don't draw */
} SoftwareTransformAction;

typedef struct SoftwareTransformResult
{
	u32 color;
	float depth;

	bool setStencil;
	u8 stencilValue;

	TransformedVertex *drawBuffer;
	int drawVertexCount;
	int drawIndexCount;
	bool pixelMapped;
} SoftwareTransformResult;

typedef struct SoftwareTransformParams
{
	u8 *decoded;
	TransformedVertex *transformed;
	TransformedVertex *transformedExpanded;
	ClipInfoFlags clipInfoFlags;
	bool allowClear;
	bool allowSeparateAlphaClear;
	bool everUsedEqualDepth;
} SoftwareTransformParams;

#ifdef __cplusplus
extern "C" {
#endif

/* Converts an index buffer to make the provoking vertex the last.
 * In-place. So, better not be doing this on GPU memory!
 * TODO: We could do this already during index decode. */
void index_provoking_last_to_first(int prim, u16 *inds, int indsSize);

/* indsSize is in indices, not bytes.
 * NOTE: In case of clipping, this might write extra vertices after params->transformed.
 * NOTE: Does not handle line strips, triangle strips or triangle fans - generate indices for those beforehand.
 * The output is always an indexed triangle list, no matter the input primitive, at a new place in inds. */
SoftwareTransformAction software_transform(const SoftwareTransformParams *params, int prim, u32 vertType, const DecVtxFormat *fmt, int numDecodedVerts, int vertsSize, int vertexCount, u16 **inds, int indsSize, SoftwareTransformResult *result);

/* This normalizes a set of vertices in any format to SimpleVertex format, by processing away morphing AND skinning.
 * The rest of the transform pipeline like lighting will go as normal, either hardware or software.
 * They are decoded into buf first. Returns the new vertex type. */
u32 normalize_vertices(SimpleVertex *sverts, u8 *buf, const u8 *src, int lowerBound, int upperBound, const UVScale *uvScale, const VertexDecoder *dec, u32 vertType);

#ifdef __cplusplus
}
#endif
