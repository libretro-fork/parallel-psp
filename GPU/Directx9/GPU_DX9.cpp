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

#include <string>

#include "Common/Serialize/Serializer.h"
#include "Common/System/OSD.h"
#include "Core/Config.h"

#include "Common/GPU/D3D9/D3D9StateCache.h"

#include "GPU/GPUState.h"

#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Directx9/ShaderManagerDX9.h"
#include "GPU/Directx9/GPU_DX9.h"
#include "GPU/Directx9/DrawEngineDX9.h"
#include "GPU/Directx9/TextureCacheDX9.h"

GPU_DX9::GPU_DX9(DrawContext *draw)
	: GPUClass(GPUOps<GPU_DX9>::Table(), draw),
	  drawEngine_(draw) {
	device_ = (LPDIRECT3DDEVICE9)draw_native(draw, DRAW_NATIVE_DEVICE);
	deviceEx_ = (LPDIRECT3DDEVICE9EX)draw_native(draw, DRAW_NATIVE_DEVICE_EX);

	shaderManagerDX9_ = new ShaderManagerDX9(draw, device_);
	framebuffers = &framebufferManager;
	fbm_init(framebuffers, draw);
	textureCacheDX9_ = new TextureCacheDX9(draw, &framebuffers->draw2D);
	textureCache = textureCacheDX9_;
	drawEngine = &drawEngine_;
	shaderManager_ = shaderManagerDX9_;

	drawEngine_.SetShaderManager(shaderManagerDX9_);
	drawEngine_.SetTextureCache(textureCacheDX9_);
	drawEngine_.SetFramebufferManager(framebuffers);
	draw_engine_config_changed(&drawEngine_);
	framebuffers->textureCache = textureCacheDX9_;
	framebuffers->drawEngine = &drawEngine_;
	fbm_start(framebuffers, msaaLevel);
	textureCacheDX9_->framebuffers = framebuffers;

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

void GPU_DX9::FinishInit() {
	textureCacheDX9_->InitDeviceObjects();
	dxstate.Restore();
}

u32 GPU_DX9::CheckGPUFeatures() const {
	u32 features = gpu_hw_features(draw);
	features |= GPU_USE_16BIT_FORMATS;
	features |= GPU_USE_SAMPLER_LOD_CONTROL;

	// Accurate depth is required because the Direct3D API does not support inverse Z.
	// So we cannot incorrectly use the viewport transform as the depth range on Direct3D.

	return gpu_hw_features_late(draw, features);
}

void GPU_DX9::DeviceLost() {
	GPUClass::DeviceLost();
}

void GPU_DX9::DeviceRestore(DrawContext *draw) {
	device_ = (LPDIRECT3DDEVICE9)draw_native(draw, DRAW_NATIVE_DEVICE);
	deviceEx_ = (LPDIRECT3DDEVICE9EX)draw_native(draw, DRAW_NATIVE_DEVICE_EX);
	GPUClass::DeviceRestore(draw);
}

void GPU_DX9::Reapply() {
	dxstate.Restore();
}

void GPU_DX9::BeginHostFrame() {
	gpu_hw_begin_frame(this);

	texture_cache_start_frame(textureCache);
	drawEngine_.BeginFrame();

	shaderManagerDX9_->DirtyLastShader();

	fbm_begin_frame(framebuffers);

	if (gstate_c.useFlagsChanged) {
		// TODO: It'd be better to recompile them in the background, probably?
		// This most likely means that saw equal depth changed.
		WARN_LOG(Log::G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		shaderManager_->ClearShaders();
		fbm_clear_all_depth(framebuffers);
		gstate_c.useFlagsChanged = false;
	}
}

void GPU_DX9::FinishDeferred() {
	// This finishes reading any vertex data that is pending.
	drawEngine_.FinishDeferred();
}

gpu_common_t *gpu_d3d9_create(DrawContext *draw) {
	return new GPU_DX9(draw);
}
