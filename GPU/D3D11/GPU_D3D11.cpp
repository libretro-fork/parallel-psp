// Copyright (c) 2017- PPSSPP Project.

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

#include <string>

#include "Common/Log.h"

#include "GPU/GPUState.h"

#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/D3D11/ShaderManagerD3D11.h"
#include "GPU/D3D11/GPU_D3D11.h"
#include "GPU/D3D11/DrawEngineD3D11.h"
#include "GPU/D3D11/TextureCacheD3D11.h"
#include "GPU/D3D11/D3D11Util.h"

GPU_D3D11::GPU_D3D11(DrawContext *draw)
	: GPUClass(GPUOps<GPU_D3D11>::Table(), draw), drawEngine_(draw,
	(ID3D11Device *)draw_native(draw, DRAW_NATIVE_DEVICE),
	(ID3D11DeviceContext *)draw_native(draw, DRAW_NATIVE_CONTEXT)) {
	device_ = (ID3D11Device *)draw_native(draw, DRAW_NATIVE_DEVICE);
	context_ = (ID3D11DeviceContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);
	D3D_FEATURE_LEVEL featureLevel = (D3D_FEATURE_LEVEL)draw_native(draw, DRAW_NATIVE_FEATURE_LEVEL);

	shaderManagerD3D11_ = new ShaderManagerD3D11(draw, device_, context_, featureLevel);
	framebuffers = &framebufferManager;
	fbm_init(framebuffers, draw);
	textureCacheD3D11_ = new TextureCacheD3D11(draw, &framebuffers->draw2D);
	textureCache = textureCacheD3D11_;
	drawEngine = &drawEngine_;
	shaderManager_ = shaderManagerD3D11_;
	drawEngine_.SetShaderManager(shaderManagerD3D11_);
	drawEngine_.SetTextureCache(textureCacheD3D11_);
	drawEngine_.SetFramebufferManager(framebuffers);
	draw_engine_config_changed(&drawEngine_);
	framebuffers->textureCache = textureCacheD3D11_;
	framebuffers->drawEngine = &drawEngine_;
	fbm_start(framebuffers, msaaLevel);
	textureCacheD3D11_->framebuffers = framebuffers;

	// Sanity check gstate
	if ((int *)&gstate.transferstart - (int *)&gstate != 0xEA) {
		ERROR_LOG(Log::G3D, "gstate has drifted out of sync!");
	}

	// No need to flush before the tex scale/offset commands if we are baking
	// the tex scale/offset into the vertices anyway.
	gpu_hw_update_commands();
	gstate_c_set_use_flags(CheckGPUFeatures());

	// Some of our defaults are different from hw defaults, let's assert them.
	// We restore each frame anyway, but here is convenient for tests.
	texture_cache_config_changed(textureCache);
}

GPU_D3D11::~GPU_D3D11() {}

void GPU_D3D11::DeviceLost() {
	draw_invalidate(draw);
	// Simply drop all caches and textures.
	// FBOs appear to survive? Or no?
	shaderManager_->ClearShaders();
	drawEngine_.ClearInputLayoutMap();

	GPUClass::DeviceLost();
}

void GPU_D3D11::DeviceRestore(DrawContext *draw) {
	// The restored context can be a new device, so don't keep the old pointers.
	device_ = (ID3D11Device *)draw_native(draw, DRAW_NATIVE_DEVICE);
	context_ = (ID3D11DeviceContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);
	GPUClass::DeviceRestore(draw);
}

void GPU_D3D11::BeginHostFrame() {
	gpu_hw_begin_frame(this);

	texture_cache_start_frame(textureCache);
	drawEngine_.BeginFrame();

	fbm_begin_frame(framebuffers);

	if (gstate_c.useFlagsChanged) {
		// TODO: It'd be better to recompile them in the background, probably?
		// This most likely means that saw equal depth changed.
		WARN_LOG(Log::G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		shaderManager_->ClearShaders();
		fbm_clear_all_depth(framebuffers);
		drawEngine_.ClearInputLayoutMap();
		gstate_c.useFlagsChanged = false;
	}
}

void GPU_D3D11::FinishDeferred() {
	// This finishes reading any vertex data that is pending.
	drawEngine_.FinishDeferred();
}

gpu_common_t *gpu_d3d11_create(DrawContext *draw) {
	return new GPU_D3D11(draw);
}
