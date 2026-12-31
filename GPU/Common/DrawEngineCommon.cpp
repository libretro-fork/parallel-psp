// Copyright (c) 2013- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include <algorithm>
#include <cfloat>
#include <cmath>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/LogOnce.h"
#include "Core/CompatFlags.h"
#include "Core/System.h"
#include "Core/Config.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/DepthRaster.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/ge_constants.h"
#include "GPU/GPUState.h"

enum {
	TRANSFORMED_VERTEX_BUFFER_SIZE = VERTEX_BUFFER_MAX * sizeof(TransformedVertex),
};

DrawEngineCommon::DrawEngineCommon() : decoderMap_(32) {
	if (g_Config.bVertexDecoderJit) {
		decJit_ = vertex_jit_init();
	}
	transformed_ = (TransformedVertex *)AllocateMemoryPages(TRANSFORMED_VERTEX_BUFFER_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	transformedExpanded_ = (TransformedVertex *)AllocateMemoryPages(3 * TRANSFORMED_VERTEX_BUFFER_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	decoded_ = (u8 *)AllocateMemoryPages(DECODED_VERTEX_BUFFER_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	decIndex_ = (u16 *)AllocateMemoryPages(DECODED_INDEX_BUFFER_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);
	bboxScratch_ = (u8 *)AllocateMemoryPages(BBOX_SCRATCH_SIZE, MEM_PROT_READ | MEM_PROT_WRITE);

	_dbg_assert_(transformed_);
	_dbg_assert_(transformedExpanded_);
	_dbg_assert_(decoded_);
	_dbg_assert_(decIndex_);
	_dbg_assert_(bboxScratch_);

	index_gen_setup(&indexGen_, decIndex_);
	depthRaster_ = depth_raster_create();
}

DrawEngineCommon::~DrawEngineCommon() {
	FreeMemoryPages(decoded_, DECODED_VERTEX_BUFFER_SIZE);
	FreeMemoryPages(decIndex_, DECODED_INDEX_BUFFER_SIZE);
	FreeMemoryPages(bboxScratch_, BBOX_SCRATCH_SIZE);
	FreeMemoryPages(transformed_, TRANSFORMED_VERTEX_BUFFER_SIZE);
	FreeMemoryPages(transformedExpanded_, 3 * TRANSFORMED_VERTEX_BUFFER_SIZE);
	depth_raster_free(depthRaster_);
	if (decJit_)
		vertex_jit_free();
	decoderMap_.Iterate([&](const uint32_t vtype, VertexDecoder *decoder) {
		delete decoder;
	});
	curve_free_shared();
	curve_cache_free(curveCache_);
}

void DrawEngineCommon::Init() {
	NotifyConfigChanged();
}

void DrawEngineCommon::NotifyConfigChanged() {
	if (decJit_)
		vertex_jit_clear();
	lastVType_ = -1;
	dec_ = nullptr;
	decoderMap_.Iterate([&](const uint32_t vtype, VertexDecoder *decoder) {
		delete decoder;
	});
	decoderMap_.Clear();

	useHWTransform_ = g_Config.bHardwareTransform;
}

void DrawEngineCommon::DispatchSubmitImm(GEPrimitiveType prim, TransformedVertex *buffer, int vertexCount, int cullMode, bool continuation) {
	// Instead of plumbing through properly (we'd need to inject these pretransformed vertices in the middle
	// of SoftwareTransform(), which would take a lot of refactoring), we'll cheat and just turn these into
	// through vertices.
	// Since the only known use is Thrillville and it only uses it to clear, we just use color and pos.
	struct ImmVertex {
		float uv[2];
		uint32_t color;
		float xyz[3];
	};
	std::vector<ImmVertex> temp;
	temp.resize(vertexCount);
	uint32_t color1Used = 0;
	for (int i = 0; i < vertexCount; i++) {
		// Since we're sending through, scale back up to w/h.
		temp[i].uv[0] = buffer[i].u * gstate_texture_width(0);
		temp[i].uv[1] = buffer[i].v * gstate_texture_height(0);
		temp[i].color = buffer[i].color0_32;
		temp[i].xyz[0] = buffer[i].pos[0];
		temp[i].xyz[1] = buffer[i].pos[1];
		temp[i].xyz[2] = buffer[i].pos[2];
		color1Used |= buffer[i].color1_32;
	}
	int vtype = GE_VTYPE_TC_FLOAT | GE_VTYPE_POS_FLOAT | GE_VTYPE_COL_8888 | GE_VTYPE_THROUGH;
	// TODO: Handle fog and secondary color somehow?

	if (gstate_is_fog_enabled() && !gstate_is_mode_through()) {
		WARN_LOG_ONCE(geimmfog, Log::G3D, "Imm vertex used fog");
	}
	if (color1Used != 0 && gstate_is_using_secondary_color() && !gstate_is_mode_through()) {
		WARN_LOG_ONCE(geimmcolor1, Log::G3D, "Imm vertex used secondary color");
	}

	bool prevThrough = gstate_is_mode_through();
	// Code checks this reg directly, not just the vtype ID.
	if (!prevThrough) {
		gstate.vertType |= GE_VTYPE_THROUGH;
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
	}

	int bytesRead;
	uint32_t vertTypeID = GetVertTypeID(vtype, 0);

	bool clockwise = !gstate_is_cull_enabled() || gstate_cull_mode() == cullMode;
	VertexDecoder *dec = GetVertexDecoder(vertTypeID);
	SubmitPrim(&temp[0], nullptr, prim, vertexCount, dec, vertTypeID, clockwise, &bytesRead, clipInfoFlags_);
	Flush();

	if (!prevThrough) {
		gstate.vertType &= ~GE_VTYPE_THROUGH;
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
	}
}

void DrawEngineCommon::ApplyFramebufferRead(FBOTexState *fboTexState) {
	if (gstate_c_use(GPU_USE_FRAMEBUFFER_FETCH)) {
		*fboTexState = FBO_TEX_READ_FRAMEBUFFER;
	} else {
		gpuStats.perFrame.numCopiesForShaderBlend++;
		*fboTexState = FBO_TEX_COPY_BIND_TEX;
	}
	gstate_c_dirty(DIRTY_SHADERBLEND);
}

int DrawEngineCommon::ComputeNumVertsToDecode() const {
	int sum = 0;
	for (int i = 0; i < numDrawVerts_; i++) {
		sum += drawVerts_[i].indexUpperBound + 1 - drawVerts_[i].indexLowerBound;
	}
	return sum;
}



// How many vertices software transform turns a prim into, for the prims it expands to quads.
static int ExpandedVertexCount(GEPrimitiveType prim, int vertexCount) {
	switch (prim) {
	case GE_PRIM_POINTS: return vertexCount * 4;
	case GE_PRIM_LINES: return (vertexCount / 2) * 4;
	case GE_PRIM_LINE_STRIP: return vertexCount > 1 ? (vertexCount - 1) * 4 : 0;
	case GE_PRIM_RECTANGLES: return (vertexCount / 2) * 4;
	default: return 0;
	}
}

// Takes a list of consecutive PRIM opcodes, and extends the current draw call to include them.
// This is just a performance optimization. NOTE: This isn't compatible with really accurate culling,
// unless we refactor things a bit.
int DrawEngineCommon::ExtendNonIndexedPrim(const uint32_t *cmd, const uint32_t *stall, const VertexDecoder *dec, u32 vertTypeID, bool clockwise, int *bytesRead, bool isTriangle, ClipInfoFlags clipInfoFlags) {
	if (clipInfoFlags & CLIP_INFO_VALID) {
		clipInfoFlags_ |= clipInfoFlags;
	}

	const uint32_t *start = cmd;
	int prevDrawVerts = numDrawVerts_ - 1;
	DeferredVerts &dv = drawVerts_[prevDrawVerts];
	int offset = dv.vertexCount;

	_dbg_assert_(numDrawInds_ <= MAX_DEFERRED_DRAW_INDS);  // if it's equal, the check below will take care of it before any action is taken.
	_dbg_assert_(numDrawVerts_ > 0);

	if (!clockwise) {
		anyCCWOrIndexed_ = true;
	}
	int seenPrims = 0;
	int numDrawInds = numDrawInds_;
	while (cmd != stall) {
		uint32_t data = *cmd;
		if ((data & 0xFFF80000) != 0x04000000) {
			break;
		}
		GEPrimitiveType newPrim = static_cast<GEPrimitiveType>((data >> 16) & 7);
		if (IsTrianglePrim(newPrim) != isTriangle)
			break;
		int vertexCount = data & 0xFFFF;
		const int expanded = ExpandedVertexCount(newPrim, vertexCount);
		if (numDrawInds >= MAX_DEFERRED_DRAW_INDS || vertexCountInDrawCalls_ + offset + vertexCount > VERTEX_BUFFER_MAX || numVertsToDecode_ + (offset - dv.vertexCount) + vertexCount > VERTEX_BUFFER_MAX || expandedVertsInDrawCalls_ + expanded > VERTEX_BUFFER_MAX) {
			break;
		}
		expandedVertsInDrawCalls_ += expanded;
		DeferredInds &di = drawInds_[numDrawInds++];
		di.indexType = 0;
		di.prim = newPrim;
		seenPrims |= (1 << newPrim);
		di.clockwise = clockwise;
		di.vertexCount = vertexCount;
		di.vertDecodeIndex = prevDrawVerts;
		di.offset = offset;
		offset += vertexCount;
		cmd++;
	}
	numDrawInds_ = numDrawInds;
	seenPrims_ |= seenPrims;

	int totalCount = offset - dv.vertexCount;
	dv.vertexCount = offset;
	dv.indexUpperBound = dv.vertexCount - 1;
	vertexCountInDrawCalls_ += totalCount;
	numVertsToDecode_ += totalCount;
	*bytesRead = totalCount * dec->size;
	return cmd - start;
}

void DrawEngineCommon::SkipPrim(GEPrimitiveType prim, int vertexCount, const VertexDecoder *dec, int *bytesRead) {
	if (!index_gen_compatible(prevPrim_, prim)) {
		Flush();
	}

	// This isn't exactly right, if we flushed, since prims can straddle previous calls.
	// But it generally works for common usage.
	if (prim == GE_PRIM_KEEP_PREVIOUS) {
		// Has to be set to something, let's assume POINTS (0) if no previous.
		if (prevPrim_ == GE_PRIM_INVALID)
			prevPrim_ = GE_PRIM_POINTS;
		prim = prevPrim_;
	} else {
		prevPrim_ = prim;
	}

	*bytesRead = vertexCount * dec->size;
}

// vertTypeID is the vertex type but with the UVGen mode smashed into the top bits.
bool DrawEngineCommon::SubmitPrim(const void *verts, const void *inds, GEPrimitiveType prim, int vertexCount, const VertexDecoder *dec, u32 vertTypeID, bool clockwise, int *bytesRead, ClipInfoFlags clipInfoFlags) {
	const GEPrimitiveType realPrim = prim != GE_PRIM_KEEP_PREVIOUS ? prim : (prevPrim_ == GE_PRIM_INVALID ? GE_PRIM_POINTS : prevPrim_);
	const int expanded = ExpandedVertexCount(realPrim, vertexCount);
	if (expanded > VERTEX_BUFFER_MAX) {
		// Software transform can't expand this many in one draw, so submit it in parts. Points, lines
		// and rectangles are independent of each other; consecutive parts of a line strip share a vertex.
		const bool strip = realPrim == GE_PRIM_LINE_STRIP;
		const int partSize = (realPrim == GE_PRIM_POINTS || strip) ? VERTEX_BUFFER_MAX / 4 : VERTEX_BUFFER_MAX / 2;
		static const int indexSizes[4] = { 0, 1, 2, 4 };
		const int indexSize = indexSizes[(vertTypeID & GE_VTYPE_IDX_MASK) >> GE_VTYPE_IDX_SHIFT];
		bool any = false;
		for (int start = 0; start < vertexCount - (strip ? 1 : 0); start += partSize) {
			const int count = std::min(partSize + (strip ? 1 : 0), vertexCount - start);
			const void *partVerts = inds ? verts : (const void *)((const u8 *)verts + start * dec->size);
			const void *partInds = inds ? (const void *)((const u8 *)inds + start * indexSize) : nullptr;
			int partBytesRead = 0;
			any = SubmitPrim(partVerts, partInds, realPrim, count, dec, vertTypeID, clockwise, &partBytesRead, clipInfoFlags) || any;
		}
		*bytesRead = vertexCount * dec->size;
		return any;
	}

	// The index count doesn't bound how many vertices DecodeVerts will produce (the index range can be
	// sparse), so track that separately, as the growth of the range to decode.
	u16 lowerBound = 0;
	u16 upperBound = 0;
	int decodeGrowth = 0;
	if (vertexCount > 0) {
		GetIndexBounds(inds, vertexCount, vertTypeID, &lowerBound, &upperBound);
		decodeGrowth = upperBound - lowerBound + 1;
		if (CanExtendDecode(verts, inds, dec)) {
			const DeferredVerts &last = drawVerts_[numDrawVerts_ - 1];
			decodeGrowth = std::max(upperBound, last.indexUpperBound) - std::min(lowerBound, last.indexLowerBound) - (last.indexUpperBound - last.indexLowerBound);
		}
	}

	if (!index_gen_compatible(prevPrim_, prim) || numDrawVerts_ >= MAX_DEFERRED_DRAW_VERTS || numDrawInds_ >= MAX_DEFERRED_DRAW_INDS || vertexCountInDrawCalls_ + vertexCount > VERTEX_BUFFER_MAX || numVertsToDecode_ + decodeGrowth > VERTEX_BUFFER_MAX || expandedVertsInDrawCalls_ + expanded > VERTEX_BUFFER_MAX) {
		Flush();
	}

	if (clipInfoFlags & CLIP_INFO_VALID) {
		if (clipInfoFlags_ != clipInfoFlags) {
			Flush();
		}
		clipInfoFlags_ = clipInfoFlags;
	}

	_dbg_assert_(numDrawVerts_ < MAX_DEFERRED_DRAW_VERTS);
	_dbg_assert_(numDrawInds_ < MAX_DEFERRED_DRAW_INDS);

	// This isn't exactly right, if we flushed, since prims can straddle previous calls.
	// But it generally works for common usage.
	if (prim == GE_PRIM_KEEP_PREVIOUS) {
		// Has to be set to something, let's assume POINTS (0) if no previous.
		if (prevPrim_ == GE_PRIM_INVALID)
			prevPrim_ = GE_PRIM_POINTS;
		prim = prevPrim_;
	} else {
		prevPrim_ = prim;
	}

	// If vtype has changed, setup the vertex decoder. Don't need to nullcheck dec_ since we set lastVType_ to an invalid value whenever we null it.
	if (vertTypeID != lastVType_) {
		dec_ = dec;
		_dbg_assert_(dec->fmt_ == vertTypeID);
		lastVType_ = vertTypeID;
	} else {
		_dbg_assert_(dec_->fmt_ == lastVType_);
	}

	*bytesRead = vertexCount * dec_->size;

	// Check that we have enough vertices to form the requested primitive.
	if (vertexCount < 3) {
		if ((vertexCount < 2 && prim > 0) || (prim > GE_PRIM_LINE_STRIP && prim != GE_PRIM_RECTANGLES)) {
			return false;
		}
		if (vertexCount <= 0) {
			// Unfortunately we need to do this check somewhere since GetIndexBounds doesn't handle zero-length arrays.
			return false;
		}
	} else if (prim == GE_PRIM_TRIANGLES) {
		// Make sure the vertex count is divisible by 3, round down. See issue #7503
		const int rem = vertexCount % 3;
		if (rem != 0) {
			vertexCount -= rem;
			GetIndexBounds(inds, vertexCount, vertTypeID, &lowerBound, &upperBound);
		}
	}

	bool applySkin = dec_->skinInDecode;

	DeferredInds &di = drawInds_[numDrawInds_++];
	_dbg_assert_(numDrawInds_ <= MAX_DEFERRED_DRAW_INDS);

	di.inds = inds;
	int indexType = (vertTypeID & GE_VTYPE_IDX_MASK) >> GE_VTYPE_IDX_SHIFT;
	if (indexType) {
		anyCCWOrIndexed_ = true;
	}
	di.indexType = indexType;
	di.prim = prim;
	di.clockwise = clockwise;
	if (!clockwise) {
		anyCCWOrIndexed_ = true;
	}
	di.vertexCount = vertexCount;
	const int numDrawVerts = numDrawVerts_;
	di.vertDecodeIndex = numDrawVerts;
	di.offset = 0;

	_dbg_assert_(numDrawVerts <= MAX_DEFERRED_DRAW_VERTS);

	if (CanExtendDecode(verts, inds, dec_)) {
		// Same vertex pointer as a previous un-decoded draw call - let's just extend the decode!
		di.vertDecodeIndex = numDrawVerts - 1;
		DeferredVerts &dv = drawVerts_[numDrawVerts - 1];
		const int oldCount = dv.indexUpperBound - dv.indexLowerBound + 1;
		if (lowerBound < dv.indexLowerBound)
			dv.indexLowerBound = lowerBound;
		if (upperBound > dv.indexUpperBound)
			dv.indexUpperBound = upperBound;
		numVertsToDecode_ += dv.indexUpperBound - dv.indexLowerBound + 1 - oldCount;
	} else {
		// Record a new draw, and a new index gen.
		DeferredVerts &dv = drawVerts_[numDrawVerts];
		numDrawVerts_ = numDrawVerts + 1;  // Increment the uncached variable
		dv.verts = verts;
		dv.vertexCount = vertexCount;
		dv.uvScale.uScale = getFloat24(gstate.texscaleu);
		dv.uvScale.vScale = getFloat24(gstate.texscalev);
		dv.uvScale.uOff = getFloat24(gstate.texoffsetu);
		dv.uvScale.vOff = getFloat24(gstate.texoffsetv);
		dv.indexLowerBound = lowerBound;
		dv.indexUpperBound = upperBound;
		numVertsToDecode_ += upperBound - lowerBound + 1;
	}

	vertexCountInDrawCalls_ += vertexCount;
	expandedVertsInDrawCalls_ += ExpandedVertexCount(prim, vertexCount);
	seenPrims_ |= (1 << prim);

	if (prim == GE_PRIM_RECTANGLES && (gstate_texture_address(0) & 0x3FFFFFFF) == (gstate_frame_buf_address() & 0x3FFFFFFF)) {
		// This prevents issues with consecutive self-renders in Ridge Racer.
		gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
		Flush();
	}
	return true;
}

void DrawEngineCommon::DecodeVerts(const VertexDecoder *dec, u8 *dest) {
	const int numDrawVerts = numDrawVerts_;
	if (!numDrawVerts) {
		return;
	}
	// Note that this should be able to continue a partial decode - we don't necessarily start from zero here (although we do most of the time).
	int i = decodeVertsCounter_;
	const int stride = (int)dec->decFmt.stride;
	int numDecodedVerts = numDecodedVerts_;  // Move to a local for better codegen.
	for (; i < numDrawVerts; i++) {
		const DeferredVerts &dv = drawVerts_[i];

		const int indexLowerBound = dv.indexLowerBound;
		drawVertexOffsets_[i] = numDecodedVerts - indexLowerBound;
		const int indexUpperBound = dv.indexUpperBound;
		const int count = indexUpperBound - indexLowerBound + 1;
		if (count + numDecodedVerts > VERTEX_BUFFER_MAX) {
			// SubmitPrim flushes before this can happen.
			_dbg_assert_(false);
			break;
		}

		// Decode the verts (and at the same time apply morphing/skinning). Simple.
		const u8 *startPos = (const u8 *)dv.verts + indexLowerBound * dec->size;
		vertex_decoder_decode(dec, dest + numDecodedVerts * stride, startPos, &dv.uvScale, count);
		numDecodedVerts += count;
	}
	numDecodedVerts_ = numDecodedVerts;
	decodeVertsCounter_ = i;
}

int DrawEngineCommon::DecodeInds() {
	// Note that this should be able to continue a partial decode - we don't necessarily start from zero here (although we do most of the time).

	// (the shade mode cannot change within what is collected: its command flushes)
	indexGen_.flat_shaded = gstate_shade_mode() == GE_SHADE_FLAT;
	int i = decodeIndsCounter_;
	for (; i < numDrawInds_; i++) {
		const DeferredInds &di = drawInds_[i];

		const int indexOffset = drawVertexOffsets_[di.vertDecodeIndex] + di.offset;
		const bool clockwise = di.clockwise;
		// We've already collapsed subsequent draws with the same vertex pointer, so no tricky logic here anymore.
		// 2. Loop through the drawcalls, translating indices as we go.
		if (di.indexType == GE_VTYPE_IDX_NONE)
			index_gen_add(&indexGen_, di.prim, di.vertexCount, indexOffset, clockwise);
		else
			index_gen_translate(&indexGen_, di.prim, di.vertexCount, di.inds, (u32)di.indexType << GE_VTYPE_IDX_SHIFT, indexOffset, clockwise);
	}
	decodeIndsCounter_ = i;

	return index_gen_count(&indexGen_);
}

int DrawEngineCommon::IndexBound() const {
	int bound = 32;
	for (int i = 0; i < numDrawInds_; i++) {
		const int count = drawInds_[i].vertexCount;
		switch (drawInds_[i].prim) {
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

bool DrawEngineCommon::CanUseHardwareTransform(int prim) const {
	if (!useHWTransform_)
		return false;
	return !gstate_is_mode_through() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP;
}

void DrawEngineCommon::DepthRasterSubmitRaw(GEPrimitiveType prim, const VertexDecoder *dec, int vertexCount) {
	// TODO: Ditch skinned and morphed prims for now since we don't have a fast way to skin without running the full decoder.
	if (dec->fmt_ & (GE_VTYPE_WEIGHT_MASK | GE_VTYPE_MORPHCOUNT_MASK)) {
		return;
	}
	if (!depth_raster_begin(depthRaster_, prim, vertexCount, ComputeNumVertsToDecode())) {
		return;
	}
	for (int i = 0; i < numDrawVerts_; i++) {
		depth_raster_transform(depthRaster_, drawVerts_[i].verts, drawVerts_[i].indexLowerBound, drawVerts_[i].indexUpperBound, dec);
	}
	depth_raster_end(depthRaster_, decIndex_);
}

void DrawEngineCommon::DepthRasterPredecoded(GEPrimitiveType prim, int vertexCount) {
	depth_raster_decoded(depthRaster_, prim, decoded_, numDecodedVerts_, dec_, decIndex_, vertexCount);
}

void DrawEngineCommon::FlushQueuedDepth() {
	if (depthRaster_) {
		depth_raster_flush(depthRaster_);
	}
}

void DrawEngineCommon::SubmitCurve(const void *control_points, const void *indices, curve_t *curve, u32 vertType, int *bytesRead) {
	// Real hardware seems to draw nothing when given < 4 either U or V.
	// This would result in num_patches_u / num_patches_v being 0.
	if (curve->num_points_u < 4 || curve->num_points_v < 4)
		return;

	const VertexDecoder *dec = GetVertexDecoder(GetVertTypeID(vertType, gstate_uv_gen_mode()));
	*bytesRead = curve->num_points_u * curve->num_points_v * dec->size;

	const int half = DECODED_VERTEX_BUFFER_SIZE / 2;
	curve_output_t output = { (SimpleVertex *)(decoded_ + half), decIndex_, 0 };
	// There are normally not a lot of control points so just splitting decoded_ should be reasonably safe, although not great.
	const u32 outType = curve_build(&output, curve, flushOnParams_ ? &curveCache_ : nullptr, decoded_, half, half / sizeof(SimpleVertex), control_points, indices, dec, vertType);
	if (output.count) {
		int generatedBytesRead;
		// Doesn't need any special processing.
		DispatchSubmitPrim(output.vertices, output.indices, PatchPrimToPrim(curve->prim), output.count, GetVertTypeID(outType, gstate_uv_gen_mode()), true, &generatedBytesRead, 0);
	}

	if (flushOnParams_) {
		Flush();
	}
}

void draw_engine_flush_depth(DrawEngineCommon *engine) {
	engine->FlushQueuedDepth();
}

bool draw_engine_pending(const DrawEngineCommon *engine) {
	return engine->GetNumDrawCalls() > 0;
}

void draw_engine_flush(DrawEngineCommon *engine) {
	engine->Flush();
}

void draw_engine_motion_vectors(DrawEngineCommon *engine, DrawFramebuffer *fbo, const struct tu_frame *frame) {
	engine->DrawMotionVectors(fbo, *frame);
}
