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


/* Collects the game's draws, decodes their vertices, and hands them to the backend at a flush */

#pragma once

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "GPU/Common/BoundingBox.h"
#include "GPU/Common/DepthRaster.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/IndexGenerator.h"
#include "GPU/Common/ShaderBindings.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/TransformedVertex.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/GPUState.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
	VERTEX_BUFFER_MAX = 65536,
	/* 36 is sizeof(SimpleVertex). */
	DECODED_VERTEX_BUFFER_SIZE = VERTEX_BUFFER_MAX * 2 * 36,
	/* 6 for splines, another 6 for points and lines from those, 2 bytes each */
	DECODED_INDEX_BUFFER_SIZE = VERTEX_BUFFER_MAX * 6 * 6 * 2,
	/* An index of these has to fit into DeferredInds::vertDecodeIndex. */
	MAX_DEFERRED_DRAW_VERTS = 128,
	/* Monster Hunter has a lot of indexed draws that become one. */
	MAX_DEFERRED_DRAW_INDS = 512
};

typedef enum FBOTexState {
	FBO_TEX_NONE,
	FBO_TEX_COPY_BIND_TEX,
	FBO_TEX_READ_FRAMEBUFFER
} FBOTexState;

typedef struct DeferredVerts {
	const void *verts;
	UVScale uvScale;
	u32 vertexCount;
	u16 indexLowerBound;
	u16 indexUpperBound;
} DeferredVerts;

typedef struct DeferredInds {
	const void *inds;
	u32 vertexCount;
	u8 vertDecodeIndex;     /* of drawVerts */
	u8 indexType;
	bool clockwise;
	GEPrimitiveType prim;
	u16 offset;
} DeferredInds;

struct draw_engine;

/* What a backend does. All but flush may be NULL. */
typedef struct draw_engine_ops {
	/* Draws what was collected. */
	void (*flush)(struct draw_engine *de);
	/* Instead of draw_engine_submit(), for curves */
	void (*submit)(struct draw_engine *de, const void *verts, const void *inds, GEPrimitiveType prim, int vertexCount, u32 vertTypeID, int *bytesRead);
	/* Vertices the display list has transformed itself. There is a way to do it for all. */
	void (*submit_imm)(struct draw_engine *de, GEPrimitiveType prim, const TransformedVertex *vertices, int vertexCount, int cullMode, bool continuation);
	void (*config_changed)(struct draw_engine *de);
	void (*device_lost)(struct draw_engine *de);
	void (*device_restore)(struct draw_engine *de, DrawContext *draw);
	/* For the temporal upscaler, of the frame that is shown from fbo */
	void (*motion_vectors)(struct draw_engine *de, DrawFramebuffer *fbo, const struct tu_frame *frame);
} draw_engine_ops_t;

typedef struct draw_engine {
	const draw_engine_ops_t *ops;

	bool hardwareTransform;
	/* Any change of a parameter flushes, except in the software renderer. */
	bool flushOnParams;
	bool decoderJit;
	/* By vertex type, of array/rhmap.h */
	VertexDecoder **decoders;
	VertexDecoderOptions decoderOptions;

	/* Memory for one flush */
	u8 *decoded;
	u16 *decIndex;
	u8 *bboxScratch;
	TransformedVertex *transformed;
	TransformedVertex *transformedExpanded;

	/* Vertices are decoded at the flush, but at each draw if they are skinned while decoding. */
	DeferredVerts drawVerts[MAX_DEFERRED_DRAW_VERTS];
	u32 drawVertexOffsets[MAX_DEFERRED_DRAW_VERTS];
	DeferredInds drawInds[MAX_DEFERRED_DRAW_INDS];
	int numDrawVerts;
	int numDrawInds;
	int vertexCountInDrawCalls;
	/* What software transform makes of points, lines and rectangles, and what is to be decoded. Past
	 * VERTEX_BUFFER_MAX of either there is a flush. */
	int expandedVertsInDrawCalls;
	int numVertsToDecode;
	int decodeVertsCounter;
	int decodeIndsCounter;
	int numDecodedVerts;
	int seenPrims;          /* bits */
	bool anyCCWOrIndexed;
	index_gen_t indexGen;
	GEPrimitiveType prevPrim;

	const VertexDecoder *decoder;
	u32 lastVType;          /* the decoder's */

	/* Curves that are drawn again are only tessellated once. */
	curve_cache_t *curveCache;
	/* NULL if the game doesn't need it */
	depth_raster_t *depthRaster;

	/* For the backends */
	bool everUsedEqualDepth;
	bool everUsedExactEqualDepth;
	bool invalidationCallbackInstalled;
	bool fboTexBound;
	bool lastUseHwTransform;
	ClipInfoFlags clipFlags;
	ClipInfoFlags lastClipFlags;    /* at the last flush */
	u64 dirtyRequiresRecheck;       /* what is to be dirty after the state is worked out */
	ComputedPipelineState pipelineState;
} draw_engine_t;

/* From zeros. ops is to be set before. */
void draw_engine_init(draw_engine_t *de);
void draw_engine_free(draw_engine_t *de);
void draw_engine_config_changed(draw_engine_t *de);
void draw_engine_device_lost(draw_engine_t *de);
void draw_engine_device_restore(draw_engine_t *de, DrawContext *draw);

VertexDecoder *draw_engine_decoder(draw_engine_t *de, u32 vertTypeID);
/* vertTypeID is of GetVertTypeID(). False if nothing is drawn */
bool draw_engine_submit(draw_engine_t *de, const void *verts, const void *inds, GEPrimitiveType prim, int vertexCount, const VertexDecoder *dec, u32 vertTypeID, bool clockwise, int *bytesRead, ClipInfoFlags clipFlags);
/* Takes more PRIM commands into the last draw, as many as it returns. */
int draw_engine_extend(draw_engine_t *de, const u32 *cmd, const u32 *stall, const VertexDecoder *dec, bool clockwise, int *bytesRead, bool isTriangle, ClipInfoFlags clipFlags);
void draw_engine_skip(draw_engine_t *de, GEPrimitiveType prim, int vertexCount, const VertexDecoder *dec, int *bytesRead);
void draw_engine_submit_curve(draw_engine_t *de, const void *control_points, const void *indices, curve_t *curve, u32 vertType, int *bytesRead);
void draw_engine_submit_imm(draw_engine_t *de, GEPrimitiveType prim, const TransformedVertex *vertices, int vertexCount, int cullMode, bool continuation);
/* Decodes what is collected if that skins, before the matrices change. */
void draw_engine_flush_skin(draw_engine_t *de);

/* For the backends' flushes */
bool draw_engine_can_transform(const draw_engine_t *de, int prim);
int draw_engine_verts_to_decode(const draw_engine_t *de);
void draw_engine_decode_verts(draw_engine_t *de, const VertexDecoder *dec, u8 *dest);
/* How many there are */
int draw_engine_decode_inds(draw_engine_t *de);
/* How many indices that writes at most, with the room that the wide stores of the generator take */
int draw_engine_index_bound(const draw_engine_t *de);
/* Whether it can be drawn without indices */
bool draw_engine_pure(const draw_engine_t *de);
void draw_engine_indices(draw_engine_t *de, GEPrimitiveType *prim, int *numVerts, int *maxIndex, bool *useElements, bool forceIndexed);
/* The same straight into memory that they are drawn from, with room for draw_engine_index_bound(): decIndex isn't
 * written, and nothing is read back. */
void draw_engine_indices_to(draw_engine_t *de, u16 *dest, GEPrimitiveType *prim, int *numVerts, int *maxIndex, bool *useElements);
/* Everything collected is drawn, or given up. */
void draw_engine_drawn(draw_engine_t *de);
/* The software depth buffer, of vertices that are in memory still, or decoded */
void draw_engine_depth_raw(draw_engine_t *de, GEPrimitiveType prim, int vertexCount);
void draw_engine_depth_decoded(draw_engine_t *de, GEPrimitiveType prim, int vertexCount);
/* Whether the flush is drawn with hardware transform, with what that and the clipping make dirty. software: Something
 * else asks for it not to be. */
bool draw_engine_choose_transform(draw_engine_t *de, GEPrimitiveType prim, bool software);
/* Whether all the vertices of the draw have full alpha, after its decode */
void draw_engine_note_alpha(const draw_engine_t *de);
/* Software transform of all that is decoded. */
SoftwareTransformAction draw_engine_transform(draw_engine_t *de, GEPrimitiveType prim, int vertexCount, u16 **inds, bool allowClear, bool allowSeparateAlphaClear, SoftwareTransformResult *result);
/* How the shader gets at the framebuffer that it blends with */
FBOTexState draw_engine_read_framebuffer(void);

static INLINE int draw_engine_remaining_indices(const draw_engine_t *de, const u16 *inds)
{
	return DECODED_INDEX_BUFFER_SIZE / sizeof(u16) - (int)(inds - de->decIndex);
}

static INLINE void draw_engine_note_depth_test(draw_engine_t *de, GEComparison comp)
{
	if (comp == GE_COMP_EQUAL)
		de->everUsedExactEqualDepth = true;
	if (comp == GE_COMP_EQUAL || comp == GE_COMP_NOTEQUAL || comp == GE_COMP_LEQUAL || comp == GE_COMP_GEQUAL)
		de->everUsedEqualDepth = true;
}

#ifdef __cplusplus
}
#endif
