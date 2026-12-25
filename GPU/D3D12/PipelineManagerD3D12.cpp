// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#include <cstddef>

#include "Common/Log.h"
#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "GPU/Common/ShaderCommon.h"
#include "GPU/GPUDefinitions.h"
#include "GPU/D3D12/PipelineManagerD3D12.h"
#include "GPU/D3D12/ShaderManagerD3D12.h"

// DXGI_FORMAT values of the decoded vertex components (VertexDecoderCommon.h's DEC_*).
static const uint8_t decFormats[] = {
	0,   // DEC_NONE
	41,  // DEC_FLOAT_1: R32_FLOAT
	16,  // DEC_FLOAT_2: R32G32_FLOAT
	6,   // DEC_FLOAT_3: R32G32B32_FLOAT
	2,   // DEC_FLOAT_4: R32G32B32A32_FLOAT
	31,  // DEC_S8_3: R8G8B8A8_SNORM
	13,  // DEC_S16_3: R16G16B16A16_SNORM
	28, 28, 28, 28,  // DEC_U8_1 to 4: R8G8B8A8_UNORM
	35, 35,  // DEC_U16_1, 2: R16G16_UNORM
	11, 11,  // DEC_U16_3, 4: R16G16B16A16_UNORM
};

static void Attribute(pd3d12_attribute_t *attr, int fmt, int offset, PspAttributeLocation location) {
	attr->location = (uint8_t)location;
	attr->offset = (uint16_t)offset;
	attr->format = decFormats[fmt];
	attr->pad = 0;
}

// As PipelineManagerVulkan's SetupVertexAttribs: an attribute the format has not
// reads the position, so that every input of the shader has one.
static unsigned DecodedAttributes(pd3d12_attribute_t attrs[], const DecVtxFormat &decFmt) {
	unsigned count = 0;
	if (decFmt.w0fmt != 0)
		Attribute(&attrs[count++], decFmt.w0fmt, decFmt.w0off, PspAttributeLocation::W1);
	if (decFmt.w1fmt != 0)
		Attribute(&attrs[count++], decFmt.w1fmt, decFmt.w1off, PspAttributeLocation::W2);
	if (decFmt.uvfmt != 0)
		Attribute(&attrs[count++], decFmt.uvfmt, decFmt.uvoff, PspAttributeLocation::TEXCOORD);
	if (decFmt.c0fmt != 0)
		Attribute(&attrs[count++], decFmt.c0fmt, decFmt.c0off, PspAttributeLocation::COLOR0);
	if (decFmt.c1fmt != 0)
		Attribute(&attrs[count++], decFmt.c1fmt, decFmt.c1off, PspAttributeLocation::COLOR1);
	if (decFmt.nrmfmt != 0)
		Attribute(&attrs[count++], decFmt.nrmfmt, decFmt.nrmoff, PspAttributeLocation::NORMAL);
	Attribute(&attrs[count++], DecVtxFormat::PosFmt(), decFmt.posoff, PspAttributeLocation::POSITION);
	for (PspAttributeLocation location : { PspAttributeLocation::TEXCOORD, PspAttributeLocation::NORMAL, PspAttributeLocation::COLOR0 }) {
		bool found = false;
		for (unsigned i = 0; i < count; i++)
			found |= attrs[i].location == (uint8_t)location;
		if (!found)
			Attribute(&attrs[count++], DEC_FLOAT_1, decFmt.posoff, location);
	}
	return count;
}

static unsigned TransformedAttributes(pd3d12_attribute_t attrs[], bool color1) {
	unsigned count = 0;
	Attribute(&attrs[count++], DEC_FLOAT_4, offsetof(TransformedVertex, pos), PspAttributeLocation::POSITION);
	Attribute(&attrs[count++], DEC_FLOAT_3, offsetof(TransformedVertex, uv), PspAttributeLocation::TEXCOORD);
	Attribute(&attrs[count++], DEC_U8_4, offsetof(TransformedVertex, color0_32), PspAttributeLocation::COLOR0);
	if (color1)
		Attribute(&attrs[count++], DEC_U8_4, offsetof(TransformedVertex, color1_32), PspAttributeLocation::COLOR1);
	Attribute(&attrs[count++], DEC_FLOAT_1, offsetof(TransformedVertex, fog), PspAttributeLocation::NORMAL);
	return count;
}

static bool UsesBlendConstant(uint8_t factor) {
	return factor == 14 || factor == 15;  // D3D12_BLEND_BLEND_FACTOR, D3D12_BLEND_INV_BLEND_FACTOR
}

PipelineManagerD3D12::PipelineManagerD3D12(pd3d12_t *device) : device_(device), pipelines_(256) {}

PipelineManagerD3D12::~PipelineManagerD3D12() {
	Clear();
}

void PipelineManagerD3D12::Clear() {
	pipelines_.Iterate([this](const D3D12PipelineKey &, D3D12GamePipeline *pipeline) {
		if (pipeline) {
			if (device_)
				pd3d12_pipeline_release(device_, pipeline->pipeline);
			delete pipeline;
		}
	});
	pipelines_.Clear();
}

void PipelineManagerD3D12::DeviceLost() {
	Clear();
	device_ = nullptr;
}

D3D12GamePipeline *PipelineManagerD3D12::GetOrCreatePipeline(pd3d12_layout_t *layout, const pd3d12_game_key_t &rasterKey, const DecVtxFormat *decFmt,
	const D3D12GameShader *vs, const D3D12GameShader *fs, bool useHwTransform, bool color1) {
	if (!vs->valid || !fs->valid)
		return nullptr;
	D3D12PipelineKey key;
	memset(&key, 0, sizeof(key));
	key.raster = rasterKey;
	key.vsId = D3D12_BANK_VS_ID(D3D12_BANK_ID_INDEX(vs->bankId), fs->linkMask);
	key.psId = fs->bankId;
	key.vtxFmtId = useHwTransform ? decFmt->id : 0;
	key.flags = (useHwTransform ? 1 : 0) | (!useHwTransform && color1 ? 2 : 0);

	D3D12GamePipeline *pipeline;
	if (pipelines_.Get(key, &pipeline))
		return pipeline;

	// A key not seen in this run. Its pipeline state is the device core's: made
	// at load when an earlier run saw it, here when this is the first time.
	pd3d12_attribute_t attrs[PD3D12_KEY_ATTRIBUTES];
	unsigned count = useHwTransform ? DecodedAttributes(attrs, *decFmt) : TransformedAttributes(attrs, color1);
	unsigned stride = useHwTransform ? decFmt->stride : (unsigned)sizeof(TransformedVertex);
	pd3d12_pipeline_t *state = pd3d12_game_pipeline(device_, layout, &rasterKey, key.vsId, key.psId, attrs, count, stride);
	if (!state) {
		ERROR_LOG(Log::G3D, PD3D12_NAME ": no pipeline for bank modules %u and %u", D3D12_BANK_ID_INDEX(key.vsId), D3D12_BANK_ID_INDEX(key.psId));
		// (kept, so that it is tried and reported once)
		pipelines_.Insert(key, nullptr);
		return nullptr;
	}
	pipeline = new D3D12GamePipeline();
	pipeline->pipeline = state;
	pipeline->usesBlendConstant = rasterKey.blend_enable && (UsesBlendConstant(rasterKey.blend_src) || UsesBlendConstant(rasterKey.blend_dst)
		|| UsesBlendConstant(rasterKey.blend_src_alpha) || UsesBlendConstant(rasterKey.blend_dst_alpha));
	pipelines_.Insert(key, pipeline);
	return pipeline;
}
