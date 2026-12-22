// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#include <cstdio>

#include "Common/Log.h"
#include "Common/File/FileUtil.h"
#include "Common/StringUtils.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/D3D12/psp_d3d12.h"

#include "Core/Config.h"
#include "Core/System.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/HW/MediaEngine.h"
#include "Core/HW/VideoMemory.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Common/Data/Text/StringWriter.h"

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/D3D12/GPU_D3D12.h"
#include "GPU/D3D12/ShaderManagerD3D12.h"
#include "GPU/D3D12/PipelineManagerD3D12.h"
#include "GPU/D3D12/FramebufferManagerD3D12.h"
#include "GPU/D3D12/TextureCacheD3D12.h"

GPU_D3D12::GPU_D3D12(GraphicsContext *gfxCtx, Draw::DrawContext *draw)
	: GPUCommonHW(gfxCtx, draw), drawEngine_(draw) {
	gstate_c.SetUseFlags(CheckGPUFeatures());

	pd3d12_t *device = (pd3d12_t *)draw->GetNativeObject(Draw::NativeObject::DEVICE_EX);
	shaderManagerD3D12_ = new ShaderManagerD3D12(draw);
	pipelineManager_ = new PipelineManagerD3D12(device);
	framebufferManagerD3D12_ = new FramebufferManagerD3D12(draw);
	framebufferManager_ = framebufferManagerD3D12_;
	drawEngineCommon_ = &drawEngine_;
	textureCacheD3D12_ = new TextureCacheD3D12(draw, framebufferManager_->GetDraw2D());
	textureCache_ = textureCacheD3D12_;
	shaderManager_ = shaderManagerD3D12_;

	drawEngine_.SetGPUCommon(this);
	drawEngine_.SetTextureCache(textureCacheD3D12_);
	drawEngine_.SetFramebufferManager(framebufferManagerD3D12_);
	drawEngine_.SetShaderManager(shaderManagerD3D12_);
	drawEngine_.SetPipelineManager(pipelineManager_);
	drawEngine_.Init();
	framebufferManagerD3D12_->SetTextureCache(textureCacheD3D12_);
	framebufferManagerD3D12_->SetDrawEngine(&drawEngine_);
	framebufferManagerD3D12_->SetShaderManager(shaderManagerD3D12_);
	framebufferManagerD3D12_->Init(msaaLevel_);
	textureCacheD3D12_->SetFramebufferManager(framebufferManagerD3D12_);
	textureCacheD3D12_->SetShaderManager(shaderManagerD3D12_);
	textureCacheD3D12_->SetDrawEngine(&drawEngine_);

	if ((int *)&gstate.transferstart - (int *)&gstate != 0xEA) {
		ERROR_LOG(Log::G3D, "gstate has drifted out of sync!");
	}

	UpdateCmdInfo();
	textureCache_->NotifyConfigChanged();

	// The root signature of the draws: needed for the pipeline states of the cache.
	drawEngine_.InitDeviceObjects();

	std::string discID = g_paramSFO.GetDiscID();
	if (discID.size()) {
		File::CreateFullPath(GetSysDirectory(DIRECTORY_APP_CACHE));
		shaderCachePath_ = GetSysDirectory(DIRECTORY_APP_CACHE) / (discID + ".d3d12cache");
		LoadCache(shaderCachePath_);
	}
}

GPU_D3D12::~GPU_D3D12() {
	SaveCache(shaderCachePath_);
	delete pipelineManager_;
	pipelineManager_ = nullptr;
	drawEngine_.DeviceLost();
	shaderManager_->ClearShaders();
}

void GPU_D3D12::LoadCache(const Path &filename) {
	if (!g_Config.bShaderCache || !draw_)
		return;
	FILE *f = File::OpenCFile(filename, "rb");
	if (!f)
		return;
	pd3d12_t *device = (pd3d12_t *)draw_->GetNativeObject(Draw::NativeObject::DEVICE_EX);
	// In the order of D3D12ShaderBank.h's layout names.
	pd3d12_layout_t *layouts[2] = {
		(pd3d12_layout_t *)draw_->GetNativeObject(Draw::NativeObject::THIN3D_PIPELINE_LAYOUT),
		drawEngine_.GetLayout(),
	};
	int made = pd3d12_game_cache_load(device, f, layouts, 2);
	fclose(f);
	if (made < 0) {
		WARN_LOG(Log::G3D, "D3D12: the pipeline cache is of another build: starting a new one");
		File::Delete(filename);
	} else {
		NOTICE_LOG(Log::G3D, "D3D12: %d pipeline states made from the cache", made);
	}
}

void GPU_D3D12::SaveCache(const Path &filename) {
	if (!g_Config.bShaderCache || !draw_ || !filename.Valid())
		return;
	FILE *f = File::OpenCFile(filename, "wb");
	if (!f)
		return;
	pd3d12_t *device = (pd3d12_t *)draw_->GetNativeObject(Draw::NativeObject::DEVICE_EX);
	if (!pd3d12_game_cache_save(device, f))
		ERROR_LOG(Log::G3D, "D3D12: the pipeline cache could not be written");
	fclose(f);
}

u32 GPU_D3D12::CheckGPUFeatures() const {
	uint32_t features = GPUCommonHW::CheckGPUFeatures();
	uint32_t fmt4444 = draw_->GetDataFormatSupport(Draw::DataFormat::A4R4G4B4_UNORM_PACK16);
	uint32_t fmt1555 = draw_->GetDataFormatSupport(Draw::DataFormat::A1R5G5B5_UNORM_PACK16);
	uint32_t fmt565 = draw_->GetDataFormatSupport(Draw::DataFormat::R5G6B5_UNORM_PACK16);
	if ((fmt4444 & Draw::FMT_TEXTURE) && (fmt565 & Draw::FMT_TEXTURE) && (fmt1555 & Draw::FMT_TEXTURE))
		features |= GPU_USE_16BIT_FORMATS;
	return CheckGPUFeaturesLate(features);
}

void GPU_D3D12::BeginHostFrame(const DisplayLayoutConfig &config) {
	GPUCommonHW::BeginHostFrame(config);

	drawEngine_.BeginFrame();
	textureCache_->StartFrame();
	framebufferManager_->BeginFrame(config);

	gstate_c.Dirty(DIRTY_ALL);

	if (gstate_c.useFlagsChanged) {
		WARN_LOG(Log::G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		pipelineManager_->Clear();
		shaderManager_->ClearShaders();
		framebufferManager_->ClearAllDepthBuffers();
		drawEngine_.DirtyPipeline();
		gstate_c.useFlagsChanged = false;
	}
}

void GPU_D3D12::EndHostFrame() {
	drawEngine_.EndFrame();
	GPUCommonHW::EndHostFrame();
}

void GPU_D3D12::FinishDeferred() {
	drawEngine_.FinishDeferred();
}

void GPU_D3D12::DeviceLost() {
	ResolveAllVideoMemory();
	ClearTiledVideoSurfaces();
	MediaEngine::ReleaseGpuFrames();
	if (shaderCachePath_.Valid())
		SaveCache(shaderCachePath_);
	pipelineManager_->DeviceLost();
	GPUCommonHW::DeviceLost();
}

void GPU_D3D12::DeviceRestore(Draw::DrawContext *draw) {
	GPUCommonHW::DeviceRestore(draw);
	pipelineManager_->DeviceRestore((pd3d12_t *)draw->GetNativeObject(Draw::NativeObject::DEVICE_EX));
	if (shaderCachePath_.Valid())
		LoadCache(shaderCachePath_);
}

void GPU_D3D12::GetStats(StringWriter &w) {
	FormatGPUStatsCommon(w);
	w.F("Vertex, Fragment, Pipelines loaded: %d, %d, %d\n",
		shaderManagerD3D12_->GetNumVertexShaders(),
		shaderManagerD3D12_->GetNumFragmentShaders(),
		pipelineManager_->GetNumPipelines());
}

std::vector<std::string> GPU_D3D12::DebugGetShaderIDs(DebugShaderType type) {
	return shaderManagerD3D12_->DebugGetShaderIDs(type);
}

std::string GPU_D3D12::DebugGetShaderString(std::string id, DebugShaderType type, DebugShaderStringType stringType) {
	return shaderManagerD3D12_->DebugGetShaderString(id, type, stringType);
}
