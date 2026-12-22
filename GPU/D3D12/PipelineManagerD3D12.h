// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>
#include <cstring>

#include "Common/Data/Collections/Hashmaps.h"
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/D3D12/psp_d3d12_game.h"

struct D3D12GameShader;

// What a game pipeline is made of. The shaders are the bank's modules, not
// their IDs: every ID of a module draws with the same pipeline state.
struct D3D12PipelineKey {
	pd3d12_game_key_t raster;
	uint32_t vsId;
	uint32_t psId;
	uint32_t vtxFmtId;  // the decoded format; 0 for transformed vertices
	uint32_t flags;     // bit 0: hardware transform, bit 1: transformed vertices with a second colour
};

struct D3D12GamePipeline {
	pd3d12_pipeline_t *pipeline;
	bool usesBlendConstant;
};

// The pipelines of the draws: GPU/Vulkan/PipelineManagerVulkan.cpp's part. The
// pipeline states themselves are the device core's, kept by what they are made
// of and made again at load from the file of their keys.
class PipelineManagerD3D12 {
public:
	explicit PipelineManagerD3D12(pd3d12_t *device);
	~PipelineManagerD3D12();

	D3D12GamePipeline *GetOrCreatePipeline(pd3d12_layout_t *layout, const pd3d12_game_key_t &rasterKey, const DecVtxFormat *decFmt,
		const D3D12GameShader *vs, const D3D12GameShader *fs, bool useHwTransform, bool color1);
	int GetNumPipelines() const { return (int)pipelines_.size(); }
	void Clear();
	void DeviceLost();
	void DeviceRestore(pd3d12_t *device) { device_ = device; }

private:
	pd3d12_t *device_;
	DenseHashMap<D3D12PipelineKey, D3D12GamePipeline *> pipelines_;
};
