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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <array/rhmap.h>
#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Common/LogOnce.h"
#include "Common/MemoryUtil.h"
#include "Core/Config.h"
#include "GPU/Common/DrawEngineCommon.h"

#define TRANSFORMED_VERTEX_BUFFER_SIZE (VERTEX_BUFFER_MAX * sizeof(TransformedVertex))

/* As many as a display list can have */
#define MAX_IMM_VERTICES 32

static void start_over(draw_engine_t *de)
{
	index_gen_setup(&de->indexGen, de->decIndex);
	de->numDecodedVerts = 0;
	de->numDrawVerts = 0;
	de->numDrawInds = 0;
	de->vertexCountInDrawCalls = 0;
	de->expandedVertsInDrawCalls = 0;
	de->numVertsToDecode = 0;
	de->decodeIndsCounter = 0;
	de->decodeVertsCounter = 0;
	de->seenPrims = 0;
	de->anyCCWOrIndexed = false;
	de->clipFlags = 0;
}

void draw_engine_init(draw_engine_t *de)
{
	const draw_engine_ops_t *ops = de->ops;

	memset(de, 0, sizeof(*de));
	de->ops = ops;
	de->flushOnParams = true;
	de->lastUseHwTransform = true;
	de->lastVType = 0xFFFFFFFF;
	de->prevPrim = GE_PRIM_INVALID;
	if (g_Config.bVertexDecoderJit)
		de->decoderJit = vertex_jit_init();
	de->transformed = (TransformedVertex *)AllocateMemoryPages(TRANSFORMED_VERTEX_BUFFER_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	de->transformedExpanded = (TransformedVertex *)AllocateMemoryPages(3 * TRANSFORMED_VERTEX_BUFFER_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	de->decoded = (u8 *)AllocateMemoryPages(DECODED_VERTEX_BUFFER_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	de->decIndex = (u16 *)AllocateMemoryPages(DECODED_INDEX_BUFFER_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	de->bboxScratch = (u8 *)AllocateMemoryPages(BBOX_SCRATCH_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	de->depthRaster = depth_raster_create();
	start_over(de);
}

static void free_decoders(draw_engine_t *de)
{
	size_t i;

	for (i = 0; i < RHMAP_CAP(de->decoders); i++)
		if (RHMAP_KEY(de->decoders, i))
			free(de->decoders[i]);
	RHMAP_CLEAR(de->decoders);
	de->decoder = NULL;
	de->lastVType = 0xFFFFFFFF;
}

void draw_engine_free(draw_engine_t *de)
{
	FreeMemoryPages(de->decoded, DECODED_VERTEX_BUFFER_SIZE);
	FreeMemoryPages(de->decIndex, DECODED_INDEX_BUFFER_SIZE);
	FreeMemoryPages(de->bboxScratch, BBOX_SCRATCH_SIZE);
	FreeMemoryPages(de->transformed, TRANSFORMED_VERTEX_BUFFER_SIZE);
	FreeMemoryPages(de->transformedExpanded, 3 * TRANSFORMED_VERTEX_BUFFER_SIZE);
	depth_raster_free(de->depthRaster);
	if (de->decoderJit)
		vertex_jit_free();
	free_decoders(de);
	RHMAP_FREE(de->decoders);
	curve_free_shared();
	curve_cache_free(de->curveCache);
}

void draw_engine_config_changed(draw_engine_t *de)
{
	if (de->decoderJit)
		vertex_jit_clear();
	free_decoders(de);
	de->hardwareTransform = g_Config.bHardwareTransform;
	if (de->ops->config_changed)
		de->ops->config_changed(de);
}

void draw_engine_device_lost(draw_engine_t *de)
{
	if (de->ops->device_lost)
		de->ops->device_lost(de);
}

void draw_engine_device_restore(draw_engine_t *de, DrawContext *draw)
{
	if (de->ops->device_restore)
		de->ops->device_restore(de, draw);
}

VertexDecoder *draw_engine_decoder(draw_engine_t *de, u32 vertTypeID)
{
	/* Not 0, which the map doesn't take, and spread over its low bits */
	const u32 key = (vertTypeID + 1) * 0x9E3779B1U;
	const ptrdiff_t at = RHMAP_IDX(de->decoders, key);
	VertexDecoder *dec;

	if (at >= 0)
		return de->decoders[at];
	dec = (VertexDecoder *)calloc(1, sizeof(*dec));
	vertex_decoder_set_type(dec, vertTypeID, &de->decoderOptions, de->decoderJit);
	RHMAP_SET(de->decoders, key, dec);
	return dec;
}

void draw_engine_drawn(draw_engine_t *de)
{
	gpuStats.perFrame.numFlushes++;
	gpuStats.perFrame.numDrawCalls += de->numDrawInds;
	gpuStats.perFrame.numVertexDecodes += de->numDrawVerts;
	gpuStats.perFrame.numVertsSubmitted += de->vertexCountInDrawCalls;
	gpuStats.perFrame.numVertsDecoded += de->numDecodedVerts;

	start_over(de);
	gstate_c.vertexFullAlpha = true;

	/* Now seems as good a time as any to reset the min/max coords, which we may examine later. */
	gstate_c.vertBounds.minU = 512;
	gstate_c.vertBounds.minV = 512;
	gstate_c.vertBounds.maxU = 0;
	gstate_c.vertBounds.maxV = 0;
}

bool draw_engine_pure(const draw_engine_t *de)
{
	if (de->depthRaster || de->anyCCWOrIndexed)
		return false;
	switch (de->seenPrims)
	{
	case 1 << GE_PRIM_TRIANGLE_STRIP:
		return de->numDrawInds == 1;
	case 1 << GE_PRIM_LINES:
	case 1 << GE_PRIM_POINTS:
	case 1 << GE_PRIM_TRIANGLES:
		return true;
	default:
		return false;
	}
}

void draw_engine_indices(draw_engine_t *de, GEPrimitiveType *prim, int *numVerts, int *maxIndex, bool *useElements, bool forceIndexed)
{
	*useElements = forceIndexed || !draw_engine_pure(de);
	*maxIndex = de->numDecodedVerts;
	*numVerts = *useElements ? draw_engine_decode_inds(de) : de->numDecodedVerts;
	*prim = *useElements ? index_gen_prim(de->drawInds[0].prim) : de->drawInds[0].prim;
}

void draw_engine_indices_to(draw_engine_t *de, u16 *dest, GEPrimitiveType *prim, int *numVerts, int *maxIndex, bool *useElements)
{
	index_gen_setup(&de->indexGen, dest);
	draw_engine_indices(de, prim, numVerts, maxIndex, useElements, false);
	index_gen_setup(&de->indexGen, de->decIndex);
}

void draw_engine_flush_skin(draw_engine_t *de)
{
	if (de->decoder && de->decoder->skinInDecode)
		draw_engine_decode_verts(de, de->decoder, de->decoded);
}

/* Whether an indexed draw can share the previous draw's vertex decode, by widening its index range. */
static bool can_extend_decode(const draw_engine_t *de, const void *verts, const void *inds, const VertexDecoder *dec)
{
	return inds && de->numDrawVerts > de->decodeVertsCounter && de->drawVerts[de->numDrawVerts - 1].verts == verts && !dec->skinInDecode;
}

void draw_engine_submit_imm(draw_engine_t *de, GEPrimitiveType prim, const TransformedVertex *buffer, int vertexCount, int cullMode, bool continuation)
{
	uint32_t color1Used;
	int i;
	int vtype;
	bool prevThrough;
	int bytesRead;
	uint32_t vertTypeID;
	bool clockwise;
	VertexDecoder *dec;
	/* Instead of plumbing through properly (we'd need to inject these pretransformed vertices in the middle
	 * of SoftwareTransform(), which would take a lot of refactoring), we'll cheat and just turn these into
	 * through vertices.
	 * Since the only known use is Thrillville and it only uses it to clear, we just use color and pos. */
	struct
	{
		u32 color;
		float xyz[3];
		float uv[2];
	} temp[MAX_IMM_VERTICES];

	if (de->ops->submit_imm)
	{
		de->ops->submit_imm(de, prim, buffer, vertexCount, cullMode, continuation);
		return;
	}
	vertexCount = MIN(vertexCount, MAX_IMM_VERTICES);
	color1Used = 0;
	for (i = 0; i < vertexCount; i++)
	{
		/* Since we're sending through, scale back up to w/h. */
		temp[i].uv[0] = buffer[i].u * gstate_texture_width(0);
		temp[i].uv[1] = buffer[i].v * gstate_texture_height(0);
		temp[i].color = buffer[i].color0_32;
		temp[i].xyz[0] = buffer[i].pos[0];
		temp[i].xyz[1] = buffer[i].pos[1];
		temp[i].xyz[2] = buffer[i].pos[2];
		color1Used |= buffer[i].color1_32;
	}
	vtype = GE_VTYPE_TC_FLOAT | GE_VTYPE_POS_FLOAT | GE_VTYPE_COL_8888 | GE_VTYPE_THROUGH;

	if (gstate_is_fog_enabled() && !gstate_is_mode_through())
		WARN_LOG_ONCE(geimmfog, LOG_G3D, "Imm vertex used fog");
	if (color1Used != 0 && gstate_is_using_secondary_color() && !gstate_is_mode_through())
		WARN_LOG_ONCE(geimmcolor1, LOG_G3D, "Imm vertex used secondary color");

	prevThrough = gstate_is_mode_through();
	/* Code checks this reg directly, not just the vtype ID. */
	if (!prevThrough)
	{
		gstate.vertType |= GE_VTYPE_THROUGH;
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
	}

	vertTypeID = GetVertTypeID(vtype, 0);

	clockwise = !gstate_is_cull_enabled() || (int)gstate_cull_mode() == cullMode;
	dec = draw_engine_decoder(de, vertTypeID);
	draw_engine_submit(de, temp, NULL, prim, vertexCount, dec, vertTypeID, clockwise, &bytesRead, de->clipFlags);
	draw_engine_flush(de);

	if (!prevThrough)
	{
		gstate.vertType &= ~GE_VTYPE_THROUGH;
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
	}
}

FBOTexState draw_engine_read_framebuffer(void)
{
	gstate_c_dirty(DIRTY_SHADERBLEND);
	if (gstate_c_use(GPU_USE_FRAMEBUFFER_FETCH))
		return FBO_TEX_READ_FRAMEBUFFER;
	gpuStats.perFrame.numCopiesForShaderBlend++;
	return FBO_TEX_COPY_BIND_TEX;
}

int draw_engine_verts_to_decode(const draw_engine_t *de)
{
	int sum = 0;
	int i;

	for (i = 0; i < de->numDrawVerts; i++)
		sum += de->drawVerts[i].indexUpperBound + 1 - de->drawVerts[i].indexLowerBound;
	return sum;
}

/* How many vertices software transform turns a prim into, for the prims it expands to quads. */
static int ExpandedVertexCount(GEPrimitiveType prim, int vertexCount)
{
	switch (prim)
	{
	case GE_PRIM_POINTS:
		return vertexCount * 4;
	case GE_PRIM_LINES:
		return (vertexCount / 2) * 4;
	case GE_PRIM_LINE_STRIP:
		return vertexCount > 1 ? (vertexCount - 1) * 4 : 0;
	case GE_PRIM_RECTANGLES:
		return (vertexCount / 2) * 4;
	default:
		return 0;
	}
}

/* Takes a list of consecutive PRIM opcodes, and extends the current draw call to include them.
 * This is just a performance optimization. NOTE: This isn't compatible with really accurate culling,
 * unless we refactor things a bit. */
int draw_engine_extend(draw_engine_t *de, const uint32_t *cmd, const uint32_t *stall, const VertexDecoder *dec, bool clockwise, int *bytesRead, bool isTriangle, ClipInfoFlags clipFlags)
{
	const uint32_t *start;
	int prevDrawVerts;
	DeferredVerts *dv;
	int offset;
	int seenPrims;
	int numDrawInds;
	int totalCount;

	if (clipFlags & CLIP_INFO_VALID)
		de->clipFlags |= clipFlags;

	start = cmd;
	prevDrawVerts = de->numDrawVerts - 1;
	dv = &de->drawVerts[prevDrawVerts];
	offset = dv->vertexCount;

	if (!clockwise)
		de->anyCCWOrIndexed = true;
	seenPrims = 0;
	numDrawInds = de->numDrawInds;
	while (cmd != stall)
	{
		uint32_t data = *cmd;
		GEPrimitiveType newPrim;
		int vertexCount;
		int expanded;
		DeferredInds *di;

		if ((data & 0xFFF80000) != 0x04000000)
			break;
		newPrim = (GEPrimitiveType)((data >> 16) & 7);
		if (IsTrianglePrim(newPrim) != isTriangle)
			break;
		vertexCount = data & 0xFFFF;
		expanded = ExpandedVertexCount(newPrim, vertexCount);
		if (numDrawInds >= MAX_DEFERRED_DRAW_INDS || de->vertexCountInDrawCalls + offset + vertexCount > VERTEX_BUFFER_MAX || de->numVertsToDecode + (offset - dv->vertexCount) + vertexCount > VERTEX_BUFFER_MAX || de->expandedVertsInDrawCalls + expanded > VERTEX_BUFFER_MAX)
			break;
		de->expandedVertsInDrawCalls += expanded;
		di = &de->drawInds[numDrawInds++];
		di->indexType = 0;
		di->prim = newPrim;
		seenPrims |= (1 << newPrim);
		di->clockwise = clockwise;
		di->vertexCount = vertexCount;
		di->vertDecodeIndex = prevDrawVerts;
		di->offset = offset;
		offset += vertexCount;
		cmd++;
	}
	de->numDrawInds = numDrawInds;
	de->seenPrims |= seenPrims;

	totalCount = offset - dv->vertexCount;
	dv->vertexCount = offset;
	dv->indexUpperBound = dv->vertexCount - 1;
	de->vertexCountInDrawCalls += totalCount;
	de->numVertsToDecode += totalCount;
	*bytesRead = totalCount * dec->size;
	return cmd - start;
}

void draw_engine_skip(draw_engine_t *de, GEPrimitiveType prim, int vertexCount, const VertexDecoder *dec, int *bytesRead)
{
	if (!index_gen_compatible(de->prevPrim, prim))
		draw_engine_flush(de);

	/* This isn't exactly right, if we flushed, since prims can straddle previous calls.
	 * But it generally works for common usage. */
	if (prim == GE_PRIM_KEEP_PREVIOUS)
	{
		/* Has to be set to something, let's assume POINTS (0) if no previous. */
		if (de->prevPrim == GE_PRIM_INVALID)
			de->prevPrim = GE_PRIM_POINTS;
		prim = de->prevPrim;
	}
	else
	{
		de->prevPrim = prim;
	}

	*bytesRead = vertexCount * dec->size;
}

/* vertTypeID is the vertex type but with the UVGen mode smashed into the top bits. */
bool draw_engine_submit(draw_engine_t *de, const void *verts, const void *inds, GEPrimitiveType prim, int vertexCount, const VertexDecoder *dec, u32 vertTypeID, bool clockwise, int *bytesRead, ClipInfoFlags clipFlags)
{
	const GEPrimitiveType realPrim = prim != GE_PRIM_KEEP_PREVIOUS ? prim : (de->prevPrim == GE_PRIM_INVALID ? GE_PRIM_POINTS : de->prevPrim);
	const int expanded = ExpandedVertexCount(realPrim, vertexCount);
	u16 lowerBound;
	u16 upperBound;
	int decodeGrowth;
	DeferredInds *di;
	int indexType;
	int numDrawVerts;

	if (expanded > VERTEX_BUFFER_MAX)
	{
		/* Software transform can't expand this many in one draw, so submit it in parts. Points, lines
		 * and rectangles are independent of each other; consecutive parts of a line strip share a vertex. */
		const bool strip = realPrim == GE_PRIM_LINE_STRIP;
		const int partSize = (realPrim == GE_PRIM_POINTS || strip) ? VERTEX_BUFFER_MAX / 4 : VERTEX_BUFFER_MAX / 2;
		int indexSize;
		bool any;
		int start;
		static const int indexSizes[4] = { 0, 1, 2, 4 };
		indexSize = indexSizes[(vertTypeID & GE_VTYPE_IDX_MASK) >> GE_VTYPE_IDX_SHIFT];
		any = false;
		for (start = 0; start < vertexCount - (strip ? 1 : 0); start += partSize)
		{
			const int count = MIN(partSize + (strip ? 1 : 0), vertexCount - start);
			const void *partVerts = inds ? verts : (const void *)((const u8 *)verts + start * dec->size);
			const void *partInds = inds ? (const void *)((const u8 *)inds + start * indexSize) : NULL;
			int partBytesRead = 0;

			any = draw_engine_submit(de, partVerts, partInds, realPrim, count, dec, vertTypeID, clockwise, &partBytesRead, clipFlags) || any;
		}
		*bytesRead = vertexCount * dec->size;
		return any;
	}

	/* The index count doesn't bound how many vertices are decoded (the index range can be
	 * sparse), so track that separately, as the growth of the range to decode. */
	lowerBound = 0;
	upperBound = 0;
	decodeGrowth = 0;
	if (vertexCount > 0)
	{
		GetIndexBounds(inds, vertexCount, vertTypeID, &lowerBound, &upperBound);
		decodeGrowth = upperBound - lowerBound + 1;
		if (can_extend_decode(de, verts, inds, dec))
		{
			const DeferredVerts *last = &de->drawVerts[de->numDrawVerts - 1];

			decodeGrowth = MAX(upperBound, last->indexUpperBound) - MIN(lowerBound, last->indexLowerBound) - (last->indexUpperBound - last->indexLowerBound);
		}
	}

	if (!index_gen_compatible(de->prevPrim, prim) || de->numDrawVerts >= MAX_DEFERRED_DRAW_VERTS || de->numDrawInds >= MAX_DEFERRED_DRAW_INDS || de->vertexCountInDrawCalls + vertexCount > VERTEX_BUFFER_MAX || de->numVertsToDecode + decodeGrowth > VERTEX_BUFFER_MAX || de->expandedVertsInDrawCalls + expanded > VERTEX_BUFFER_MAX)
		draw_engine_flush(de);

	if (clipFlags & CLIP_INFO_VALID)
	{
		if (de->clipFlags != clipFlags)
			draw_engine_flush(de);
		de->clipFlags = clipFlags;
	}

	/* This isn't exactly right, if we flushed, since prims can straddle previous calls.
	 * But it generally works for common usage. */
	if (prim == GE_PRIM_KEEP_PREVIOUS)
	{
		/* Has to be set to something, let's assume POINTS (0) if no previous. */
		if (de->prevPrim == GE_PRIM_INVALID)
			de->prevPrim = GE_PRIM_POINTS;
		prim = de->prevPrim;
	}
	else
	{
		de->prevPrim = prim;
	}

	/* lastVType is invalid whenever there is no decoder. */
	if (vertTypeID != de->lastVType)
	{
		de->decoder = dec;
		de->lastVType = vertTypeID;
	}

	*bytesRead = vertexCount * de->decoder->size;

	/* Check that we have enough vertices to form the requested primitive. */
	if (vertexCount < 3)
	{
		if ((vertexCount < 2 && prim > 0) || (prim > GE_PRIM_LINE_STRIP && prim != GE_PRIM_RECTANGLES))
			return false;
		if (vertexCount <= 0)
		{
			/* Unfortunately we need to do this check somewhere since GetIndexBounds doesn't handle zero-length arrays. */
			return false;
		}
	}
	else if (prim == GE_PRIM_TRIANGLES)
	{
		/* Make sure the vertex count is divisible by 3, round down. See issue #7503 */
		const int rem = vertexCount % 3;

		if (rem != 0)
		{
			vertexCount -= rem;
			GetIndexBounds(inds, vertexCount, vertTypeID, &lowerBound, &upperBound);
		}
	}

	di = &de->drawInds[de->numDrawInds++];

	di->inds = inds;
	indexType = (vertTypeID & GE_VTYPE_IDX_MASK) >> GE_VTYPE_IDX_SHIFT;
	if (indexType)
		de->anyCCWOrIndexed = true;
	di->indexType = indexType;
	di->prim = prim;
	di->clockwise = clockwise;
	if (!clockwise)
		de->anyCCWOrIndexed = true;
	di->vertexCount = vertexCount;
	numDrawVerts = de->numDrawVerts;
	di->vertDecodeIndex = numDrawVerts;
	di->offset = 0;

	if (can_extend_decode(de, verts, inds, de->decoder))
	{
		DeferredVerts *dv;
		int oldCount;
		/* Same vertex pointer as a previous un-decoded draw call - let's just extend the decode! */
		di->vertDecodeIndex = numDrawVerts - 1;
		dv = &de->drawVerts[numDrawVerts - 1];
		oldCount = dv->indexUpperBound - dv->indexLowerBound + 1;
		if (lowerBound < dv->indexLowerBound)
			dv->indexLowerBound = lowerBound;
		if (upperBound > dv->indexUpperBound)
			dv->indexUpperBound = upperBound;
		de->numVertsToDecode += dv->indexUpperBound - dv->indexLowerBound + 1 - oldCount;
	}
	else
	{
		/* Record a new draw, and a new index gen. */
		DeferredVerts *dv = &de->drawVerts[numDrawVerts];

		de->numDrawVerts = numDrawVerts + 1; /* Increment the uncached variable */
		dv->verts = verts;
		dv->vertexCount = vertexCount;
		dv->uvScale.uScale = getFloat24(gstate.texscaleu);
		dv->uvScale.vScale = getFloat24(gstate.texscalev);
		dv->uvScale.uOff = getFloat24(gstate.texoffsetu);
		dv->uvScale.vOff = getFloat24(gstate.texoffsetv);
		dv->indexLowerBound = lowerBound;
		dv->indexUpperBound = upperBound;
		de->numVertsToDecode += upperBound - lowerBound + 1;
	}

	de->vertexCountInDrawCalls += vertexCount;
	de->expandedVertsInDrawCalls += ExpandedVertexCount(prim, vertexCount);
	de->seenPrims |= (1 << prim);

	if (prim == GE_PRIM_RECTANGLES && (gstate_texture_address(0) & 0x3FFFFFFF) == (gstate_frame_buf_address() & 0x3FFFFFFF))
	{
		/* This prevents issues with consecutive self-renders in Ridge Racer. */
		gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
		draw_engine_flush(de);
	}
	return true;
}

void draw_engine_decode_verts(draw_engine_t *de, const VertexDecoder *dec, u8 *dest)
{
	const int numDrawVerts = de->numDrawVerts;
	int i;
	int stride;
	int numDecodedVerts;

	if (!numDrawVerts)
		return;
	/* Note that this should be able to continue a partial decode - we don't necessarily start from zero here (although we do most of the time). */
	i = de->decodeVertsCounter;
	stride = (int)dec->decFmt.stride;
	numDecodedVerts = de->numDecodedVerts; /* Move to a local for better codegen. */
	for (; i < numDrawVerts; i++)
	{
		const DeferredVerts *dv = &de->drawVerts[i];

		const int indexLowerBound = dv->indexLowerBound;
		int indexUpperBound;
		int count;
		const u8 *startPos;

		de->drawVertexOffsets[i] = numDecodedVerts - indexLowerBound;
		indexUpperBound = dv->indexUpperBound;
		count = indexUpperBound - indexLowerBound + 1;
		if (count + numDecodedVerts > VERTEX_BUFFER_MAX)
		{
			/* draw_engine_submit() flushes before this can happen. */
			break;
		}

		/* Decode the verts (and at the same time apply morphing/skinning). Simple. */
		startPos = (const u8 *)dv->verts + indexLowerBound * dec->size;
		vertex_decoder_decode(dec, dest + numDecodedVerts * stride, startPos, &dv->uvScale, count);
		numDecodedVerts += count;
	}
	de->numDecodedVerts = numDecodedVerts;
	de->decodeVertsCounter = i;
}

int draw_engine_decode_inds(draw_engine_t *de)
{
	int i;
	/* Note that this should be able to continue a partial decode - we don't necessarily start from zero here (although we do most of the time). */

	/* (the shade mode cannot change within what is collected: its command flushes) */
	de->indexGen.flat_shaded = gstate_shade_mode() == GE_SHADE_FLAT;
	i = de->decodeIndsCounter;
	for (; i < de->numDrawInds; i++)
	{
		const DeferredInds *di = &de->drawInds[i];

		const int indexOffset = de->drawVertexOffsets[di->vertDecodeIndex] + di->offset;
		const bool clockwise = di->clockwise;
		/* We've already collapsed subsequent draws with the same vertex pointer, so no tricky logic here anymore. */
		if (di->indexType == GE_VTYPE_IDX_NONE)
			index_gen_add(&de->indexGen, di->prim, di->vertexCount, indexOffset, clockwise);
		else
			index_gen_translate(&de->indexGen, di->prim, di->vertexCount, di->inds, (u32)di->indexType << GE_VTYPE_IDX_SHIFT, indexOffset, clockwise);
	}
	de->decodeIndsCounter = i;

	return index_gen_count(&de->indexGen);
}

int draw_engine_index_bound(const draw_engine_t *de)
{
	int bound = 32;
	int i;

	for (i = 0; i < de->numDrawInds; i++)
	{
		const int count = de->drawInds[i].vertexCount;

		switch (de->drawInds[i].prim)
		{
		case GE_PRIM_TRIANGLE_STRIP:
		case GE_PRIM_TRIANGLE_FAN:
			bound += count > 2 ? (count - 2) * 3 : 0;
			break;
		case GE_PRIM_LINE_STRIP:
			bound += count > 1 ? (count - 1) * 2 : 0;
			break;
		default:
			bound += count;
			break;
		}
	}
	return bound;
}

bool draw_engine_can_transform(const draw_engine_t *de, int prim)
{
	if (!de->hardwareTransform)
		return false;
	return !gstate_is_mode_through() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP;
}

void draw_engine_depth_raw(draw_engine_t *de, GEPrimitiveType prim, int vertexCount)
{
	const VertexDecoder *dec = de->decoder;
	int i;

	if (dec->fmt_ & (GE_VTYPE_WEIGHT_MASK | GE_VTYPE_MORPHCOUNT_MASK))
		return;
	if (!depth_raster_begin(de->depthRaster, prim, vertexCount, draw_engine_verts_to_decode(de)))
		return;
	for (i = 0; i < de->numDrawVerts; i++)
		depth_raster_transform(de->depthRaster, de->drawVerts[i].verts, de->drawVerts[i].indexLowerBound, de->drawVerts[i].indexUpperBound, dec);
	depth_raster_end(de->depthRaster, de->decIndex);
}

void draw_engine_depth_decoded(draw_engine_t *de, GEPrimitiveType prim, int vertexCount)
{
	depth_raster_decoded(de->depthRaster, prim, de->decoded, de->numDecodedVerts, de->decoder, de->decIndex, vertexCount);
}

void draw_engine_flush_depth(draw_engine_t *de)
{
	if (de->depthRaster)
		depth_raster_flush(de->depthRaster);
}

void draw_engine_submit_curve(draw_engine_t *de, const void *control_points, const void *indices, curve_t *curve, u32 vertType, int *bytesRead)
{
	const VertexDecoder *dec;
	int half;
	curve_output_t output;
	u32 outType;
	/* Real hardware seems to draw nothing when given < 4 either U or V.
	 * This would result in num_patches_u / num_patches_v being 0. */
	if (curve->num_points_u < 4 || curve->num_points_v < 4)
		return;

	dec = draw_engine_decoder(de, GetVertTypeID(vertType, gstate_uv_gen_mode()));
	*bytesRead = curve->num_points_u * curve->num_points_v * dec->size;

	half = DECODED_VERTEX_BUFFER_SIZE / 2;

	output.vertices = (SimpleVertex *)(de->decoded + half);
	output.indices = de->decIndex;
	output.count = 0;
	/* There are normally not a lot of control points so just splitting de->decoded should be reasonably safe, although not great. */
	outType = curve_build(&output, curve, de->flushOnParams ? &de->curveCache : NULL, de->decoded, half, half / sizeof(SimpleVertex), control_points, indices, dec, vertType);
	if (output.count)
	{
		int generatedBytesRead;
		/* Doesn't need any special processing. */
		const GEPrimitiveType prim = PatchPrimToPrim(curve->prim);
		const u32 vertTypeID = GetVertTypeID(outType, gstate_uv_gen_mode());

		if (de->ops->submit)
			de->ops->submit(de, output.vertices, output.indices, prim, output.count, vertTypeID, &generatedBytesRead);
		else
			draw_engine_submit(de, output.vertices, output.indices, prim, output.count, draw_engine_decoder(de, vertTypeID), vertTypeID, true, &generatedBytesRead, 0);
	}

	if (de->flushOnParams)
		draw_engine_flush(de);
}

bool draw_engine_pending(const draw_engine_t *de)
{
	return de->numDrawVerts > 0;
}

void draw_engine_flush(draw_engine_t *de)
{
	de->ops->flush(de);
}

void draw_engine_motion_vectors(draw_engine_t *de, DrawFramebuffer *fbo, const struct tu_frame *frame)
{
	if (de->ops->motion_vectors)
		de->ops->motion_vectors(de, fbo, frame);
}

bool draw_engine_choose_transform(draw_engine_t *de, GEPrimitiveType prim, bool software)
{
	bool hardware = !software && draw_engine_can_transform(de, prim);

	if ((de->clipFlags & CLIP_INFO_VALID) && (de->clipFlags & CLIP_INFO_SOFT_CLIP_CULL))
		hardware = false;
	if (de->clipFlags != de->lastClipFlags)
	{
		const u32 changed = (u32)de->clipFlags ^ (u32)de->lastClipFlags;

		if (changed & (CLIP_INFO_DEPTH_CLAMP_FRAGMENT | CLIP_INFO_MIN_MAX_Z_DISCARD))
			gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE);
		if (changed & CLIP_INFO_FLAT_Z)
			gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
		de->lastClipFlags = de->clipFlags;
	}
	if (hardware != de->lastUseHwTransform)
	{
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE);
		de->lastUseHwTransform = hardware;
	}
	return hardware;
}

void draw_engine_note_alpha(const draw_engine_t *de)
{
	const bool hasColor = (de->lastVType & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;

	if (!gstate_c.vertexFullAlpha)
		return;
	if (gstate_is_mode_through())
		gstate_c.vertexFullAlpha = hasColor || gstate_material_ambient_a() == 255;
	else
		gstate_c.vertexFullAlpha = ((hasColor && (gstate.materialupdate & 1)) || gstate_material_ambient_a() == 255)
				&& (!gstate_is_lighting_enabled() || gstate_ambient_a() == 255);
}

SoftwareTransformAction draw_engine_transform(draw_engine_t *de, GEPrimitiveType prim, int vertexCount, u16 **inds, bool allowClear, bool allowSeparateAlphaClear, SoftwareTransformResult *result)
{
	SoftwareTransformParams params;

	memset(&params, 0, sizeof(params));
	memset(result, 0, sizeof(*result));
	params.decoded = de->decoded;
	params.transformed = de->transformed;
	params.transformedExpanded = de->transformedExpanded;
	params.allowClear = allowClear;
	params.allowSeparateAlphaClear = allowSeparateAlphaClear;
	params.everUsedEqualDepth = de->everUsedEqualDepth;
	params.clipInfoFlags = de->clipFlags;
	return software_transform(&params, prim, de->decoder->fmt_, &de->decoder->decFmt, de->numDecodedVerts, VERTEX_BUFFER_MAX, vertexCount, inds, draw_engine_remaining_indices(de, *inds), result);
}
