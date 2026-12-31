// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>

#include "Common/Log.h"
#include "Common/File/HostFile.h"
#include "Common/StringUtils.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/D3D12/psp_d3d12.h"

#include "Core/Config.h"
#include "Core/System.h"
#include "Core/PSPLoaders.h"
#include "Core/HW/MediaEngine.h"
#include "Core/HW/VideoMemory.h"
#include "Core/HW/TiledVideoSurface.h"

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/D3D12/GPU_D3D12.h"
#include "GPU/D3D12/ShaderManagerD3D12.h"
#include "GPU/D3D12/PipelineManagerD3D12.h"
#include "GPU/D3D12/TextureCacheD3D12.h"

GPU_D3D12::GPU_D3D12(DrawContext *draw)
	: GPUClass(GPUOps<GPU_D3D12>::Table(), draw), drawEngine_(draw) {
	gstate_c_set_use_flags(CheckGPUFeatures());

	pd3d12_t *device = (pd3d12_t *)draw_native(draw, DRAW_NATIVE_DEVICE_EX);
	shaderManagerD3D12_ = new ShaderManagerD3D12(draw);
	pipelineManager_ = new PipelineManagerD3D12(device);
	framebuffers = &framebufferManager;
	fbm_init(framebuffers, draw);
	drawEngine = &drawEngine_;
	textureCacheD3D12_ = new TextureCacheD3D12(draw, &framebuffers->draw2D);
	textureCache = textureCacheD3D12_;
	shaderManager_ = shaderManagerD3D12_;

	drawEngine_.SetTextureCache(textureCacheD3D12_);
	drawEngine_.SetFramebufferManager(framebuffers);
	drawEngine_.SetShaderManager(shaderManagerD3D12_);
	drawEngine_.SetPipelineManager(pipelineManager_);
	draw_engine_config_changed(&drawEngine_);
	framebuffers->textureCache = textureCacheD3D12_;
	framebuffers->drawEngine = &drawEngine_;
	fbm_start(framebuffers, msaaLevel);
	textureCacheD3D12_->framebuffers = framebuffers;
	textureCacheD3D12_->SetDrawEngine(&drawEngine_);

	if ((int *)&gstate.transferstart - (int *)&gstate != 0xEA) {
		ERROR_LOG(Log::G3D, "gstate has drifted out of sync!");
	}

	gpu_hw_update_commands();
	texture_cache_config_changed(textureCache);

	// The root signature of the draws: needed for the pipeline states of the cache.
	drawEngine_.InitDeviceObjects();

	// (deko3d has no pipeline states to make again)
#ifndef HAVE_DEKO3D
	char path[4096];
	if (gpu_hw_shader_cache_path(path, sizeof(path), "d3d12cache"))
		shaderCachePath_ = path;
	if (!shaderCachePath_.empty())
		LoadCache(shaderCachePath_);
#endif
}

GPU_D3D12::~GPU_D3D12() {
	SaveCache(shaderCachePath_);
	delete pipelineManager_;
	pipelineManager_ = nullptr;
	drawEngine_.DeviceLost();
	shaderManager_->ClearShaders();
}

void GPU_D3D12::LoadCache(const std::string &filename) {
	if (!draw)
		return;
	FILE *f = fopen(filename.c_str(), "rb");
	if (!f)
		return;
	pd3d12_t *device = (pd3d12_t *)draw_native(draw, DRAW_NATIVE_DEVICE_EX);
	// In the order of D3D12ShaderBank.h's layout names.
	pd3d12_layout_t *layouts[2] = {
		(pd3d12_layout_t *)draw_native(draw, DRAW_NATIVE_THIN3D_PIPELINE_LAYOUT),
		drawEngine_.GetLayout(),
	};
	int made = pd3d12_game_cache_load(device, f, layouts, 2);
	fclose(f);
	if (made < 0) {
		WARN_LOG(Log::G3D, PD3D12_NAME ": the pipeline cache is of another build: starting a new one");
		host_delete_file(filename.c_str());
	} else {
		NOTICE_LOG(Log::G3D, PD3D12_NAME ": %d pipeline states made from the cache", made);
	}
}

void GPU_D3D12::SaveCache(const std::string &filename) {
	if (!draw || filename.empty())
		return;
	FILE *f = fopen(filename.c_str(), "wb");
	if (!f)
		return;
	pd3d12_t *device = (pd3d12_t *)draw_native(draw, DRAW_NATIVE_DEVICE_EX);
	if (!pd3d12_game_cache_save(device, f))
		ERROR_LOG(Log::G3D, PD3D12_NAME ": the pipeline cache could not be written");
	fclose(f);
}

u32 GPU_D3D12::CheckGPUFeatures() const {
	uint32_t features = gpu_hw_features(draw);
	uint32_t fmt4444 = draw_format_support(draw, DATA_FORMAT_A4R4G4B4_UNORM_PACK16);
	uint32_t fmt1555 = draw_format_support(draw, DATA_FORMAT_A1R5G5B5_UNORM_PACK16);
	uint32_t fmt565 = draw_format_support(draw, DATA_FORMAT_R5G6B5_UNORM_PACK16);
	if ((fmt4444 & FMT_TEXTURE) && (fmt565 & FMT_TEXTURE) && (fmt1555 & FMT_TEXTURE))
		features |= GPU_USE_16BIT_FORMATS;
	return gpu_hw_features_late(draw, features);
}

void GPU_D3D12::BeginHostFrame() {
	gpu_hw_begin_frame(this);

	drawEngine_.BeginFrame();
	texture_cache_start_frame(textureCache);
	fbm_begin_frame(framebuffers);

	gstate_c_dirty(DIRTY_ALL);

	if (gstate_c.useFlagsChanged) {
		WARN_LOG(Log::G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		pipelineManager_->Clear();
		shaderManager_->ClearShaders();
		fbm_clear_all_depth(framebuffers);
		drawEngine_.DirtyPipeline();
		gstate_c.useFlagsChanged = false;
	}
}

void GPU_D3D12::EndHostFrame() {
	drawEngine_.EndFrame();
	GPUClass::EndHostFrame();
}

void GPU_D3D12::FinishDeferred() {
	drawEngine_.FinishDeferred();
}

void GPU_D3D12::DeviceLost() {
	ResolveAllVideoMemory();
	tiled_video_clear();
	media_engines_release_gpu();
	if (!shaderCachePath_.empty())
		SaveCache(shaderCachePath_);
	pipelineManager_->DeviceLost();
	GPUClass::DeviceLost();
}

void GPU_D3D12::DeviceRestore(DrawContext *draw) {
	GPUClass::DeviceRestore(draw);
	pipelineManager_->DeviceRestore((pd3d12_t *)draw_native(draw, DRAW_NATIVE_DEVICE_EX));
	if (!shaderCachePath_.empty())
		LoadCache(shaderCachePath_);
}

gpu_common_t *gpu_d3d12_create(DrawContext *draw) {
	return new GPU_D3D12(draw);
}
