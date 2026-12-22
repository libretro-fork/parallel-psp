// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>

#include "Common/Data/Collections/Hashmaps.h"
#include "GPU/Common/ShaderCommon.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/ShaderUniforms.h"

struct pd3d12;
struct ComputedPipelineState;
enum class ClipInfoFlags;

// A game shader on Direct3D 12: a module of the shader bank, found by the
// Vulkan GLSL its ID generates, and the block of specialization words that
// source set. One container serves every ID of the module; nothing compiles.
struct D3D12GameShader {
	uint32_t bankId = 0;       // D3D12_BANK_VS_ID / D3D12_BANK_PS_ID; a vertex shader's without the mask
	uint64_t specAddress = 0;  // where the device reads its words
	uint8_t linkMask = 0;      // a pixel shader's: the locations it reads
	bool valid = false;
};

class ShaderManagerD3D12 : public ShaderManagerCommon {
public:
	explicit ShaderManagerD3D12(Draw::DrawContext *draw);
	~ShaderManagerD3D12();

	void DeviceLost() override;
	void DeviceRestore(Draw::DrawContext *draw) override;
	void ClearShaders() override;

	void GetShaderIDs(int prim, u32 vertexType, VShaderID *vshader, FShaderID *fshader, const ComputedPipelineState &pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags);
	const D3D12GameShader *GetVertexShaderFromID(VShaderID id);
	const D3D12GameShader *GetFragmentShaderFromID(FShaderID id);

	int GetNumVertexShaders() const { return (int)vsCache_.size(); }
	int GetNumFragmentShaders() const { return (int)fsCache_.size(); }

	std::vector<std::string> DebugGetShaderIDs(DebugShaderType type) override;
	std::string DebugGetShaderString(std::string id, DebugShaderType type, DebugShaderStringType stringType) override;

	// The dirty uniforms, into the blocks below.
	uint64_t UpdateUniforms(bool useBufferedRendering, bool pixelMapped);
	const UB_VS_FS_Base &BaseBlock() const { return *base_; }
	const UB_VS_Lights &LightBlock() const { return *lights_; }

private:
	D3D12GameShader *Lookup(uint32_t stage, const char *what, const std::string &description);
	void Clear();

	pd3d12 *device_;
	ShaderLanguageDesc compat_;
	DenseHashMap<FShaderID, D3D12GameShader *> fsCache_;
	DenseHashMap<VShaderID, D3D12GameShader *> vsCache_;
	char *codeBuffer_;
	UB_VS_FS_Base *base_;
	UB_VS_Lights *lights_;
	FShaderID lastFSID_;
	VShaderID lastVSID_;
	bool warned_ = false;
};
