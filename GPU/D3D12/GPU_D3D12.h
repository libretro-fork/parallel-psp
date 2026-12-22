// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <vector>

#include "Common/File/Path.h"
#include "GPU/GPUCommonHW.h"
#include "GPU/D3D12/DrawEngineD3D12.h"

class FramebufferManagerD3D12;
class ShaderManagerD3D12;
class PipelineManagerD3D12;
class TextureCacheD3D12;

// The PSP's GPU on Direct3D 12: GPU/Vulkan/GPU_Vulkan.cpp's part. Draws go
// through the device core of Common/GPU/D3D12/psp_d3d12.h; framebuffers, the
// 2D passes and presentation through thin3d on the same core.
class GPU_D3D12 : public GPUCommonHW {
public:
	GPU_D3D12(GraphicsContext *gfxCtx, Draw::DrawContext *draw);
	~GPU_D3D12();

	u32 CheckGPUFeatures() const override;
	void BeginHostFrame(const DisplayLayoutConfig &config) override;
	void EndHostFrame() override;
	void GetStats(StringWriter &w) override;
	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;
	std::vector<std::string> DebugGetShaderIDs(DebugShaderType shader) override;
	std::string DebugGetShaderString(std::string id, DebugShaderType shader, DebugShaderStringType stringType) override;

protected:
	void FinishDeferred() override;

private:
	// The pipeline states an earlier run of the game drew with, made before this one draws.
	void LoadCache(const Path &filename);
	void SaveCache(const Path &filename);

	FramebufferManagerD3D12 *framebufferManagerD3D12_;
	TextureCacheD3D12 *textureCacheD3D12_;
	DrawEngineD3D12 drawEngine_;
	ShaderManagerD3D12 *shaderManagerD3D12_;
	PipelineManagerD3D12 *pipelineManager_;
	Path shaderCachePath_;
};
