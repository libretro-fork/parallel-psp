// Copyright (c) 2012- PPSSPP Project.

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

#include "Common/LogOnce.h"


#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"

#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/GLES/DrawEngineGLES.h"
#include "GPU/GLES/ShaderManagerGLES.h"
#include "GPU/GLES/GPU_GLES.h"
#include "GPU/Common/FramebufferManagerCommon.h"

static const GLuint glprim[8] = {
	// Points, which are expanded to triangles.
	GL_TRIANGLES,
	// Lines and line strips, which are also expanded to triangles.
	GL_TRIANGLES,
	GL_TRIANGLES,
	GL_TRIANGLES,
	GL_TRIANGLE_STRIP,
	GL_TRIANGLE_FAN,
	// Rectangles, which are expanded to triangles.
	GL_TRIANGLES,
};

enum {
	TRANSFORMED_VERTEX_BUFFER_SIZE = VERTEX_BUFFER_MAX * sizeof(TransformedVertex)
};

DrawEngineGLES::DrawEngineGLES(DrawContext *draw)
	: DrawEngineClass(DrawEngineOps<DrawEngineGLES>::Table()), inputLayoutMap_(16), draw_(draw) {
	render_ = (GLRenderManager *)draw_native(draw_, DRAW_NATIVE_RENDER_MANAGER);

	decoderOptions.expand8BitNormalsToFloat = false;

	InitDeviceObjects();
}

DrawEngineGLES::~DrawEngineGLES() {
	DestroyDeviceObjects();
}

void DrawEngineGLES::DeviceLost() {
	DestroyDeviceObjects();
	draw_ = nullptr;
	render_ = nullptr;
}

void DrawEngineGLES::DeviceRestore(DrawContext *draw) {
	draw_ = draw;
	render_ = (GLRenderManager *)draw_native(draw_, DRAW_NATIVE_RENDER_MANAGER);
	InitDeviceObjects();
}

void DrawEngineGLES::InitDeviceObjects() {

	for (int i = 0; i < GLRenderManager::MAX_INFLIGHT_FRAMES; i++) {
		frameData_[i].pushVertex = render_->CreatePushBuffer(i, GL_ARRAY_BUFFER, 2 * 1024 * 1024, 256, "game_vertex");
		frameData_[i].pushIndex = render_->CreatePushBuffer(i, GL_ELEMENT_ARRAY_BUFFER, 256 * 1024, 64, "game_index");
	}

	int stride = sizeof(TransformedVertex);
	std::vector<GLRInputLayout::Entry> entries;
	entries.push_back({ ATTR_POSITION, 4, GL_FLOAT, GL_FALSE, offsetof(TransformedVertex, x) });
	entries.push_back({ ATTR_TEXCOORD, 3, GL_FLOAT, GL_FALSE, offsetof(TransformedVertex, u) });
	entries.push_back({ ATTR_COLOR0, 4, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(TransformedVertex, color0_32) });
	entries.push_back({ ATTR_COLOR1, 3, GL_UNSIGNED_BYTE, GL_TRUE, offsetof(TransformedVertex, color1_32) });
	entries.push_back({ ATTR_NORMAL, 1, GL_FLOAT, GL_FALSE, offsetof(TransformedVertex, fog) });
	softwareInputLayout_ = render_->CreateInputLayout(entries, stride);

}

void DrawEngineGLES::DestroyDeviceObjects() {
	if (!draw_) {
		return;
	}
	draw_set_invalidation_callback(draw_, nullptr, nullptr);
	invalidationCallbackInstalled = false;

	// Beware: this could be called twice in a row, sometimes.
	for (int i = 0; i < GLRenderManager::MAX_INFLIGHT_FRAMES; i++) {
		if (!frameData_[i].pushVertex && !frameData_[i].pushIndex)
			continue;

		if (frameData_[i].pushVertex)
			render_->DeletePushBuffer(frameData_[i].pushVertex);
		if (frameData_[i].pushIndex)
			render_->DeletePushBuffer(frameData_[i].pushIndex);
		frameData_[i].pushVertex = nullptr;
		frameData_[i].pushIndex = nullptr;
	}

	if (softwareInputLayout_)
		render_->DeleteInputLayout(softwareInputLayout_);
	softwareInputLayout_ = nullptr;

	ClearInputLayoutMap();
}

void DrawEngineGLES::ClearInputLayoutMap() {
	inputLayoutMap_.Iterate([&](const uint32_t &key, GLRInputLayout *il) {
		render_->DeleteInputLayout(il);
	});
	inputLayoutMap_.Clear();
}

void DrawEngineGLES::BeginFrame() {
	if (!invalidationCallbackInstalled) {
		draw_set_invalidation_callback(draw_, [](void *user, int flags) { ((DrawEngineGLES *)user)->Invalidate(flags); }, this);
		invalidationCallbackInstalled = true;
	}

	FrameData &frameData = frameData_[render_->GetCurFrame()];
	frameData.pushIndex->Begin();
	frameData.pushVertex->Begin();

	lastRenderStepId_ = -1;
}

void DrawEngineGLES::EndFrame() {
	FrameData &frameData = frameData_[render_->GetCurFrame()];
	frameData.pushIndex->End();
	frameData.pushVertex->End();
}

struct GlTypeInfo {
	u16 type;
	u8 count;
	u8 normalized;
};

static const GlTypeInfo GLComp[] = {
	{0}, // 	DEC_NONE,
	{GL_FLOAT, 1, GL_FALSE}, // 	DEC_FLOAT_1,
	{GL_FLOAT, 2, GL_FALSE}, // 	DEC_FLOAT_2,
	{GL_FLOAT, 3, GL_FALSE}, // 	DEC_FLOAT_3,
	{GL_FLOAT, 4, GL_FALSE}, // 	DEC_FLOAT_4,
	{GL_BYTE, 4, GL_TRUE}, // 	DEC_S8_3,
	{GL_SHORT, 4, GL_TRUE},// 	DEC_S16_3,
	{GL_UNSIGNED_BYTE, 1, GL_TRUE},// 	DEC_U8_1,
	{GL_UNSIGNED_BYTE, 2, GL_TRUE},// 	DEC_U8_2,
	{GL_UNSIGNED_BYTE, 3, GL_TRUE},// 	DEC_U8_3,
	{GL_UNSIGNED_BYTE, 4, GL_TRUE},// 	DEC_U8_4,
	{GL_UNSIGNED_SHORT, 1, GL_TRUE},// 	DEC_U16_1,
	{GL_UNSIGNED_SHORT, 2, GL_TRUE},// 	DEC_U16_2,
	{GL_UNSIGNED_SHORT, 3, GL_TRUE},// 	DEC_U16_3,
	{GL_UNSIGNED_SHORT, 4, GL_TRUE},// 	DEC_U16_4,
};

static inline void VertexAttribSetup(int attrib, int fmt, int offset, std::vector<GLRInputLayout::Entry> &entries) {
	if (fmt) {
		const GlTypeInfo &type = GLComp[fmt];
		GLRInputLayout::Entry entry;
		entry.offset = offset;
		entry.location = attrib;
		entry.normalized = type.normalized;
		entry.type = type.type;
		entry.count = type.count;
		entries.push_back(entry);
	}
}

// TODO: Use VBO and get rid of the vertexData pointers - with that, we will supply only offsets
GLRInputLayout *DrawEngineGLES::SetupDecFmtForDraw(const DecVtxFormat &decFmt) {
	uint32_t key = decFmt.id;
	GLRInputLayout *inputLayout;
	if (inputLayoutMap_.Get(key, &inputLayout)) {
		return inputLayout;
	}

	std::vector<GLRInputLayout::Entry> entries;
	VertexAttribSetup(ATTR_W1, decFmt.w0fmt, decFmt.w0off, entries);
	VertexAttribSetup(ATTR_W2, decFmt.w1fmt, decFmt.w1off, entries);
	VertexAttribSetup(ATTR_TEXCOORD, decFmt.uvfmt, decFmt.uvoff, entries);
	VertexAttribSetup(ATTR_COLOR0, decFmt.c0fmt, decFmt.c0off, entries);
	VertexAttribSetup(ATTR_COLOR1, decFmt.c1fmt, decFmt.c1off, entries);
	VertexAttribSetup(ATTR_NORMAL, decFmt.nrmfmt, decFmt.nrmoff, entries);
	VertexAttribSetup(ATTR_POSITION, DEC_FLOAT_3, decFmt.posoff, entries);

	int stride = decFmt.stride;
	inputLayout = render_->CreateInputLayout(entries, stride);
	inputLayoutMap_.Insert(key, inputLayout);
	return inputLayout;
}

// A new render step means we need to flush any dynamic state. Really, any state that is reset in
// GLQueueRunner::PerformRenderPass.
void DrawEngineGLES::Invalidate(int flags) {
	if (flags & INVALIDATE_RENDER_PASS_STATE) {
		// Dirty everything that has dynamic state that will need re-recording.
		gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_RASTER_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
	}
}

void DrawEngineGLES::Flush() {
	if (!numDrawVerts) {
		return;
	}
	FrameData &frameData = frameData_[render_->GetCurFrame()];
	VShaderID vsid = 0;

	if (!render_->IsInRenderPass()) {
		// Something went badly wrong. Try to survive by simply skipping the draw, though.
		_dbg_assert_msg_(false, "Trying to DoFlush while not in a render pass. This is bad.");
		// can't goto bail here, skips too many variable initializations. So let's wipe the most important stuff.
		index_gen_setup(&indexGen, indexGen.base);
		numDecodedVerts = 0;
		numDrawVerts = 0;
		numDrawInds = 0;
		vertexCountInDrawCalls = 0;
		expandedVertsInDrawCalls = 0;
		numVertsToDecode = 0;
		decodeVertsCounter = 0;
		decodeIndsCounter = 0;
		return;
	}

	GEPrimitiveType prim = prevPrim;

	bool useHWTransform = draw_engine_can_transform(this, prim);
	if (clipFlags & CLIP_INFO_VALID) {
		if (clipFlags & CLIP_INFO_SOFT_CLIP_CULL) {
			useHWTransform = false;
		}
	}
	if (clipFlags != lastClipFlags) {
		ClipInfoFlags changed = (ClipInfoFlags)((u32)clipFlags ^ (u32)lastClipFlags);
		if (changed & (CLIP_INFO_DEPTH_CLAMP_FRAGMENT | CLIP_INFO_MIN_MAX_Z_DISCARD)) {
			gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE);
		}
		if (changed & CLIP_INFO_FLAT_Z) {
			gstate_c_dirty(DIRTY_TEXTURE_PARAMS);
		}
		lastClipFlags = clipFlags;
	}

	if (useHWTransform != lastUseHwTransform) {
		gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE);
		lastUseHwTransform = useHWTransform;
	}

	GLRBuffer *vertexBuffer = nullptr;
	GLRBuffer *indexBuffer = nullptr;
	uint32_t vertexBufferOffset = 0;
	uint32_t indexBufferOffset = 0;

	Shader *vshader = shaderManager_->ApplyVertexShader(useHWTransform, decoder->fmt_, clipFlags, &vsid);
	if (!vshader) {
		// Both the requested shader and the software transform fallback failed to compile.
		// Not much we can do here, let's skip drawing. Note that the failure is cached.
		WARN_LOG_N_TIMES(novshader, 5, Log::G3D, "Skipping draw, no vertex shader");
		goto bail;
	}

	useHWTransform = vshader->UseHWTransform();  // In case shader compilation failed and it fell back.

	if (useHWTransform) {
		if (lastVType & GE_VTYPE_WEIGHT_MASK) {
			// If software skinning, we're predecoding into "decoded". So make sure we're done, then push that content.
			draw_engine_decode_verts(this, decoder, decoded);
			uint32_t size = numDecodedVerts * decoder->decFmt.stride;
			u8 *dest = (u8 *)frameData.pushVertex->Allocate(size, 4, &vertexBuffer, &vertexBufferOffset);
			memcpy(dest, decoded, size);
		} else {
			// Figure out how much pushbuffer space we need to allocate.
			int vertsToDecode = draw_engine_verts_to_decode(this);
			u8 *dest = (u8 *)frameData.pushVertex->Allocate(vertsToDecode * decoder->decFmt.stride, 4, &vertexBuffer, &vertexBufferOffset);
			draw_engine_decode_verts(this, decoder, dest);
		}

		int vertexCount;
		int maxIndex;
		bool useElements;
		if (!depthRaster && !draw_engine_pure(this)) {
			// Generated into the memory they are drawn from; the depth raster reads decIndex.
			u16 *dest = (u16 *)frameData.pushIndex->Allocate(sizeof(uint16_t) * draw_engine_index_bound(this), 2, &indexBuffer, &indexBufferOffset);
			draw_engine_indices_to(this, dest, &prim, &vertexCount, &maxIndex, &useElements);
		} else {
			draw_engine_indices(this, &prim, &vertexCount, &maxIndex, &useElements, false);
			if (useElements) {
				uint32_t esz = sizeof(uint16_t) * vertexCount;
				void *dest = frameData.pushIndex->Allocate(esz, 2, &indexBuffer, &indexBufferOffset);
				memcpy(dest, decIndex, esz);
			}
		}
		gpuStats.perFrame.numVertsDrawn += vertexCount;

		bool hasColor = (lastVType & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
		if (gstate_is_mode_through()) {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate_material_ambient_a() == 255);
		} else {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate_material_ambient_a() == 255) && (!gstate_is_lighting_enabled() || gstate_ambient_a() == 255);
		}

		if (gstate_c_is_dirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate_is_mode_clear() && gstate_is_texture_map_enabled()) {
			TextureApplyResult textureResult = texture_cache_apply(textureCache_, true);
			texture_cache_apply_sampler(textureCache_, &textureResult, clipFlags & CLIP_INFO_FLAT_Z, false);
			gstate_c_clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		} else if (gstate_texture_address(0) == (gstate_frame_buf_raw_address() | 0x04000000)) {
			// This catches the case of clearing a texture. (#10957)
			gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
		}

		// Need to ApplyDrawState after ApplyTexture because depal can launch a render pass and that wrecks the state.
		ApplyDrawState(prim);
		ApplyDrawStateLate(false, 0);
		
		LinkedShader *program = shaderManager_->ApplyFragmentShader(vsid, vshader, pipelineState, clipFlags, false);
		if (!program) {
			// Failed to link. No program is bound, so drawing would use whatever was bound before.
			goto bail;
		}

		GLRInputLayout *inputLayout = SetupDecFmtForDraw(decoder->decFmt);
		if (useElements) {
			render_->DrawIndexed(inputLayout,
				vertexBuffer, vertexBufferOffset,
				indexBuffer, indexBufferOffset,
				glprim[prim], vertexCount, GL_UNSIGNED_SHORT, 1, maxIndex - 1);
		} else {
			render_->Draw(
				inputLayout, vertexBuffer, vertexBufferOffset,
				glprim[prim], 0, vertexCount);
		}
		if (depthRaster) {
			draw_engine_depth_raw(this, prim, vertexCount);
		}
	} else {
		draw_engine_decode_verts(this, decoder, decoded);
		int vertexCount = draw_engine_decode_inds(this);

		bool hasColor = (lastVType & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
		if (gstate_is_mode_through()) {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate_material_ambient_a() == 255);
		} else {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate_material_ambient_a() == 255) && (!gstate_is_lighting_enabled() || gstate_ambient_a() == 255);
		}

		prim = index_gen_prim(drawInds[0].prim);

		int maxIndex = numDecodedVerts;

		// TODO: Split up into multiple draw calls for GLES 2.0 where you can't guarantee support for more than 0x10000 verts.
		if (gl_extensions.IsGLES && !gl_extensions.GLES3) {
			constexpr int vertexCountLimit = 0x10000 / 3;
			if (vertexCount > vertexCountLimit) {
				WARN_LOG_ONCE(manyVerts, Log::G3D, "Truncating vertex count from %d to %d", vertexCount, vertexCountLimit);
				vertexCount = vertexCountLimit;
			}
		}

		// At this point, rect and line primitives are still preserved as such. So, it's the best time to do software depth raster.
		// We could piggyback on the viewport transform below, but it gets complicated since it's different per-backend. Which we really
		// should clean up one day...
		if (depthRaster) {
			draw_engine_depth_decoded(this, prim, vertexCount);
		}

		bool textureNeedsApply = false;
		TextureApplyResult textureResult{};
		if (gstate_c_is_dirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate_is_mode_clear() && gstate_is_texture_map_enabled()) {
			gstate_c_clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
			gstate_c.dstSquared = false;
			textureResult = texture_cache_apply(textureCache_, true);
			textureNeedsApply = true;
		} else if (gstate_texture_address(0) == (gstate_frame_buf_raw_address() | 0x04000000)) {
			// This catches the case of clearing a texture. (#10957)
			gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
		}

		u16 *inds = decIndex;
		SoftwareTransformResult result{};
		SoftwareTransformParams params{};
		params.everUsedEqualDepth = everUsedEqualDepth;
		params.decoded = decoded;
		params.transformed = transformed;
		params.transformedExpanded = transformedExpanded;
		params.allowClear = gl_extensions.gpuVendor != GPU_VENDOR_IMGTEC;  // Clear in OpenGL respects scissor rects, so we'll use it.
		params.allowSeparateAlphaClear = true;
		params.clipInfoFlags = clipFlags;

		const SoftwareTransformAction action = software_transform(&params, prim, decoder->fmt_, &decoder->decFmt, numDecodedVerts, VERTEX_BUFFER_MAX, vertexCount, &inds, draw_engine_remaining_indices(this, inds), &result);
		if (textureNeedsApply) {
			texture_cache_apply_sampler(textureCache_, &textureResult, clipFlags & CLIP_INFO_FLAT_Z, result.pixelMapped);
			if (gstate_c.dstSquared) {
				gstate_c_dirty(DIRTY_BLEND_STATE);
			}
		}

		// Need to ApplyDrawState after ApplyTexture because depal can launch a render pass and that wrecks the state.
		ApplyDrawState(prim);
		ApplyDrawStateLate(result.setStencil, result.stencilValue);

		LinkedShader *linked = shaderManager_->ApplyFragmentShader(vsid, vshader, pipelineState, clipFlags, result.pixelMapped);
		if (!linked) {
			// Not much we can do here. Let's skip drawing.
			goto bail;
		}

		if (action == SW_DRAW_INDEXED) {
			vertexBufferOffset = (uint32_t)frameData.pushVertex->Push(result.drawBuffer, result.drawVertexCount * sizeof(TransformedVertex), 4, &vertexBuffer);
			indexBufferOffset = (uint32_t)frameData.pushIndex->Push(inds, sizeof(uint16_t) * result.drawIndexCount, 2, &indexBuffer);
			render_->DrawIndexed(
				softwareInputLayout_, vertexBuffer, vertexBufferOffset, indexBuffer, indexBufferOffset,
				glprim[prim], result.drawIndexCount, GL_UNSIGNED_SHORT, 1, result.drawVertexCount - 1);
			gpuStats.perFrame.numVertsDrawn += result.drawIndexCount;
		} else if (action == SW_CLEAR) {
			u32 clearColor = result.color;
			float clearDepth = result.depth;

			bool colorMask = gstate_is_clear_mode_color_mask();
			bool alphaMask = gstate_is_clear_mode_alpha_mask();
			bool depthMask = gstate_is_clear_mode_depth_mask();

			GLbitfield target = 0;
			// Without this, we will clear RGB when clearing stencil, which breaks games.
			uint8_t rgbaMask = (colorMask ? 7 : 0) | (alphaMask ? 8 : 0);
			if (colorMask || alphaMask) target |= GL_COLOR_BUFFER_BIT;
			if (alphaMask) target |= GL_STENCIL_BUFFER_BIT;
			if (depthMask) target |= GL_DEPTH_BUFFER_BIT;

			render_->Clear(clearColor, clearDepth, clearColor >> 24, target, rgbaMask, vpAndScissor_.scissorX, vpAndScissor_.scissorY, vpAndScissor_.scissorW, vpAndScissor_.scissorH);

			if (gstate_c_use(GPU_USE_CLEAR_RAM_HACK) && colorMask && (alphaMask || gstate_c.framebufFormat == GE_FORMAT_565)) {
				int scissorX1 = gstate_scissor_x1();
				int scissorY1 = gstate_scissor_y1();
				int scissorX2 = gstate_scissor_x2() + 1;
				int scissorY2 = gstate_scissor_y2() + 1;
				fbm_clear_memory(framebufferManager_, scissorX1, scissorY1, scissorX2, scissorY2, clearColor);
			}
			gstate_c_dirty(DIRTY_BLEND_STATE);  // Make sure the color mask gets re-applied.
		}
	}

bail:
	draw_engine_drawn(this);
	fbm_color_updated(framebufferManager_, gstate_c.skipDrawReason);
}
