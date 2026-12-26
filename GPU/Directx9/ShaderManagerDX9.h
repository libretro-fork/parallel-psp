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

#pragma once

#include <map>
#include <cstdint>
#include <d3d9.h>
#include <wrl/client.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/D3D9/D3D9ShaderCode.h"
#include "GPU/Common/ShaderCommon.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/ShaderId.h"

// What an ID asks of Common/GPU/D3D9/D3D9ShaderCode.c. (The rest of a description is of the device and of
// the game's settings.)
void DescribeVertexShaderDX9(const VShaderID &id, d3d9sc_vertex_desc_t *desc);
void DescribeFragmentShaderDX9(const FShaderID &id, d3d9sc_pixel_desc_t *desc);

struct PSShader {
	Microsoft::WRL::ComPtr<IDirect3DPixelShader9> shader;
};

struct VSShader {
	Microsoft::WRL::ComPtr<IDirect3DVertexShader9> shader;
};

class ShaderManagerDX9 : public ShaderManagerCommon {
public:
	ShaderManagerDX9(Draw::DrawContext *draw, LPDIRECT3DDEVICE9 device);
	~ShaderManagerDX9();

	void ClearShaders() override;
	VSShader *ApplyShader(bool useHWTransform, u32 vertexType, const ComputedPipelineState &pipelineState, ClipInfoFlags clipInfoFlags, bool pixelMapped, bool useBufferedRendering);
	void DirtyLastShader();

	int GetNumVertexShaders() const { return (int)vsCache_.size(); }
	int GetNumFragmentShaders() const { return (int)fsCache_.size(); }

	void DeviceLost() override { Clear(); draw_ = nullptr; device_ = nullptr; }
	void DeviceRestore(Draw::DrawContext *draw) override;

private:
	void PSUpdateUniforms(u64 dirtyUniforms);
	void VSUpdateUniforms(u64 dirtyUniforms);
	inline void PSSetColorUniform3(int creg, u32 color);
	inline void PSSetFloats(int creg, float x, float y = 0.0f, float z = 0.0f, float w = 0.0f);

	VSShader *CreateVertexShader(const VShaderID &id, bool screenVarying);
	PSShader *CreatePixelShader(const FShaderID &id);

	void InitDevice();
	void Clear();

	struct {
		UB_VS_FS_Base base{};
		float halfPixel[4]{};
	} baseUniforms_;
	UB_VS_Lights lightUniforms_{};
	bool pixelMapped_ = false;
	bool useBufferedRendering_ = true;
	LPDIRECT3DDEVICE9 device_;

	// What the device draws with: shaders of this model, and vertices with (or without) these types.
	enum d3d9sc_model model_ = D3D9SC_MODEL_NONE;
	bool bgraColors_ = false;
	bool shortNormals_ = false;

	FShaderID lastFSID_;
	VShaderID lastVSID_;

	d3d9sc_code_t code_;

	VSShader *lastVShader_ = nullptr;
	PSShader *lastPShader_ = nullptr;

	typedef std::map<FShaderID, PSShader *> FSCache;
	FSCache fsCache_;

	typedef std::map<VShaderID, VSShader *> VSCache;
	VSCache vsCache_;
};
