// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

// The shader manager of GPU/Vulkan/ShaderManagerVulkan.cpp, for the Direct3D 12
// shader bank: the same generators write the same Vulkan GLSL, and the source
// names the bank's module and the values of its specialization constants.

#include <cstring>
#include <utility>
#include <vector>

#include "Common/Log.h"
#include "Common/MemoryUtil.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/GPU/D3D12/psp_d3d12.h"
#include "GPU/GPUState.h"
#include "GPU/D3D12/ShaderManagerD3D12.h"

static constexpr size_t CODE_BUFFER_SIZE = 32768;

ShaderManagerD3D12::ShaderManagerD3D12(Draw::DrawContext *draw)
	: ShaderManagerCommon(draw), compat_(GLSL_VULKAN), fsCache_(16), vsCache_(16) {
	device_ = (pd3d12 *)draw->GetNativeObject(Draw::NativeObject::DEVICE_EX);
	codeBuffer_ = new char[CODE_BUFFER_SIZE];
	base_ = (UB_VS_FS_Base *)AllocateAlignedMemory(sizeof(UB_VS_FS_Base), 16);
	lights_ = (UB_VS_Lights *)AllocateAlignedMemory(sizeof(UB_VS_Lights), 16);
	memset(base_, 0, sizeof(*base_));
	memset(lights_, 0, sizeof(*lights_));
}

ShaderManagerD3D12::~ShaderManagerD3D12() {
	Clear();
	FreeAlignedMemory(base_);
	FreeAlignedMemory(lights_);
	delete[] codeBuffer_;
}

void ShaderManagerD3D12::DeviceLost() {
	Clear();
	draw_ = nullptr;
	device_ = nullptr;
}

void ShaderManagerD3D12::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
	device_ = (pd3d12 *)draw->GetNativeObject(Draw::NativeObject::DEVICE_EX);
}

void ShaderManagerD3D12::Clear() {
	fsCache_.Iterate([](const FShaderID &, D3D12GameShader *shader) { delete shader; });
	vsCache_.Iterate([](const VShaderID &, D3D12GameShader *shader) { delete shader; });
	fsCache_.Clear();
	vsCache_.Clear();
	lastFSID_.set_invalid();
	lastVSID_.set_invalid();
	gstate_c.Dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

void ShaderManagerD3D12::ClearShaders() {
	Clear();
	gstate_c.Dirty(DIRTY_ALL_UNIFORMS | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

uint64_t ShaderManagerD3D12::UpdateUniforms(bool useBufferedRendering, bool pixelMapped) {
	uint64_t dirty = gstate_c.GetDirtyUniforms();
	if (dirty != 0) {
		if (dirty & DIRTY_BASE_UNIFORMS)
			BaseUpdateUniforms(base_, dirty, useBufferedRendering, pixelMapped);
		if (dirty & DIRTY_LIGHT_UNIFORMS)
			LightUpdateUniforms(lights_, dirty);
	}
	gstate_c.CleanUniforms();
	return dirty;
}

// Where the bank reads a specialization constant: see D3D12ShaderBank.h.
static int SpecializationWord(uint32_t id) {
	if (id >= 100 && id < 108)
		return D3D12_BANK_SPEC_UTILITY + (int)(id - 100);
	if (id >= 200 && id < 204)
		return D3D12_BANK_SPEC_VERTEX + (int)(id - 200);
	if (id >= 210 && id < 214)
		return D3D12_BANK_SPEC_VERTEX + (int)(id - 210);
	if (id >= 220 && id < 224)
		return D3D12_BANK_SPEC_PIXEL + (int)(id - 220);
	return -1;
}

// codeBuffer_ holds the source. Always a shader: one the bank has not is kept
// as not valid, so that it is looked for (and reported) once.
D3D12GameShader *ShaderManagerD3D12::Lookup(uint32_t stage, const char *what, const std::string &description) {
	D3D12GameShader *shader = new D3D12GameShader();
	std::vector<std::pair<uint32_t, uint32_t>> specializations;
	size_t index = 0;
	const d3d12_bank_entry_t *entry = nullptr;
	if (LookupBuiltinVulkanShaderIndex(stage, codeBuffer_, &index, specializations))
		entry = d3d12_bank_entry((unsigned)index);
	if (!entry || entry->count == 0) {
		if (!warned_)
			ERROR_LOG(Log::G3D, "D3D12: %s shader %s is not in the shader bank", what, description.c_str());
		warned_ = true;
		return shader;
	}
	uint32_t words[D3D12_BANK_SPEC_WORDS] = {};
	for (const auto &spec : specializations) {
		int word = SpecializationWord(spec.first);
		if (word >= 0)
			words[word] = spec.second;
	}
	shader->specAddress = pd3d12_spec_block(device_, words);
	if (stage == D3D12_BANK_STAGE_VERTEX) {
		shader->bankId = D3D12_BANK_VS_ID(index, 0);
	} else {
		shader->bankId = D3D12_BANK_PS_ID(index);
		shader->linkMask = entry->mask[0];
	}
	shader->valid = true;
	return shader;
}

const D3D12GameShader *ShaderManagerD3D12::GetVertexShaderFromID(VShaderID id) {
	D3D12GameShader *vs = vsCache_.GetOrNull(id);
	if (vs)
		return vs;
	std::string error;
	uint64_t uniformMask = 0;
	uint32_t attributeMask = 0;
	VertexShaderFlags flags{};
	if (GenerateVertexShader(id, codeBuffer_, compat_, draw_->GetBugs(), &attributeMask, &uniformMask, &flags, &error, true)) {
		vs = Lookup(D3D12_BANK_STAGE_VERTEX, "vertex", id.Description());
	} else {
		ERROR_LOG(Log::G3D, "D3D12: vertex shader generation failed: %s", error.c_str());
		vs = new D3D12GameShader();
	}
	vsCache_.Insert(id, vs);
	return vs;
}

const D3D12GameShader *ShaderManagerD3D12::GetFragmentShaderFromID(FShaderID id) {
	D3D12GameShader *fs = fsCache_.GetOrNull(id);
	if (fs)
		return fs;
	std::string error;
	uint64_t uniformMask = 0;
	FragmentShaderFlags flags{};
	if (GenerateFragmentShader(id, codeBuffer_, compat_, draw_->GetBugs(), &uniformMask, &flags, &error, true)) {
		fs = Lookup(D3D12_BANK_STAGE_PIXEL, "fragment", id.Description());
	} else {
		ERROR_LOG(Log::G3D, "D3D12: fragment shader generation failed: %s", error.c_str());
		fs = new D3D12GameShader();
	}
	fsCache_.Insert(id, fs);
	return fs;
}

void ShaderManagerD3D12::GetShaderIDs(int prim, u32 vertexType, VShaderID *vshader, FShaderID *fshader, const ComputedPipelineState &pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags) {
	if (gstate_c.IsDirty(DIRTY_VERTEXSHADER_STATE)) {
		gstate_c.Clean(DIRTY_VERTEXSHADER_STATE);
		ComputeVertexShaderID(&lastVSID_, vertexType, useHWTransform, clipInfoFlags);
	}
	*vshader = lastVSID_;
	if (gstate_c.IsDirty(DIRTY_FRAGMENTSHADER_STATE)) {
		gstate_c.Clean(DIRTY_FRAGMENTSHADER_STATE);
		ComputeFragmentShaderID(&lastFSID_, pipelineState, draw_->GetBugs(), clipInfoFlags);
	}
	*fshader = lastFSID_;
}

std::vector<std::string> ShaderManagerD3D12::DebugGetShaderIDs(DebugShaderType type) {
	std::vector<uint64_t> ids;
	if (type == SHADER_TYPE_VERTEX) {
		vsCache_.Iterate([&](const VShaderID &id, D3D12GameShader *) { ids.push_back(id.ToUint64()); });
	} else if (type == SHADER_TYPE_FRAGMENT) {
		fsCache_.Iterate([&](const FShaderID &id, D3D12GameShader *) { ids.push_back(id.ToUint64()); });
	}
	return ToSortedDebugShaderIdVec(ids);
}

std::string ShaderManagerD3D12::DebugGetShaderString(std::string id, DebugShaderType type, DebugShaderStringType stringType) {
	ShaderID shaderId;
	shaderId.FromString(id);
	if (stringType != SHADER_STRING_SHORT_DESC)
		return "N/A";
	if (type == SHADER_TYPE_VERTEX)
		return VShaderID(shaderId).Description();
	if (type == SHADER_TYPE_FRAGMENT)
		return FShaderID(shaderId).Description();
	return "N/A";
}
