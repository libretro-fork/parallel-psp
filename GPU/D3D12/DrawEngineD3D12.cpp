// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <functional>

#include "Common/Log.h"
#include "Common/Profiler/Profiler.h"
#include "Common/GPU/D3D12/psp_d3d12.h"

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/SplineCommon.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/D3D12/DrawEngineD3D12.h"
#include "GPU/D3D12/TextureCacheD3D12.h"
#include "GPU/D3D12/ShaderManagerD3D12.h"
#include "GPU/D3D12/PipelineManagerD3D12.h"
#include "GPU/D3D12/FramebufferManagerD3D12.h"
#include "GPU/D3D12/psp_d3d12_motion.h"

// A constant buffer is read in blocks of 256 bytes.
static constexpr size_t UBO_ALIGN = 256;

DrawEngineD3D12::DrawEngineD3D12(Draw::DrawContext *draw) : draw_(draw) {
	decOptions_.expand8BitNormalsToFloat = false;
}

DrawEngineD3D12::~DrawEngineD3D12() {
	DestroyDeviceObjects();
}

void DrawEngineD3D12::InitDeviceObjects() {
	device_ = (pd3d12_t *)draw_->GetNativeObject(Draw::NativeObject::DEVICE_EX);
	layout_ = pd3d12_game_layout(device_);
	if (!layout_)
		ERROR_LOG(Log::G3D, "D3D12: no root signature for the draws");

	// For the framebuffer copy and the palette: clamped, without mip levels.
	pd3d12_sampler_desc_t samp{};
	samp.filter = 0;  // D3D12_FILTER_MIN_MAG_MIP_POINT
	samp.address[0] = samp.address[1] = samp.address[2] = 3;  // D3D12_TEXTURE_ADDRESS_MODE_CLAMP
	samp.max_lod = 1000.0f;
	samplerNearest_ = pd3d12_sampler(device_, &samp);
	samp.filter = 0x14;  // D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT
	samplerLinear_ = pd3d12_sampler(device_, &samp);

	// Only with a frontend that has a temporal upscaler: its pipeline states are made here.
	if (tu_has_interface()) {
		motionPass_ = pd3d12_motion_create(device_);
		if (!motionPass_)
			WARN_LOG(Log::G3D, "The temporal upscaler's motion vectors cannot be drawn on this device");
		tu_set_supported(motionPass_ != nullptr);
	}
}

void DrawEngineD3D12::DestroyDeviceObjects() {
	if (!draw_)
		return;
	draw_->SetInvalidationCallback(InvalidationCallback());
	invalidationCallbackInstalled_ = false;
	tu_set_supported(false);
	pd3d12_motion_destroy(device_, motionPass_);
	motionPass_ = nullptr;
	if (layout_)
		pd3d12_layout_release(device_, layout_);
	layout_ = nullptr;
	lastPipeline_ = nullptr;
	texture_ = nullptr;
	boundSecondary_ = nullptr;
	boundDepal_ = nullptr;
}

void DrawEngineD3D12::DeviceLost() {
	DestroyDeviceObjects();
	DirtyAllUBOs();
	draw_ = nullptr;
	device_ = nullptr;
}

void DrawEngineD3D12::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
	InitDeviceObjects();
}

void DrawEngineD3D12::BeginFrame() {
	DrawEngineCommon::BeginFrame();
	if (!invalidationCallbackInstalled_) {
		draw_->SetInvalidationCallback(std::bind(&DrawEngineD3D12::Invalidate, this, std::placeholders::_1));
		invalidationCallbackInstalled_ = true;
	}
	lastPipeline_ = nullptr;
	// Bound again when needed: nothing of an earlier frame lingers.
	boundDepal_ = nullptr;
	boundSecondary_ = nullptr;
	DirtyAllUBOs();
	AssertEmpty();
}

void DrawEngineD3D12::EndFrame() {
	AssertEmpty();
}

void DrawEngineD3D12::DirtyAllUBOs() {
	baseAddress_ = 0;
	lightAddress_ = 0;
	dirtyUniforms_ = DIRTY_BASE_UNIFORMS | DIRTY_LIGHT_UNIFORMS;
	texture_ = nullptr;
	sampler_ = 0;
	gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
}

void DrawEngineD3D12::Invalidate(InvalidationCallbackFlags flags) {
	if (flags & InvalidationCallbackFlags::RENDER_PASS_STATE) {
		// Another target: its viewport and scissor are on the list, and thin3d may have drawn.
		gstate_c.Dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		lastPipeline_ = nullptr;
	}
}

// ---- State: GPU/Vulkan/StateMappingVulkan.cpp's part, in Direct3D 12's values ----

static const uint8_t blendFactorLookup[(size_t)BlendFactor::COUNT] = {
	1,   // ZERO
	2,   // ONE
	3,   // SRC_COLOR
	4,   // INV_SRC_COLOR
	9,   // DEST_COLOR
	10,  // INV_DEST_COLOR
	5,   // SRC_ALPHA
	6,   // INV_SRC_ALPHA
	7,   // DEST_ALPHA
	8,   // INV_DEST_ALPHA
	14,  // BLEND_FACTOR
	15,  // INV_BLEND_FACTOR
	14,  // (constant alpha: the blend factor)
	15,
	16,  // SRC1_COLOR
	17,  // INV_SRC1_COLOR
	18,  // SRC1_ALPHA
	19,  // INV_SRC1_ALPHA
	2,
};

// Direct3D takes no colour factor for the alpha channel: its alpha is the same factor.
static uint8_t AlphaFactor(uint8_t factor) {
	switch (factor) {
	case 3: return 5;
	case 4: return 6;
	case 9: return 7;
	case 10: return 8;
	case 16: return 18;
	case 17: return 19;
	default: return factor;
	}
}

static const uint8_t blendEqLookup[(size_t)BlendEq::COUNT] = { 1, 2, 3, 4, 5 };
// GE order: never, always, equal, not equal, less, less or equal, greater, greater or equal.
static const uint8_t compareOps[] = { 1, 8, 3, 6, 2, 4, 5, 7 };
// GE order: keep, zero, replace, invert, increment, decrement (both saturate).
static const uint8_t stencilOps[] = { 1, 2, 3, 6, 4, 5, 1, 1 };
static constexpr uint8_t D3D12_OP_REPLACE = 3;
static constexpr uint8_t D3D12_CMP_ALWAYS = 8;
static constexpr uint8_t D3D12_CMP_LESS = 2;

void DrawEngineD3D12::ConvertStateToKey(int prim) {
	pd3d12_game_key_t &key = pipelineKey_;
	D3D12DynamicState &dynState = dynState_;
	// No fans and no points or lines here: lists, and strips as they come.
	key.topology = prim == GE_PRIM_TRIANGLE_STRIP ? 5 : 4;

	bool useBufferedRendering = framebufferManager_->UseBufferedRendering();

	if (gstate_c.IsDirty(DIRTY_BLEND_STATE)) {
		if (gstate.isModeClear()) {
			key.blend_enable = false;
			key.blend_op = key.blend_op_alpha = 1;
			key.blend_src = key.blend_src_alpha = 2;
			key.blend_dst = key.blend_dst_alpha = 1;
			dynState.useBlendColor = false;
			bool colorMask = gstate.isClearModeColorMask();
			bool alphaMask = gstate.isClearModeAlphaMask();
			key.write_mask = (colorMask ? 7 : 0) | (alphaMask ? 8 : 0);
		} else {
			pipelineState_.Convert(draw_->GetShaderLanguageDesc().bitwiseOps, gstate_c.Use(GPU_USE_SHADER_BLENDING));
			GenericMaskState &maskState = pipelineState_.maskState;
			GenericBlendState &blendState = pipelineState_.blendState;

			if (pipelineState_.FramebufferRead() && useBufferedRendering) {
				ApplyFramebufferRead(&fboTexBindState_);
				// The shader blends: what is left for the blend state is alpha.
				ApplyStencilReplaceAndLogicOpIgnoreBlend(blendState.replaceAlphaWithStencil, blendState);
				dirtyRequiresRecheck_ |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
			} else if (fboTexBound_) {
				boundSecondary_ = nullptr;
				fboTexBound_ = false;
				dirtyRequiresRecheck_ |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
			}

			if (blendState.blendEnabled) {
				key.blend_enable = true;
				key.blend_op = blendEqLookup[(size_t)blendState.eqColor];
				key.blend_op_alpha = blendEqLookup[(size_t)blendState.eqAlpha];
				key.blend_src = blendFactorLookup[(size_t)blendState.srcColor];
				key.blend_src_alpha = AlphaFactor(blendFactorLookup[(size_t)blendState.srcAlpha]);
				key.blend_dst = blendFactorLookup[(size_t)blendState.dstColor];
				key.blend_dst_alpha = AlphaFactor(blendFactorLookup[(size_t)blendState.dstAlpha]);
				if (blendState.dirtyShaderBlendFixValues) {
					dirtyRequiresRecheck_ |= DIRTY_SHADERBLEND;
					gstate_c.Dirty(DIRTY_SHADERBLEND);
				}
				dynState.useBlendColor = blendState.useBlendColor;
				if (blendState.useBlendColor)
					dynState.blendColor = blendState.blendColor;
			} else {
				key.blend_enable = false;
				key.blend_op = key.blend_op_alpha = 1;
				key.blend_src = key.blend_src_alpha = 2;
				key.blend_dst = key.blend_dst_alpha = 1;
				dynState.useBlendColor = false;
			}
			key.write_mask = maskState.channelMask;  // the bits match
			// (no logic operations on a normalized target in Direct3D 12: GPU_USE_LOGIC_OP is
			// off, and the shaders and the blend state above stand in where they can)
		}
	}

	if (gstate_c.IsDirty(DIRTY_RASTER_STATE)) {
		bool wantCull = !gstate.isModeClear() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP && gstate.isCullEnabled();
		// D3D12_CULL_MODE: none 1, front 2, back 3.
		key.cull = wantCull ? (gstate.getCullMode() ? 2 : 3) : 1;
		if (gstate.isModeClear() || gstate.isModeThrough()) {
			key.depth_clamp = false;
		} else if (gstate.getDepthRangeMin() == 0 || gstate.getDepthRangeMax() == 65535) {
			key.depth_clamp = gstate.isDepthClipEnabled() && gstate_c.Use(GPU_USE_DEPTH_CLAMP);
		} else {
			key.depth_clamp = false;
		}
	}

	if (gstate_c.IsDirty(DIRTY_DEPTHSTENCIL_STATE)) {
		GenericStencilFuncState stencilState;
		ConvertStencilFuncState(stencilState);
		key.stencil_read_mask = 0xff;
		key.stencil_write_mask = 0xff;

		if (gstate.isModeClear()) {
			key.depth_test = true;
			key.depth_func = D3D12_CMP_ALWAYS;
			key.depth_write = gstate.isClearModeDepthMask();
			key.stencil_func = D3D12_CMP_ALWAYS;
			key.stencil_pass = key.stencil_fail = key.stencil_depth_fail = D3D12_OP_REPLACE;
			if (gstate.isClearModeAlphaMask()) {
				key.stencil_enable = true;
				dynState.useStencil = true;
				// The vertex's alpha, set with the draw; the write mask applies all the same.
				dynState.stencilRef = 0xFF;
				key.stencil_write_mask = stencilState.writeMask;
			} else {
				key.stencil_enable = false;
				dynState.useStencil = false;
			}
		} else {
			if (!IsDepthTestEffectivelyDisabled()) {
				key.depth_test = true;
				key.depth_func = compareOps[gstate.getDepthTestFunction()];
				key.depth_write = gstate.isDepthWriteEnabled();
				UpdateEverUsedEqualDepth(gstate.getDepthTestFunction());
			} else {
				key.depth_test = false;
				key.depth_write = false;
				key.depth_func = D3D12_CMP_ALWAYS;
			}

			if (stencilState.enabled) {
				key.stencil_enable = true;
				key.stencil_func = compareOps[stencilState.testFunc];
				key.stencil_pass = stencilOps[stencilState.zPass];
				key.stencil_fail = stencilOps[stencilState.sFail];
				key.stencil_depth_fail = stencilOps[stencilState.zFail];
				// The masks are the pipeline state's in Direct3D 12; the reference is the list's.
				key.stencil_read_mask = stencilState.testMask;
				key.stencil_write_mask = stencilState.writeMask;
				dynState.useStencil = true;
				dynState.stencilRef = stencilState.testRef;

				// Zeros to alpha and stencil where depth fails: the inverse test, as on Vulkan.
				if (SpongebobDepthInverseConditions(stencilState)) {
					key.blend_enable = true;
					key.blend_op = key.blend_op_alpha = 1;
					key.blend_src = key.blend_dst = 1;
					key.blend_src_alpha = key.blend_dst_alpha = 1;
					key.write_mask = 8;
					key.depth_func = D3D12_CMP_LESS;
					key.stencil_func = D3D12_CMP_ALWAYS;
					key.stencil_pass = 2;
					key.stencil_fail = 2;
					key.stencil_depth_fail = 1;
					dirtyRequiresRecheck_ |= DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE;
					gstate_c.Dirty(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE);
				}
			} else {
				key.stencil_enable = false;
				key.stencil_func = D3D12_CMP_ALWAYS;
				key.stencil_pass = key.stencil_fail = key.stencil_depth_fail = D3D12_OP_REPLACE;
				dynState.useStencil = false;
			}
		}
	}

	if (gstate_c.IsDirty(DIRTY_VIEWPORTSCISSOR_STATE)) {
		ViewportAndScissor vpAndScissor;
		ConvertViewportAndScissor(
			framebufferManager_->GetDisplayLayoutConfigCopy(),
			useBufferedRendering,
			framebufferManager_->GetRenderWidth(), framebufferManager_->GetRenderHeight(),
			framebufferManager_->GetTargetBufferWidth(), framebufferManager_->GetTargetBufferHeight(),
			vpAndScissor);
		dynState.viewport[0] = vpAndScissor.viewportX;
		dynState.viewport[1] = vpAndScissor.viewportY;
		dynState.viewport[2] = vpAndScissor.viewportW;
		dynState.viewport[3] = vpAndScissor.viewportH;
		dynState.scissor[0] = vpAndScissor.scissorX;
		dynState.scissor[1] = vpAndScissor.scissorY;
		dynState.scissor[2] = vpAndScissor.scissorW > 0 ? vpAndScissor.scissorW : 0;
		dynState.scissor[3] = vpAndScissor.scissorH > 0 ? vpAndScissor.scissorH : 0;
	}
}

void DrawEngineD3D12::BindShaderBlendTex() {
	if (!gstate.isModeClear() && fboTexBindState_ == FBO_TEX_COPY_BIND_TEX) {
		VirtualFramebuffer *curRenderVfb = framebufferManager_->GetCurrentRenderVFB();
		framebufferManager_->BindFramebufferAsColorTexture(1, curRenderVfb, BINDFBCOLOR_MAY_COPY | BINDFBCOLOR_UNCACHED, Draw::ALL_LAYERS);
		boundSecondary_ = (pd3d12_texture_t *)draw_->GetNativeObject(Draw::NativeObject::BOUND_TEXTURE1_IMAGEVIEW);
		fboTexBound_ = true;
		fboTexBindState_ = FBO_TEX_NONE;
		// Dirty, so that the copy is made again next time.
		dirtyRequiresRecheck_ |= DIRTY_BLEND_STATE;
	} else {
		boundSecondary_ = nullptr;
	}
}

void DrawEngineD3D12::ApplyDrawStateLate(bool applyStencilRef, uint8_t stencilRef, bool useBlendConstant) {
	if (gstate_c.IsDirty(DIRTY_VIEWPORTSCISSOR_STATE)) {
		pd3d12_set_scissor(device_, dynState_.scissor[0], dynState_.scissor[1], dynState_.scissor[2], dynState_.scissor[3]);
		pd3d12_set_viewport(device_, dynState_.viewport[0], dynState_.viewport[1], dynState_.viewport[2], dynState_.viewport[3], 0.0f, 1.0f);
	}
	if ((gstate_c.IsDirty(DIRTY_DEPTHSTENCIL_STATE) && dynState_.useStencil) || applyStencilRef)
		pd3d12_set_stencil_ref(device_, applyStencilRef ? stencilRef : dynState_.stencilRef);
	if (gstate_c.IsDirty(DIRTY_BLEND_STATE) && useBlendConstant) {
		float color[4];
		Uint8x4ToFloat4(color, dynState_.blendColor);
		pd3d12_set_blend_factor(device_, color);
	}
}

// ---- Drawing ----

bool DrawEngineD3D12::ApplyPipeline(GEPrimitiveType prim, bool useHWTransform, bool setStencil, uint8_t stencilValue) {
	if (!lastPipeline_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE) || prim != lastPrim_) {
		if (prim != lastPrim_ || gstate_c.IsDirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE))
			ConvertStateToKey(prim);

		VShaderID vshaderID;
		FShaderID fshaderID;
		shaderManager_->GetShaderIDs(prim, dec_->VertexType(), &vshaderID, &fshaderID, pipelineState_, useHWTransform, clipInfoFlags_);
		const D3D12GameShader *vs = shaderManager_->GetVertexShaderFromID(vshaderID);
		const D3D12GameShader *fs = shaderManager_->GetFragmentShaderFromID(fshaderID);
		D3D12GamePipeline *pipeline = pipelineManager_->GetOrCreatePipeline(layout_, pipelineKey_, &dec_->decFmt, vs, fs, useHWTransform, vshaderID.Bit(VS_BIT_LMODE));
		if (!pipeline)
			return false;
		BindShaderBlendTex();  // (may copy: before anything of the draw is bound)

		if (pipeline != lastPipeline_ && lastPipeline_ && !(lastPipeline_->usesBlendConstant && pipeline->usesBlendConstant))
			gstate_c.Dirty(DIRTY_BLEND_STATE);
		lastPipeline_ = pipeline;
		vsSpec_ = vs->specAddress;
		fsSpec_ = fs->specAddress;
		ApplyDrawStateLate(setStencil, stencilValue, pipeline->usesBlendConstant);
		gstate_c.Clean(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
		gstate_c.Dirty(dirtyRequiresRecheck_);
		dirtyRequiresRecheck_ = 0;
	}
	lastPrim_ = prim;
	return true;
}

void DrawEngineD3D12::BindDraw(bool pixelMapped) {
	dirtyUniforms_ |= shaderManager_->UpdateUniforms(framebufferManager_->UseBufferedRendering(), pixelMapped);
	unsigned serial = pd3d12_serial(device_);
	if (serial != uboSerial_) {
		// Another list: what was pushed for the last one is not this one's.
		uboSerial_ = serial;
		baseAddress_ = 0;
		lightAddress_ = 0;
	}
	if ((dirtyUniforms_ & DIRTY_BASE_UNIFORMS) || !baseAddress_) {
		static_assert(sizeof(UB_VS_FS_Base) <= 2 * UBO_ALIGN, "the base block grew");
		void *memory = pd3d12_push(device_, 2 * UBO_ALIGN, UBO_ALIGN, &baseAddress_);
		if (memory)
			memcpy(memory, &shaderManager_->BaseBlock(), sizeof(UB_VS_FS_Base));
		dirtyUniforms_ &= ~DIRTY_BASE_UNIFORMS;
	}
	if ((dirtyUniforms_ & DIRTY_LIGHT_UNIFORMS) || !lightAddress_) {
		static_assert(sizeof(UB_VS_Lights) <= 2 * UBO_ALIGN, "the light block grew");
		void *memory = pd3d12_push(device_, 2 * UBO_ALIGN, UBO_ALIGN, &lightAddress_);
		if (memory)
			memcpy(memory, &shaderManager_->LightBlock(), sizeof(UB_VS_Lights));
		dirtyUniforms_ &= ~DIRTY_LIGHT_UNIFORMS;
	}
	// What is bound stays bound: the device core sends only what differs.
	pd3d12_bind_pipeline(device_, lastPipeline_->pipeline);
	pd3d12_bind_constants(device_, PD3D12_GAME_BASE, baseAddress_);
	pd3d12_bind_constants(device_, PD3D12_GAME_LIGHTS, lightAddress_);
	pd3d12_bind_constants(device_, PD3D12_GAME_SPEC_VERTEX, vsSpec_);
	pd3d12_bind_constants(device_, PD3D12_GAME_SPEC_PIXEL, fsSpec_);
	pd3d12_bind_texture(device_, PD3D12_GAME_TEXTURE, texture_);
	pd3d12_bind_sampler(device_, PD3D12_GAME_SAMPLER, sampler_);
	pd3d12_bind_texture(device_, PD3D12_GAME_FRAMEBUFFER, boundSecondary_);
	pd3d12_bind_sampler(device_, PD3D12_GAME_SAMPLER + 1, samplerNearest_);
	pd3d12_bind_texture(device_, PD3D12_GAME_PALETTE, boundDepal_);
	pd3d12_bind_sampler(device_, PD3D12_GAME_SAMPLER + 2, (boundDepal_ && boundDepalSmoothed_) ? samplerLinear_ : samplerNearest_);
}

void DrawEngineD3D12::ApplyTextureHandles() {
	textureCache_->GetHandles(&texture_, &sampler_);
}

void DrawEngineD3D12::ResetAfterSkippedDraw() {
	indexGen.Reset();
	numDecodedVerts_ = 0;
	numDrawVerts_ = 0;
	numDrawInds_ = 0;
	vertexCountInDrawCalls_ = 0;
	expandedVertsInDrawCalls_ = 0;
	numVertsToDecode_ = 0;
	decodeIndsCounter_ = 0;
	decodeVertsCounter_ = 0;
	gstate_c.vertexFullAlpha = true;
}

// The inline wrapper in the header checks for numDrawCalls_ == 0
void DrawEngineD3D12::Flush() {
	if (!numDrawVerts_)
		return;

	PROFILE_THIS_SCOPE("Flush");
	GEPrimitiveType prim = prevPrim_;

	if (motionPass_) {
		const VirtualFramebuffer *vfb = framebufferManager_->GetCurrentRenderVFB();
		if (tu_begin_draw(vfb ? vfb->fb_address : 0, vfb && (vfb->usageFlags & FB_USAGE_DISPLAYED_FRAMEBUFFER) != 0, vfb ? vfb->renderScaleFactor : 0)) {
			gstate_c.Dirty(DIRTY_FRAMEBUFFER_DIM);
		}
	}
	// Kept for the temporal upscaler's motion vectors: read back from memory of our own.
	const bool recordMotion = motionPass_ && tu_recording() && !gstate.isModeClear();

	// Direct3D's flat colour is the first vertex's and the PSP's the last: a flat
	// shaded draw is always indexed, and its indices are turned round.
	const bool flatShaded = gstate.getShadeMode() == GE_SHADE_FLAT;
	bool useHWTransform = CanUseHardwareTransform(prim);
	if ((clipInfoFlags_ & ClipInfoFlags::Valid) && (clipInfoFlags_ & ClipInfoFlags::SoftClipCull))
		useHWTransform = false;
	if (clipInfoFlags_ != lastClipInfoFlags_) {
		ClipInfoFlags changed = (ClipInfoFlags)((u32)clipInfoFlags_ ^ (u32)lastClipInfoFlags_);
		if (changed & (ClipInfoFlags::DepthClampFragment | ClipInfoFlags::MinMaxZDiscard))
			gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE);
		if (changed & ClipInfoFlags::FlatZ)
			gstate_c.Dirty(DIRTY_TEXTURE_PARAMS);
		lastClipInfoFlags_ = clipInfoFlags_;
	}
	if (useHWTransform != lastUseHwTransform_) {
		gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE | DIRTY_RASTER_STATE);
		lastUseHwTransform_ = useHWTransform;
	}

	if (useHWTransform) {
		// Decoded into the list's upload memory, unless they are read again here.
		uint64_t vbAddress = 0;
		size_t vbSize;
		u8 *dest;
		if ((lastVType_ & GE_VTYPE_WEIGHT_MASK) || recordMotion) {
			DecodeVerts(dec_, decoded_);
			vbSize = (size_t)numDecodedVerts_ * dec_->GetDecVtxFmt().stride;
			dest = (u8 *)pd3d12_push(device_, vbSize, 16, &vbAddress);
			if (dest)
				memcpy(dest, decoded_, vbSize);
		} else {
			vbSize = (size_t)ComputeNumVertsToDecode() * dec_->GetDecVtxFmt().stride;
			dest = (u8 *)pd3d12_push(device_, vbSize, 16, &vbAddress);
			if (dest)
				DecodeVerts(dec_, dest);
		}
		unsigned vbSerial = pd3d12_serial(device_);
		if (!dest) {
			ResetAfterSkippedDraw();
			return;
		}

		int vertexCount;
		int maxIndex;
		bool useElements;
		// The indices are generated into the list's memory too, unless they are read again
		// here (the motion vectors, the depth raster).
		uint64_t ibAddress = 0;
		u16 *indsDest = nullptr;
		if (!recordMotion && !useDepthRaster_ && !flatShaded && !CollectedPureDraw())
			indsDest = (u16 *)pd3d12_push(device_, sizeof(uint16_t) * IndexBound(), 16, &ibAddress);
		if (indsDest) {
			DecodeIndsAndGetDataTo(indsDest, &prim, &vertexCount, &maxIndex, &useElements);
		} else {
			DecodeIndsAndGetData(&prim, &vertexCount, &maxIndex, &useElements, flatShaded);
			if (flatShaded)
				IndexBufferProvokingLastToFirst(prim, decIndex_, vertexCount);
		}
		gpuStats.perFrame.numVertsDrawn += vertexCount;

		bool hasColor = (lastVType_ & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
		if (gstate.isModeThrough()) {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate.getMaterialAmbientA() == 255);
		} else {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate.getMaterialAmbientA() == 255) && (!gstate.isLightingEnabled() || gstate.getAmbientA() == 255);
		}

		if (gstate_c.IsDirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate.isModeClear() && gstate.isTextureMapEnabled()) {
			gstate_c.Clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
			const TextureApplyResult textureResult = textureCache_->ApplyTexture(true);
			textureCache_->ApplySampler(textureResult, clipInfoFlags_ & ClipInfoFlags::FlatZ, false);
			ApplyTextureHandles();
		} else if (gstate.getTextureAddress(0) == (gstate.getFrameBufRawAddress() | 0x04000000)) {
			// This catches the case of clearing a texture.
			gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
		}

		if (!ApplyPipeline(prim, true, false, 0)) {
			ResetAfterSkippedDraw();
			return;
		}
		BindDraw(false);

		if (pd3d12_serial(device_) != vbSerial) {
			// A readback on the way sent the list the vertices were pushed for. Its
			// memory can still be read: over to this list's.
			u8 *again = (u8 *)pd3d12_push(device_, vbSize, 16, &vbAddress);
			if (!again) {
				ResetAfterSkippedDraw();
				return;
			}
			memcpy(again, dest, vbSize);
			// (and the indices, from where they were generated)
			if (indsDest) {
				const u16 *first = indsDest;
				indsDest = (u16 *)pd3d12_push(device_, sizeof(uint16_t) * vertexCount, 16, &ibAddress);
				if (!indsDest) {
					ResetAfterSkippedDraw();
					return;
				}
				memcpy(indsDest, first, sizeof(uint16_t) * vertexCount);
			}
		}
		pd3d12_bind_vertices(device_, vbAddress, vbSize);
		if (useElements) {
			void *indices = indsDest ? indsDest : pd3d12_push(device_, sizeof(uint16_t) * vertexCount, 16, &ibAddress);
			if (indices) {
				if (!indsDest)
					memcpy(indices, decIndex_, sizeof(uint16_t) * vertexCount);
				pd3d12_bind_indices(device_, ibAddress, sizeof(uint16_t) * vertexCount);
				pd3d12_draw_indexed(device_, vertexCount, 0, 0);
			}
		} else {
			pd3d12_draw(device_, vertexCount, 0);
		}
		if (recordMotion) {
			const DecVtxFormat &fmt = dec_->GetDecVtxFmt();
			RecordMotion(true, decoded_ + fmt.posoff, fmt.stride, useElements ? numDecodedVerts_ : vertexCount, useElements ? decIndex_ : nullptr, useElements ? vertexCount : 0);
		}
		if (useDepthRaster_)
			DepthRasterSubmitRaw(prim, dec_, dec_->VertexType(), vertexCount);
	} else {
		gpuStats.perFrame.numSoftTransformedDraws++;
		PROFILE_THIS_SCOPE("soft");

		DecodeVerts(dec_, decoded_);
		int vertexCount = DecodeInds();

		bool hasColor = (lastVType_ & GE_VTYPE_COL_MASK) != GE_VTYPE_COL_NONE;
		if (gstate.isModeThrough()) {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && (hasColor || gstate.getMaterialAmbientA() == 255);
		} else {
			gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && ((hasColor && (gstate.materialupdate & 1)) || gstate.getMaterialAmbientA() == 255) && (!gstate.isLightingEnabled() || gstate.getAmbientA() == 255);
		}

		gpuStats.perFrame.numVertsDrawn += vertexCount;
		// From here on an indexed list of triangles, lines or points: no strips, no fans.
		prim = IndexGenerator::GeneralPrim((GEPrimitiveType)drawInds_[0].prim);

		if (useDepthRaster_)
			DepthRasterPredecoded(prim, decoded_, numDecodedVerts_, dec_, vertexCount);

		u16 *inds = decIndex_;
		if (gstate.getShadeMode() == GE_SHADE_FLAT) {
			// The provoking vertex is the first here: the indices are turned round, before lines are expanded.
			IndexBufferProvokingLastToFirst(prim, inds, vertexCount);
		}

		bool textureNeedsApply = false;
		TextureApplyResult textureResult;
		if (gstate_c.IsDirty(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS) && !gstate.isModeClear() && gstate.isTextureMapEnabled()) {
			gstate_c.Clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
			gstate_c.dstSquared = false;
			textureResult = textureCache_->ApplyTexture(true);
			textureNeedsApply = true;
		} else if (gstate.getTextureAddress(0) == (gstate.getFrameBufRawAddress() | 0x04000000)) {
			gstate_c.Dirty(DIRTY_TEXTURE_IMAGE);
		}

		SoftwareTransformResult result{};
		SoftwareTransformParams params{};
		params.decoded = decoded_;
		params.transformed = transformed_;
		params.transformedExpanded = transformedExpanded_;
		// (a clear takes no scissor: only with buffered rendering, as on Vulkan)
		params.allowClear = framebufferManager_->UseBufferedRendering();
		params.allowSeparateAlphaClear = false;
		params.everUsedEqualDepth = everUsedEqualDepth_;
		params.clipInfoFlags = clipInfoFlags_;

		const SoftwareTransformAction action = RunSoftwareTransform(params, prim, dec_->VertexType(), dec_->GetDecVtxFmt(), numDecodedVerts_, VERTEX_BUFFER_MAX, vertexCount, inds, RemainingIndices(inds), &result);
		if (action == SW_DRAW_INDEXED) {
			if (textureNeedsApply) {
				textureCache_->ApplySampler(textureResult, clipInfoFlags_ & ClipInfoFlags::FlatZ, result.pixelMapped);
				ApplyTextureHandles();
				if (gstate_c.dstSquared)
					gstate_c.Dirty(DIRTY_BLEND_STATE);
			}
			if (!ApplyPipeline(prim, false, result.setStencil, result.stencilValue)) {
				ResetAfterSkippedDraw();
				return;
			}
			BindDraw(result.pixelMapped);

			uint64_t vbAddress = 0, ibAddress = 0;
			size_t vbSize = (size_t)result.drawVertexCount * sizeof(TransformedVertex);
			size_t ibSize = sizeof(uint16_t) * result.drawIndexCount;
			void *vertices = pd3d12_push(device_, vbSize, 16, &vbAddress);
			void *indices = pd3d12_push(device_, ibSize, 16, &ibAddress);
			if (vertices && indices) {
				memcpy(vertices, result.drawBuffer, vbSize);
				memcpy(indices, inds, ibSize);
				pd3d12_bind_vertices(device_, vbAddress, vbSize);
				pd3d12_bind_indices(device_, ibAddress, ibSize);
				pd3d12_draw_indexed(device_, result.drawIndexCount, 0, 0);
			}
			if (recordMotion)
				RecordMotion(false, result.drawBuffer, sizeof(TransformedVertex), result.drawVertexCount, inds, result.drawIndexCount);
		} else if (action == SW_CLEAR) {
			bool clearColor = gstate.isClearModeColorMask();
			bool clearAlpha = gstate.isClearModeAlphaMask();  // and stencil
			bool clearDepth = gstate.isClearModeDepthMask();
			Draw::Aspect mask = Draw::Aspect::NO_BIT;
			if (clearColor || clearAlpha) mask |= Draw::Aspect::COLOR_BIT;
			if (clearDepth) mask |= Draw::Aspect::DEPTH_BIT;
			if (clearAlpha) mask |= Draw::Aspect::STENCIL_BIT;
			// Alpha and stencil are one on the PSP: cleared to the same value.
			draw_->Clear(mask, result.color, result.depth, result.color >> 24);
			if (gstate_c.Use(GPU_USE_CLEAR_RAM_HACK) && gstate.isClearModeColorMask() && (gstate.isClearModeAlphaMask() || gstate.FrameBufFormat() == GE_FORMAT_565)) {
				int scissorX1 = gstate.getScissorX1();
				int scissorY1 = gstate.getScissorY1();
				int scissorX2 = gstate.getScissorX2() + 1;
				int scissorY2 = gstate.getScissorY2() + 1;
				framebufferManager_->ApplyClearToMemory(scissorX1, scissorY1, scissorX2, scissorY2, result.color);
			}
		}
	}

	ResetAfterDrawInline();
	framebufferManager_->SetColorUpdated(gstate_c.skipDrawReason);
	gpuCommon_->NotifyFlush();
}

// What the motion vector pass draws this draw with: GPU/Vulkan/DrawEngineVulkan.cpp's
// part, from Direct3D 12's values.
void DrawEngineD3D12::RecordMotion(bool hardware, const void *positions, u32 stride, u32 vertexCount, const u16 *inds, u32 indexCount) {
	const pd3d12_game_key_t &key = pipelineKey_;
	// A draw that writes depth is a surface, blended or not (games leave blending on).
	// Without depth, blended over what is behind it or leaving nothing, it has none.
	if (!key.depth_write && (key.blend_enable || key.write_mask == 0))
		return;
	tu_draw_desc_t desc{};
	desc.topology = key.topology == 5 ? TU_TRIANGLE_STRIP : TU_TRIANGLE_LIST;
	if (!key.depth_test) {
		desc.depth = TU_DEPTH_ALWAYS;
	} else {
		// D3D12_COMPARISON_FUNC
		switch (key.depth_func) {
		case 8: desc.depth = TU_DEPTH_ALWAYS; break;
		case 2:
		case 4: desc.depth = TU_DEPTH_LEQUAL; break;
		case 5:
		case 7: desc.depth = TU_DEPTH_GEQUAL; break;
		// A second pass over what is there, or nothing at all.
		default: return;
		}
	}
	desc.cull = key.cull == 2 ? TU_CULL_FRONT : key.cull == 3 ? TU_CULL_BACK : TU_CULL_NONE;
	desc.clamp = key.depth_clamp;
	desc.positions = positions;
	desc.stride = stride;
	desc.vertex_count = vertexCount;
	desc.has_w = !hardware;
	desc.indices = inds;
	desc.index_count = indexCount;
	if (hardware) {
		ScreenMatrix(desc.to_screen);
	} else {
		desc.to_screen[0] = desc.to_screen[5] = desc.to_screen[10] = desc.to_screen[15] = 1.0f;
		if (!gstate.isModeThrough()) {
			desc.to_screen[12] = -(float)gstate.getOffsetX();
			desc.to_screen[13] = -(float)gstate.getOffsetY();
		}
	}
	desc.offset_x = (float)gstate_c.curRTOffsetX;
	desc.offset_y = (float)gstate_c.curRTOffsetY;
	desc.scale_x = (float)(2.0 / gstate_c.curRTWidth);
	desc.scale_y = (float)(2.0 / gstate_c.curRTHeight);
	for (int i = 0; i < 4; i++) {
		desc.viewport[i] = dynState_.viewport[i];
		desc.scissor[i] = dynState_.scissor[i];
	}
	uint64_t signature = tu_hash_init();
	signature = tu_hash(signature, dec_->VertexType());
	signature = tu_hash(signature, (u32)desc.topology | (hardware ? 0x100 : 0) | (gstate.isModeThrough() ? 0x200 : 0));
	signature = tu_hash(signature, vertexCount);
	signature = tu_hash(signature, indexCount);
	signature = tu_hash(signature, gstate.isTextureMapEnabled() ? gstate.getTextureAddress(0) : 0);
	desc.signature = signature;
	tu_record(&desc);
}

void DrawEngineD3D12::DrawMotionVectors(Draw::Framebuffer *fbo, const tu_frame_t &frame) {
	if (!motionPass_ || !fbo)
		return;
	pd3d12_texture_t *depth = (pd3d12_texture_t *)(uintptr_t)draw_->GetNativeObject(Draw::NativeObject::BACKBUFFER_DEPTH_TEX, fbo);
	pd3d12_motion_draw(device_, motionPass_, depth, &frame);
	// The pass leaves what was bound as it found it; what this keeps of the list is looked at again.
	gstate_c.Dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
	lastPipeline_ = nullptr;
}
