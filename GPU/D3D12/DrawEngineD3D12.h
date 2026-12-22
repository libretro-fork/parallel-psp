// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "Common/GPU/thin3d.h"
#include "GPU/GPUState.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/D3D12/psp_d3d12_game.h"

class ShaderManagerD3D12;
class PipelineManagerD3D12;
class TextureCacheD3D12;
class FramebufferManagerD3D12;
struct D3D12GamePipeline;

// What a pipeline state does not fix: set on the command list with a draw.
struct D3D12DynamicState {
	float viewport[4];
	int scissor[4];
	bool useBlendColor;
	uint32_t blendColor;
	bool useStencil;
	uint8_t stencilRef;
};

// Transform, lighting and drawing on Direct3D 12: GPU/Vulkan/DrawEngineVulkan.cpp's
// part. Vertices, indices and uniform blocks go into the upload memory of the
// device core's command list, and the draws straight onto that list.
class DrawEngineD3D12 : public DrawEngineCommon {
public:
	explicit DrawEngineD3D12(Draw::DrawContext *draw);
	~DrawEngineD3D12();

	void InitDeviceObjects();

	void SetShaderManager(ShaderManagerD3D12 *shaderManager) { shaderManager_ = shaderManager; }
	void SetPipelineManager(PipelineManagerD3D12 *pipelineManager) { pipelineManager_ = pipelineManager; }
	void SetTextureCache(TextureCacheD3D12 *textureCache) { textureCache_ = textureCache; }
	void SetFramebufferManager(FramebufferManagerD3D12 *fbManager) { framebufferManager_ = fbManager; }

	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;

	void Flush() override;
	void FinishDeferred() { Flush(); }

	void BeginFrame() override;
	void EndFrame();
	void DirtyAllUBOs();
	void DirtyPipeline() { lastPipeline_ = nullptr; }

	// The temporal upscaler's motion vectors (GPU/D3D12/psp_d3d12_motion.h).
	void DrawMotionVectors(Draw::Framebuffer *fbo, const struct tu_frame &frame) override;
	void RecordMotion(bool hardware, const void *positions, u32 stride, u32 vertexCount, const u16 *inds, u32 indexCount);

	pd3d12_layout_t *GetLayout() const { return layout_; }

	void SetDepalTexture(pd3d12_texture_t *depal, bool smooth) {
		if (boundDepal_ != depal) {
			boundDepal_ = depal;
			boundDepalSmoothed_ = smooth;
			gstate_c.Dirty(DIRTY_FRAGMENTSHADER_STATE);
		}
	}

private:
	void Invalidate(InvalidationCallbackFlags flags);
	void DestroyDeviceObjects();
	void ConvertStateToKey(int prim);
	void BindShaderBlendTex();
	void ApplyDrawStateLate(bool applyStencilRef, uint8_t stencilRef, bool useBlendConstant);
	// The pipeline of the state and the shaders; false when the draw has to be skipped.
	bool ApplyPipeline(GEPrimitiveType prim, bool useHWTransform, bool setStencil, uint8_t stencilValue);
	// Uniform blocks that changed, and everything a draw reads, onto the list.
	void BindDraw(bool pixelMapped);
	void ApplyTextureHandles();
	NO_INLINE void ResetAfterSkippedDraw();

	Draw::DrawContext *draw_;
	pd3d12_t *device_ = nullptr;
	pd3d12_layout_t *layout_ = nullptr;
	struct pd3d12_motion *motionPass_ = nullptr;

	ShaderManagerD3D12 *shaderManager_ = nullptr;
	PipelineManagerD3D12 *pipelineManager_ = nullptr;
	TextureCacheD3D12 *textureCache_ = nullptr;
	FramebufferManagerD3D12 *framebufferManager_ = nullptr;

	D3D12GamePipeline *lastPipeline_ = nullptr;
	GEPrimitiveType lastPrim_ = GE_PRIM_INVALID;
	uint64_t vsSpec_ = 0;
	uint64_t fsSpec_ = 0;

	pd3d12_texture_t *texture_ = nullptr;
	unsigned sampler_ = 0;
	pd3d12_texture_t *boundSecondary_ = nullptr;
	pd3d12_texture_t *boundDepal_ = nullptr;
	bool boundDepalSmoothed_ = false;
	unsigned samplerNearest_ = 0;
	unsigned samplerLinear_ = 0;

	// The uniform blocks in the list's upload memory: pushed again when they
	// change and with every new list.
	uint64_t dirtyUniforms_ = 0;
	uint64_t baseAddress_ = 0;
	uint64_t lightAddress_ = 0;
	unsigned uboSerial_ = 0;

	pd3d12_game_key_t pipelineKey_{};
	D3D12DynamicState dynState_{};
	FBOTexState fboTexBindState_ = FBO_TEX_NONE;
	bool warnedPush_ = false;
};
