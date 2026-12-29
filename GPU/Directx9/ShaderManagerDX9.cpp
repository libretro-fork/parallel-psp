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

#include <algorithm>
#include <map>

#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/GPU/thin3d.h"
#include "Common/CommonTypes.h"
#include "Common/Log.h"

#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Directx9/ShaderManagerDX9.h"
#include "GPU/Directx9/DrawEngineDX9.h"
#include "GPU/Directx9/FramebufferManagerDX9.h"

// Marks a vertex shader that tells the pixel shader where the target is under it. (IDs leave it free.)
static constexpr uint64_t VS_KEY_SCREEN_VARYING = 1ULL << 63;

void DescribeVertexShaderDX9(VShaderID id, d3d9sc_vertex_desc_t *desc) {
	memset(desc, 0, sizeof(*desc));
	desc->through = shader_id_bit(id, VS_BIT_IS_THROUGH);
	desc->transform = shader_id_bit(id, VS_BIT_USE_HW_TRANSFORM);
	desc->normal = shader_id_bit(id, VS_BIT_HAS_NORMAL);
	desc->texcoord = shader_id_bit(id, VS_BIT_HAS_TEXCOORD);
	desc->color = shader_id_bit(id, VS_BIT_HAS_COLOR);
	desc->secondary = shader_id_bit(id, VS_BIT_LMODE);
	desc->flip_normal = shader_id_bit(id, VS_BIT_NORM_REVERSE);
	desc->material_update = shader_id_bits(id, VS_BIT_MATERIAL_UPDATE, 3);
	desc->uv_mode = shader_id_bits(id, VS_BIT_UVGEN_MODE, 2);
	desc->uv_source = shader_id_bits(id, VS_BIT_UVPROJ_MODE, 2);
	desc->shade_light[0] = shader_id_bits(id, VS_BIT_LS0, 2);
	desc->shade_light[1] = shader_id_bits(id, VS_BIT_LS1, 2);
	desc->lighting = shader_id_bit(id, VS_BIT_LIGHTING_ENABLE);
	for (int i = 0; i < 4; i++) {
		desc->light[i].enabled = shader_id_bit(id, VS_BIT_LIGHT0_ENABLE + i);
		desc->light[i].computation = shader_id_bits(id, VS_BIT_LIGHT0_COMP + 4 * i, 2);
		desc->light[i].type = shader_id_bits(id, VS_BIT_LIGHT0_TYPE + 4 * i, 2);
	}
	desc->range_cull = shader_id_bit(id, VS_BIT_VERTEX_RANGE_CULLING);
	desc->depth_clamp = shader_id_bit(id, VS_BIT_FS_DEPTH_CLAMP);
	desc->depth_varying = desc->depth_clamp || shader_id_bit(id, VS_BIT_FS_MINMAX_DISCARD);
}

void DescribeFragmentShaderDX9(FShaderID id, d3d9sc_pixel_desc_t *desc) {
	memset(desc, 0, sizeof(*desc));
	desc->clear = shader_id_bit(id, FS_BIT_CLEARMODE);
	desc->texture = !shader_id_bit(id, FS_BIT_DO_TEXTURE) ? 0 : shader_id_bit(id, FS_BIT_3D_TEXTURE) ? 3 : 2;
	desc->project = shader_id_bit(id, FS_BIT_DO_TEXTURE_PROJ);
	desc->function = shader_id_bits(id, FS_BIT_TEXFUNC, 3);
	desc->wrap = shader_id_bit(id, FS_BIT_SHADER_TEX_CLAMP);
	desc->clamp_s = shader_id_bit(id, FS_BIT_CLAMP_S);
	desc->clamp_t = shader_id_bit(id, FS_BIT_CLAMP_T);
	desc->secondary = shader_id_bit(id, FS_BIT_LMODE);
	desc->fog = shader_id_bit(id, FS_BIT_ENABLE_FOG);
	desc->alpha_test = shader_id_bit(id, FS_BIT_ALPHA_TEST);
	desc->alpha_func = shader_id_bits(id, FS_BIT_ALPHA_TEST_FUNC, 3);
	desc->alpha_zero = shader_id_bit(id, FS_BIT_ALPHA_AGAINST_ZERO);
	desc->color_test = shader_id_bit(id, FS_BIT_COLOR_TEST);
	desc->color_func = shader_id_bits(id, FS_BIT_COLOR_TEST_FUNC, 2);
	desc->color_zero = shader_id_bit(id, FS_BIT_COLOR_AGAINST_ZERO);
	desc->fail_to_zero = shader_id_bit(id, FS_BIT_TEST_DISCARD_TO_ZERO);
	desc->blend = shader_id_bits(id, FS_BIT_REPLACE_BLEND, 3);
	desc->blend_eq = shader_id_bits(id, FS_BIT_BLENDEQ, 3);
	desc->blend_a = shader_id_bits(id, FS_BIT_BLENDFUNC_A, 4);
	desc->blend_b = shader_id_bits(id, FS_BIT_BLENDFUNC_B, 4);
	desc->replace_alpha = shader_id_bits(id, FS_BIT_STENCIL_TO_ALPHA, 2) != REPLACE_ALPHA_NO;
	desc->stencil_value = shader_id_bits(id, FS_BIT_REPLACE_ALPHA_WITH_STENCIL_TYPE, 4);
	desc->logic = shader_id_bits(id, FS_BIT_SIMULATE_LOGIC_OP_TYPE, 2);
	desc->depth_test = shader_id_bit(id, FS_BIT_MINMAX_DISCARD);
	desc->depth_clamp = shader_id_bit(id, FS_BIT_DEPTH_CLAMP);
}

void ShaderManagerDX9::PSSetColorUniform3(int creg, u32 color) {
	float f[4];
	Uint8x3ToFloat4(f, color);
	device_->SetPixelShaderConstantF(creg, f, 1);
}

void ShaderManagerDX9::PSSetFloats(int creg, float x, float y, float z, float w) {
	const float f[4] = { x, y, z, w };
	device_->SetPixelShaderConstantF(creg, f, 1);
}

const uint64_t psUniforms = DIRTY_TEXENV | DIRTY_TEX_ALPHA_MUL | DIRTY_ALPHACOLORREF | DIRTY_ALPHACOLORMASK | DIRTY_FOGCOLOR | DIRTY_STENCILREPLACEVALUE | DIRTY_SHADERBLEND | DIRTY_TEXCLAMP | DIRTY_MIPBIAS | DIRTY_RASTER_OFFSET;

void ShaderManagerDX9::PSUpdateUniforms(u64 dirtyUniforms) {
	if (dirtyUniforms & DIRTY_RASTER_OFFSET) {
		float range[4];
		d3d9sc_depth_range(range, gstate_depth_range_min(), gstate_depth_range_max());
		device_->SetPixelShaderConstantF(D3D9SC_PS_DEPTHRANGE, range, 1);
	}
	if (dirtyUniforms & DIRTY_TEXENV) {
		PSSetColorUniform3(D3D9SC_PS_TEXENV, gstate.texenvcolor);
	}
	if (dirtyUniforms & DIRTY_ALPHACOLORREF) {
		const u32 ref = gstate_color_test_ref() & gstate_color_test_mask();
		PSSetFloats(D3D9SC_PS_ALPHACOLORREF, (float)(ref & 0xFF), (float)((ref >> 8) & 0xFF), (float)((ref >> 16) & 0xFF),
			(float)(gstate_alpha_test_ref() & gstate_alpha_test_mask()));
	}
	if (dirtyUniforms & DIRTY_ALPHACOLORMASK) {
		float weights[D3D9SC_PS_ALPHAMASK_COUNT][4];
		d3d9sc_color_mask(weights, (gstate.colortestmask & 0xFFFFFF) | ((u32)gstate_alpha_test_mask() << 24));
		device_->SetPixelShaderConstantF(D3D9SC_PS_ALPHAMASK, &weights[0][0], D3D9SC_PS_ALPHAMASK_COUNT);
	}
	if (dirtyUniforms & DIRTY_FOGCOLOR) {
		PSSetColorUniform3(D3D9SC_PS_FOGCOLOR, gstate.fogcolor);
	}
	if (dirtyUniforms & DIRTY_STENCILREPLACEVALUE) {
		PSSetFloats(D3D9SC_PS_STENCILREPLACE, (float)gstate_stencil_test_ref() * (1.0f / 255.0f));
	}
	if (dirtyUniforms & DIRTY_TEX_ALPHA_MUL) {
		bool doTextureAlpha = gstate_is_texture_alpha_used();
		if (gstate_c.textureSolidAlpha && gstate_texture_function() != GE_TEXFUNC_REPLACE) {
			doTextureAlpha = false;
		}
		// NOTE: Reversed value, more efficient in shader.
		PSSetFloats(D3D9SC_PS_TEXNOALPHAMUL, doTextureAlpha ? 0.0f : 1.0f, gstate_is_color_doubling_enabled() ? 2.0f : 1.0f);
	}
	if (dirtyUniforms & DIRTY_SHADERBLEND) {
		PSSetColorUniform3(D3D9SC_PS_BLENDFIXA, gstate_fix_a());
		PSSetColorUniform3(D3D9SC_PS_BLENDFIXB, gstate_fix_b());

		const float w = 1.0f / (float)gstate_c.curRTRenderWidth;
		const float h = 1.0f / (float)gstate_c.curRTRenderHeight;
		PSSetFloats(D3D9SC_PS_FBOTEXSIZE, w, h, 0.5f * w, 0.5f * h);
	}
	if (dirtyUniforms & (DIRTY_TEXCLAMP | DIRTY_MIPBIAS)) {
		float size[4], offset[2];
		CalcTexClamp(size, offset);

		// NOTE: This equation needs some adjustment in D3D9. Can't get it to look completely smooth :(
		float mipBias = (float)gstate_tex_level_offset16() * (1.0 / 16.0f);
		mipBias = (mipBias + 0.25f) / (float)(gstate_texture_max_level() + 1);

		PSSetFloats(D3D9SC_PS_TEXSIZEOFF, size[0], size[1], offset[1], offset[0]);
		PSSetFloats(D3D9SC_PS_TEXCLAMP, size[2], size[3], 1.0f / size[1], 1.0f / size[0]);
		PSSetFloats(D3D9SC_PS_MIPBIAS, mipBias, 0.0f, size[1] - size[3], size[0] - size[2]);
	}
}

const uint64_t vsUniforms = DIRTY_BASE_UNIFORMS | DIRTY_LIGHT_UNIFORMS;

void ShaderManagerDX9::VSUpdateUniforms(u64 dirtyUniforms) {
	static_assert(sizeof(UB_VS_FS_Base) == 27 * 16, "D3D9 vertex constant layout");
	if (dirtyUniforms & DIRTY_BASE_UNIFORMS) {
		BaseUpdateUniforms(&baseUniforms_.base, dirtyUniforms, pixelMapped_);
		baseUniforms_.halfPixel[0] = -1.0f / gstate_c.curRTRenderWidth;
		baseUniforms_.halfPixel[1] = 1.0f / gstate_c.curRTRenderHeight;
		// What the shaders would work out for every vertex, in the constants' free places.
		baseUniforms_.halfPixel[2] = baseUniforms_.base.xywh[0] - baseUniforms_.base.rasterOffset[0];
		baseUniforms_.halfPixel[3] = baseUniforms_.base.xywh[1] - baseUniforms_.base.rasterOffset[1];
		baseUniforms_.base.padding4[0] = (baseUniforms_.base.minZmaxZ[0] + baseUniforms_.base.minZmaxZ[1]) * (0.5f / 65536.0f);
		device_->SetVertexShaderConstantF(0, reinterpret_cast<const float *>(&baseUniforms_), sizeof(baseUniforms_) / 16);
	}
	if (dirtyUniforms & DIRTY_LIGHT_UNIFORMS) {
		LightUpdateUniforms(&lightUniforms_, dirtyUniforms);
		// Anything to the power of what is not over 0 is 1.
		float &shine = lightUniforms_.materialSpecular[3];
		shine = std::max(shine, 0.0f);
		lightUniforms_.materialDiffuse[3] = shine == 0.0f ? 1.0f : 0.0f;
		for (float (&spot)[4] : lightUniforms_.lightAngle_SpotCoef) {
			spot[1] = std::max(spot[1], 0.0f);
			spot[2] = spot[1] == 0.0f ? 1.0f : 0.0f;
		}
		device_->SetVertexShaderConstantF(D3D9SC_VS_AMBIENT, reinterpret_cast<const float *>(&lightUniforms_), sizeof(lightUniforms_) / 16);
	}
}

ShaderManagerDX9::ShaderManagerDX9(Draw::DrawContext *draw, LPDIRECT3DDEVICE9 device)
	: ShaderManagerCommon(draw), device_(device) {
	InitDevice();
}

ShaderManagerDX9::~ShaderManagerDX9() {
	Clear();
}

void ShaderManagerDX9::InitDevice() {
	D3DCAPS9 caps{};
	device_->GetDeviceCaps(&caps);
	model_ = d3d9sc_pick_model(caps.VertexShaderVersion, caps.PixelShaderVersion);
	bgraColors_ = !(caps.DeclTypes & D3DDTCAPS_UBYTE4N);
	shortNormals_ = !(caps.DeclTypes & D3DDTCAPS_SHORT4N);
}

void ShaderManagerDX9::DeviceRestore(Draw::DrawContext *draw) {
	draw_ = draw;
	device_ = (LPDIRECT3DDEVICE9)draw->GetNativeObject(Draw::NativeObject::DEVICE);
	InitDevice();
	DirtyLastShader();
}

VSShader *ShaderManagerDX9::CreateVertexShader(VShaderID id, bool screenVarying) {
	d3d9sc_vertex_desc_t desc;
	DescribeVertexShaderDX9(id, &desc);
	desc.round_depth = gstate_c_use(GPU_ROUND_DEPTH_TO_16BIT);
	desc.depth_varying |= gstate_c_use(GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT);
	desc.screen_varying = screenVarying;
	desc.bgra = bgraColors_;
	desc.short_normal = shortNormals_;

	VSShader *vs = new VSShader();
	if (!d3d9sc_vertex(&code_, model_, &desc) || FAILED(device_->CreateVertexShader((const DWORD *)code_.words, &vs->shader))) {
		ERROR_LOG(Log::G3D, "D3D9 vertex shader %016llx failed", (unsigned long long)id);
	}
	return vs;
}

PSShader *ShaderManagerDX9::CreatePixelShader(FShaderID id) {
	d3d9sc_pixel_desc_t desc;
	DescribeFragmentShaderDX9(id, &desc);
	desc.round_depth = gstate_c_use(GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT);

	PSShader *fs = new PSShader();
	if (!d3d9sc_pixel(&code_, model_, &desc) || FAILED(device_->CreatePixelShader((const DWORD *)code_.words, &fs->shader))) {
		ERROR_LOG(Log::G3D, "D3D9 pixel shader %016llx failed", (unsigned long long)id);
	}
	return fs;
}

void ShaderManagerDX9::Clear() {
	for (auto iter = fsCache_.begin(); iter != fsCache_.end(); ++iter)	{
		delete iter->second;
	}
	for (auto iter = vsCache_.begin(); iter != vsCache_.end(); ++iter)	{
		delete iter->second;
	}
	fsCache_.clear();
	vsCache_.clear();
	DirtyLastShader();
}

void ShaderManagerDX9::ClearShaders() {
	Clear();
}

void ShaderManagerDX9::DirtyLastShader() {
	// Forget the last shader ID
	lastFSID_ = SHADER_ID_INVALID;
	lastVSID_ = SHADER_ID_INVALID;
	lastVShader_ = nullptr;
	lastPShader_ = nullptr;
	// TODO: Probably not necessary to dirty uniforms here on DX9.
	gstate_c_dirty(DIRTY_ALL_UNIFORMS | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

VSShader *ShaderManagerDX9::ApplyShader(bool useHWTransform, u32 vertexType, const ComputedPipelineState &pipelineState, ClipInfoFlags clipInfoFlags, bool pixelMapped, bool useBufferedRendering) {
	pixelMapped_ = pixelMapped;
	useBufferedRendering_ = useBufferedRendering;
	VShaderID VSID = 0;
	if (gstate_c_is_dirty(DIRTY_VERTEXSHADER_STATE)) {
		gstate_c_clean(DIRTY_VERTEXSHADER_STATE);
		VSID = ComputeVertexShaderID(vertexType, useHWTransform, clipInfoFlags);
	} else {
		VSID = lastVSID_;
	}

	FShaderID FSID = 0;
	if (gstate_c_is_dirty(DIRTY_FRAGMENTSHADER_STATE)) {
		gstate_c_clean(DIRTY_FRAGMENTSHADER_STATE);
		FSID = ComputeFragmentShaderID(&pipelineState, draw_->GetBugs(), clipInfoFlags);
	} else {
		FSID = lastFSID_;
	}

	// Just update uniforms if this is the same shader as last time.
	if (lastVShader_ != nullptr && lastPShader_ != nullptr && VSID == lastVSID_ && FSID == lastFSID_) {
		uint64_t dirtyUniforms = gstate_c_dirty_uniforms();
		if (dirtyUniforms) {
			if (dirtyUniforms & psUniforms)
				PSUpdateUniforms(dirtyUniforms);
			if (dirtyUniforms & vsUniforms)
				VSUpdateUniforms(dirtyUniforms);
			gstate_c_clean_uniforms();
		}
		device_->SetVertexShader(lastVShader_->shader.Get());
		device_->SetPixelShader(lastPShader_->shader.Get());
		return lastVShader_;
	}

	lastVSID_ = VSID;
	lastFSID_ = FSID;

	// Shader model 2 has no pixel position to read the target with.
	const bool screenVarying = model_ == D3D9SC_MODEL_2 && shader_id_bits(FSID, FS_BIT_REPLACE_BLEND, 3) == REPLACE_BLEND_READ_FRAMEBUFFER;
	VShaderID vsKey = VSID;
	if (screenVarying) {
		vsKey |= VS_KEY_SCREEN_VARYING;
	}
	VSShader *&vs = vsCache_[vsKey];
	if (!vs) {
		vs = CreateVertexShader(VSID, screenVarying);
	}
	PSShader *&fs = fsCache_[FSID];
	if (!fs) {
		fs = CreatePixelShader(FSID);
	}

	uint64_t dirtyUniforms = gstate_c_dirty_uniforms();
	if (dirtyUniforms) {
		if (dirtyUniforms & psUniforms)
			PSUpdateUniforms(dirtyUniforms);
		if (dirtyUniforms & vsUniforms)
			VSUpdateUniforms(dirtyUniforms);
		gstate_c_clean_uniforms();
	}

	if (!vs->shader || !fs->shader) {
		lastVShader_ = nullptr;
		lastPShader_ = nullptr;
		return nullptr;
	}
	device_->SetPixelShader(fs->shader.Get());
	device_->SetVertexShader(vs->shader.Get());

	lastPShader_ = fs;
	lastVShader_ = vs;
	return vs;
}

