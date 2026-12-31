// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later

// thin3d on Direct3D 12: only what subclasses DrawContext and its
// objects. The device work is Common/GPU/D3D12/psp_d3d12.c; the shaders come
// from the Direct3D 12 shader bank, matched by their Vulkan GLSL source.

#include "ppsspp_config.h"

#include <cstring>
#include <new>
#include <utility>
#include <vector>

#ifdef HAVE_DEKO3D
#include "Common/GPU/Deko3D/d3d12_values.h"
#else
#include "Common/CommonWindows.h"
#include <d3d12.h>
#endif

#include "Common/Log.h"
#include "Common/GPU/thin3d_class.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/GPU/D3D12/psp_d3d12.h"

// The layout every thin3d pipeline uses, as Vulkan's (thin3d_vulkan.cpp): the
// uniform block at binding 0, combined image samplers at 1 to 3 of set 0, and the
// bank's block of specialization words.
enum {
	PARAM_UNIFORMS = 0,
	PARAM_TEXTURE0 = 1,
	PARAM_SAMPLER0 = PARAM_TEXTURE0 + MAX_TEXTURE_SLOTS,
	PARAM_SPEC = PARAM_SAMPLER0 + MAX_TEXTURE_SLOTS,
	PARAM_COUNT,
};

static DXGI_FORMAT DataFormatToDXGI(DataFormat format) {
	switch (format) {
	case DATA_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
	case DATA_FORMAT_R32G32_FLOAT: return DXGI_FORMAT_R32G32_FLOAT;
	case DATA_FORMAT_R32G32B32_FLOAT: return DXGI_FORMAT_R32G32B32_FLOAT;
	case DATA_FORMAT_R32G32B32A32_FLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
	case DATA_FORMAT_A4R4G4B4_UNORM_PACK16: return DXGI_FORMAT_B4G4R4A4_UNORM;
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: return DXGI_FORMAT_B5G5R5A1_UNORM;
	case DATA_FORMAT_R5G6B5_UNORM_PACK16: return DXGI_FORMAT_B5G6R5_UNORM;
	case DATA_FORMAT_R8_UNORM: return DXGI_FORMAT_R8_UNORM;
	case DATA_FORMAT_R8G8_UNORM: return DXGI_FORMAT_R8G8_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	case DATA_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DATA_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	case DATA_FORMAT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
	case DATA_FORMAT_R16_FLOAT: return DXGI_FORMAT_R16_FLOAT;
	case DATA_FORMAT_R16G16_FLOAT: return DXGI_FORMAT_R16G16_FLOAT;
	case DATA_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	case DATA_FORMAT_D24_S8: return DXGI_FORMAT_D24_UNORM_S8_UINT;
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK: return DXGI_FORMAT_BC1_UNORM;
	case DATA_FORMAT_BC2_UNORM_BLOCK: return DXGI_FORMAT_BC2_UNORM;
	case DATA_FORMAT_BC3_UNORM_BLOCK: return DXGI_FORMAT_BC3_UNORM;
	case DATA_FORMAT_BC4_UNORM_BLOCK: return DXGI_FORMAT_BC4_UNORM;
	case DATA_FORMAT_BC5_UNORM_BLOCK: return DXGI_FORMAT_BC5_UNORM;
	case DATA_FORMAT_BC7_UNORM_BLOCK: return DXGI_FORMAT_BC7_UNORM;
	default:
		return DXGI_FORMAT_UNKNOWN;
	}
}

static uint8_t BlendFactorToD3D12(DrawBlendFactor factor) {
	static const uint8_t table[] = {
		D3D12_BLEND_ZERO, D3D12_BLEND_ONE,
		D3D12_BLEND_SRC_COLOR, D3D12_BLEND_INV_SRC_COLOR,
		D3D12_BLEND_DEST_COLOR, D3D12_BLEND_INV_DEST_COLOR,
		D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA,
		D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_INV_DEST_ALPHA,
		D3D12_BLEND_BLEND_FACTOR, D3D12_BLEND_INV_BLEND_FACTOR,
		D3D12_BLEND_BLEND_FACTOR, D3D12_BLEND_INV_BLEND_FACTOR,
		D3D12_BLEND_SRC1_COLOR, D3D12_BLEND_INV_SRC1_COLOR,
		D3D12_BLEND_SRC1_ALPHA, D3D12_BLEND_INV_SRC1_ALPHA,
	};
	return (size_t)factor < sizeof(table) ? table[(size_t)factor] : (uint8_t)D3D12_BLEND_ONE;
}

static uint8_t AddressModeToD3D12(DrawWrap mode) {
	switch (mode) {
	case DRAW_WRAP_REPEAT: return D3D12_TEXTURE_ADDRESS_MODE_WRAP;
	case DRAW_WRAP_REPEAT_MIRROR: return D3D12_TEXTURE_ADDRESS_MODE_MIRROR;
	case DRAW_WRAP_CLAMP_TO_BORDER: return D3D12_TEXTURE_ADDRESS_MODE_BORDER;
	default: return D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
	}
}

static void ColorToFloats(uint32_t color, float rgba[4]) {
	rgba[0] = (float)(color & 0xff) * (1.0f / 255.0f);
	rgba[1] = (float)((color >> 8) & 0xff) * (1.0f / 255.0f);
	rgba[2] = (float)((color >> 16) & 0xff) * (1.0f / 255.0f);
	rgba[3] = (float)(color >> 24) * (1.0f / 255.0f);
}

struct D3D12SamplerState : DrawClass<D3D12SamplerState, DrawSampler> {
	unsigned id = 0;
};

// A module of the bank and what its source set the specialization constants to.
struct D3D12ShaderModule : DrawClass<D3D12ShaderModule, DrawShader> {
	D3D12ShaderModule(ShaderStage stageIn, unsigned index) : index_(index) { stage = stageIn; }
	unsigned Index() const { return index_; }
	std::vector<builtin_spec_t> specializations;

private:
	unsigned index_;
};

// The software renderer makes a texture a frame: the objects are kept for the
// next one of the same size (the device keeps the texture itself the same way).
static const int TEXTURE_POOL_MAX = 8;
static void *g_texturePool[TEXTURE_POOL_MAX];
static int g_texturePoolCount;

struct D3D12Texture : DrawClass<D3D12Texture, DrawTexture> {
	D3D12Texture(pd3d12_t *device, pd3d12_texture_t *texture, const TextureDesc &desc) : device_(device), texture_(texture) {
		this->width = desc.width;
		this->height = desc.height;
		this->depth = desc.depth;
		this->format = desc.format;
	}
	~D3D12Texture() { pd3d12_texture_release(device_, texture_); }
	pd3d12_texture_t *Get() const { return texture_; }

	static void *operator new(size_t size) {
		if (g_texturePoolCount > 0)
			return g_texturePool[--g_texturePoolCount];
		return ::operator new(size);
	}
	static void operator delete(void *memory) {
		if (g_texturePoolCount < TEXTURE_POOL_MAX)
			g_texturePool[g_texturePoolCount++] = memory;
		else
			::operator delete(memory);
	}

private:
	pd3d12_t *device_;
	pd3d12_texture_t *texture_;
};

struct D3D12Framebuffer : DrawClass<D3D12Framebuffer, DrawFramebuffer> {
	D3D12Framebuffer(pd3d12_t *device, const FramebufferDesc &desc) : device_(device) {
		this->width = desc.width;
		this->height = desc.height;
		this->layers = 1;
	}
	~D3D12Framebuffer() {
		pd3d12_texture_release(device_, color);
		pd3d12_texture_release(device_, depth);
	}
	pd3d12_texture_t *color = nullptr;
	pd3d12_texture_t *depth = nullptr;

private:
	pd3d12_t *device_;
};

// Direct3D 12 keeps the stencil masks in the pipeline state: a pipeline that
// tests stencil has a state per pair of masks it is drawn with. The pairs the
// stencil upload uses (a bit at a time) are made with the pipeline.
struct D3D12Pipeline : DrawClass<D3D12Pipeline, DrawPipeline> {
	D3D12Pipeline(pd3d12_t *device) : device_(device) {}
	~D3D12Pipeline() {
		for (const Variant &variant : variants)
			pd3d12_pipeline_release(device_, variant.pipeline);
	}
	pd3d12_pipeline_t *Get(uint8_t writeMask, uint8_t compareMask) {
		if (!desc.stencil_enable && !variants.empty())
			return variants[0].pipeline;
		for (const Variant &variant : variants) {
			if (variant.writeMask == writeMask && variant.compareMask == compareMask)
				return variant.pipeline;
		}
		desc.attributes = attributes.data();
		desc.spec = specialized ? words : nullptr;
		desc.stencil_write_mask = writeMask;
		desc.stencil_read_mask = compareMask;
		Variant variant{ writeMask, compareMask, pd3d12_pipeline_create(device_, &desc) };
		variants.push_back(variant);
		return variant.pipeline;
	}
	struct Variant {
		uint8_t writeMask;
		uint8_t compareMask;
		pd3d12_pipeline_t *pipeline;
	};
	pd3d12_pipeline_desc_t desc{};
	std::vector<pd3d12_attribute_t> attributes;
	std::vector<Variant> variants;
	uint32_t words[D3D12_BANK_SPEC_WORDS]{};
	bool specialized = false;
	unsigned stride = 0;
	size_t uniformSize = 0;

private:
	pd3d12_t *device_;
};

class D3D12Context : public DrawContext {
public:
	D3D12Context(pd3d12_t *device, pd3d12_layout_t *layout);
	~D3D12Context();

	uint32_t GetDataFormatSupport(DataFormat fmt) const;

	DrawSampler *CreateSamplerState(const SamplerStateDesc &desc);
	DrawShader *CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag);
	DrawPipeline *CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag);
	DrawTexture *CreateTexture(const TextureDesc &desc);
	DrawFramebuffer *CreateFramebuffer(const FramebufferDesc &desc);

	void UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels);

	void CopyFramebufferImage(DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag);
	bool BlitFramebuffer(DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag) { return false; }
	bool CopyFramebufferToMemory(DrawFramebuffer *src, int aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag);

	void BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag);
	void BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int aspect, int layer);
	void GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h);

	void SetScissorRect(int left, int top, int width, int height) { pd3d12_set_scissor(device_, left, top, width, height); }
	void SetViewport(const DrawViewport &viewport) {
		pd3d12_set_viewport(device_, viewport.TopLeftX, viewport.TopLeftY, viewport.Width, viewport.Height, viewport.MinDepth, viewport.MaxDepth);
	}
	void SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask) {
		pd3d12_set_stencil_ref(device_, refValue);
		if (writeMask != stencilWriteMask_ || compareMask != stencilCompareMask_) {
			stencilWriteMask_ = writeMask;
			stencilCompareMask_ = compareMask;
			if (pipeline_ && pipeline_->desc.stencil_enable)
				pd3d12_bind_pipeline(device_, pipeline_->Get(writeMask, compareMask));
		}
	}

	void BindSamplerState(int slot, DrawSampler *sampler);
	void BindTexture(int slot, DrawTexture *texture, bool array);
	void BindNativeTexture(int sampler, void *nativeTexture);

	void UpdateDynamicUniformBuffer(const void *ub, size_t size);
	void Invalidate();
	void BindPipeline(DrawPipeline *pipeline);

	void DrawUP(const void *vdata, int vertexCount);

	void BeginFrame() {
		pd3d12_frame_begin(device_);
		frameCount++;
	}
	void EndFrame() {}
	void Present() { pd3d12_frame_end(device_); }
	bool DrawsHeld() const { return pd3d12_held(device_); }
	bool QueueBehind() { return pd3d12_queue_behind(device_); }
	void Clear(int aspects, uint32_t colorval, float depthVal, int stencilVal);

	uint64_t GetNativeObject(DrawNative obj, void *srcObject);
	void HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2);
	void SetInvalidationCallback(InvalidationCallback callback, void *user) { invalidationCallback_ = callback; invalidationUser_ = user; }

private:
	bool PushVertices(const void *vdata, int vertexCount);

	pd3d12_t *device_;
	pd3d12_layout_t *layout_;
	InvalidationCallback invalidationCallback_ = nullptr;
	void *invalidationUser_ = nullptr;
	D3D12Pipeline *pipeline_ = nullptr;
	uint8_t stencilWriteMask_ = 0xff;
	uint8_t stencilCompareMask_ = 0xff;
	int backbufferWidth_ = 0;
	int backbufferHeight_ = 0;
	bool warnedShader_ = false;
};

static draw_ops_t d3d12_ops;

D3D12Context::D3D12Context(pd3d12_t *device, pd3d12_layout_t *layout) : DrawContext(), device_(device), layout_(layout) {
	DrawContextOps<D3D12Context>::Fill(&d3d12_ops);
	d3d12_ops.draws_held = [](DrawContext *draw) { return static_cast<D3D12Context *>(draw)->DrawsHeld(); };
	d3d12_ops.queue_behind = [](DrawContext *draw) { return static_cast<D3D12Context *>(draw)->QueueBehind(); };
	ops = &d3d12_ops;
	caps.maxTextureSize = 16384;
	caps.maxClipDistances = 8;
	caps.maxCullDistances = 8;
	caps.clipPlanesSupported = 8;
	caps.preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
	caps.anisoSupported = true;
	caps.dualSourceBlend = true;
	caps.depthClampSupported = true;
	caps.framebufferCopySupported = true;
	caps.framebufferBlitSupported = false;
	caps.framebufferSeparateDepthCopySupported = false;
	caps.framebufferDepthBlitSupported = false;
	caps.framebufferStencilBlitSupported = false;
	caps.texture3DSupported = true;
	caps.fragmentShaderFullPrecisionFloat = true;
	caps.fragmentShaderDepthWriteSupported = true;
	caps.fragmentShaderStencilWriteSupported = false;
	caps.textureDepthSupported = true;
	caps.blendMinMaxSupported = true;
	caps.samplerLodControl = true;
	caps.provokingVertexLast = PD3D12_PROVOKING_LAST != 0;
	caps.multiSampleLevelsMask = 1;
	caps.vendor = DRAW_VENDOR_UNKNOWN;
	// The generators emit what the Vulkan bank, and so the Direct3D 12 one, matches.
	shader_language_init(&shaderLanguageDesc, GLSL_VULKAN);
}

D3D12Context::~D3D12Context() {
	draw_destroy_presets(this);
	pd3d12_layout_release(device_, layout_);
	pd3d12_destroy(device_);
	d3d12_bank_close();
	while (g_texturePoolCount > 0)
		::operator delete(g_texturePool[--g_texturePoolCount]);
}

uint32_t D3D12Context::GetDataFormatSupport(DataFormat fmt) const {
	DXGI_FORMAT format = DataFormatToDXGI(fmt);
	if (format == DXGI_FORMAT_UNKNOWN)
		return 0;
	unsigned bits = pd3d12_format_support(device_, format);
	uint32_t support = 0;
	if (bits & PD3D12_FMT_TEXTURE)
		support |= FMT_TEXTURE;
	if (bits & PD3D12_FMT_RENDER_TARGET)
		support |= FMT_RENDERTARGET;
	if (bits & PD3D12_FMT_DEPTH)
		support |= FMT_DEPTHSTENCIL;
	if (bits & PD3D12_FMT_VERTEX)
		support |= FMT_INPUTLAYOUT;
	return support;
}

DrawSampler *D3D12Context::CreateSamplerState(const SamplerStateDesc &desc) {
	D3D12SamplerState *state = new D3D12SamplerState();
	pd3d12_sampler_desc_t sd{};
	if (desc.maxAniso > 1.0f) {
		sd.filter = D3D12_FILTER_ANISOTROPIC;
		sd.aniso = (uint8_t)(desc.maxAniso > 16.0f ? 16.0f : desc.maxAniso);
	} else {
		sd.filter = (uint8_t)((desc.minFilter == DRAW_FILTER_LINEAR ? 0x10 : 0) | (desc.magFilter == DRAW_FILTER_LINEAR ? 0x4 : 0)
			| (desc.mipFilter == DRAW_FILTER_LINEAR ? 0x1 : 0));
	}
	if (desc.shadowCompareEnabled) {
		sd.filter |= 0x80;
		sd.compare = (uint8_t)desc.shadowCompareFunc + 1;
	}
	sd.address[0] = AddressModeToD3D12(desc.wrapU);
	sd.address[1] = AddressModeToD3D12(desc.wrapV);
	sd.address[2] = AddressModeToD3D12(desc.wrapW);
	sd.border = desc.borderColor == DRAW_BORDER_OPAQUE_BLACK ? 1 : desc.borderColor == DRAW_BORDER_OPAQUE_WHITE ? 2 : 0;
	sd.max_lod = 1000.0f;
	state->id = pd3d12_sampler(device_, &sd);
	return state;
}

DrawShader *D3D12Context::CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag) {
	// (the Vulkan bank's stage bits)
	uint32_t bankStage = stage == SHADER_STAGE_VERTEX ? D3D12_BANK_STAGE_VERTEX : D3D12_BANK_STAGE_PIXEL;
	builtin_shader_match_t match;
	const d3d12_bank_entry_t *entry = nullptr;
	if (language == GLSL_VULKAN && (stage == SHADER_STAGE_VERTEX || stage == SHADER_STAGE_FRAGMENT)
		&& builtin_shader_find(bankStage, (const char *)data, &match))
		entry = d3d12_bank_entry(match.index);
	if (!entry || entry->count == 0) {
		// Nothing compiles shaders here: a source the bank has not is a shader there is not.
		if (!warnedShader_)
			ERROR_LOG(Log::G3D, PD3D12_NAME ": shader '%s' is not in the shader bank", tag ? tag : "");
		warnedShader_ = true;
		return nullptr;
	}
	D3D12ShaderModule *module = new D3D12ShaderModule(stage, match.index);
	module->specializations.assign(match.specs, match.specs + match.spec_count);
	return module;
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

DrawPipeline *D3D12Context::CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag) {
	const D3D12ShaderModule *vs = (const D3D12ShaderModule *)desc.vs;
	const D3D12ShaderModule *fs = (const D3D12ShaderModule *)desc.fs;
	if (!vs || !fs) {
		ERROR_LOG(Log::G3D, PD3D12_NAME ": pipeline '%s' lacks a shader", tag ? tag : "");
		return nullptr;
	}
	const InputLayoutDesc &input = *desc.inputLayout;
	const BlendStateDesc &blend = desc.blend;
	const DepthStencilStateDesc &depth = desc.depthStencil;

	D3D12Pipeline *pipeline = new D3D12Pipeline(device_);
	pd3d12_pipeline_desc_t &pd = pipeline->desc;
	uint32_t *words = pipeline->words;
	bool &specialized = pipeline->specialized;
	for (int i = 0; i < input.numAttributes; i++) {
		pd3d12_attribute_t a{};
		a.location = (uint8_t)input.attributes[i].location;
		a.offset = (uint16_t)input.attributes[i].offset;
		a.format = DataFormatToDXGI(input.attributes[i].format);
		pipeline->attributes.push_back(a);
	}
	for (const D3D12ShaderModule *module : { vs, fs }) {
		for (const auto &spec : module->specializations) {
			int word = SpecializationWord(spec.id);
			if (word >= 0) {
				words[word] = spec.value;
				specialized = true;
			}
		}
	}
	// The vertex shader's container for the locations this pixel shader reads.
	pd.layout = layout_;
	pd.ps = d3d12_bank_container(fs->Index(), 0, &pd.ps_size);
	pd.vs = d3d12_bank_container(vs->Index(), d3d12_bank_entry(fs->Index())->mask[0], &pd.vs_size);
	if (!pd.vs || !pd.ps) {
		ERROR_LOG(Log::G3D, PD3D12_NAME ": pipeline '%s': the shader bank does not link modules %u and %u", tag ? tag : "", vs->Index(), fs->Index());
		delete pipeline;
		return nullptr;
	}
	// (how the cache of pipeline states, and its file, name them)
	pd.vs_id = D3D12_BANK_VS_ID(vs->Index(), d3d12_bank_entry(fs->Index())->mask[0]);
	pd.ps_id = D3D12_BANK_PS_ID(fs->Index());
	pd.layout_id = D3D12_LAYOUT_ID_THIN3D;
	pd.attributes = pipeline->attributes.data();
	pd.attribute_count = (unsigned)pipeline->attributes.size();
	pd.stride = input.stride;
	switch (desc.prim) {
	case DRAW_PRIM_POINT_LIST: pd.topology = D3D_PRIMITIVE_TOPOLOGY_POINTLIST; break;
	case DRAW_PRIM_LINE_LIST: pd.topology = D3D_PRIMITIVE_TOPOLOGY_LINELIST; break;
	case DRAW_PRIM_LINE_STRIP: pd.topology = D3D_PRIMITIVE_TOPOLOGY_LINESTRIP; break;
	case DRAW_PRIM_TRIANGLE_STRIP: pd.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP; break;
	default: pd.topology = D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST; break;
	}
	pd.color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
	pd.targets = PD3D12_TARGET_COLOR | PD3D12_TARGET_COLOR_DEPTH;
	pd.spec = specialized ? words : nullptr;
	pd.spec_param = PARAM_SPEC;
	pd.blend_enable = blend.enabled;
	pd.blend_src = BlendFactorToD3D12(blend.srcCol);
	pd.blend_dst = BlendFactorToD3D12(blend.dstCol);
	pd.blend_op = (uint8_t)blend.eqCol + 1;
	pd.blend_src_alpha = BlendFactorToD3D12(blend.srcAlpha);
	pd.blend_dst_alpha = BlendFactorToD3D12(blend.dstAlpha);
	pd.blend_op_alpha = (uint8_t)blend.eqAlpha + 1;
	pd.write_mask = (uint8_t)(blend.colorMask & 0xf);
	pd.logic_enable = blend.logicEnabled && caps.logicOpSupported;
	pd.logic_op = (uint8_t)blend.logicOp;
	pd.depth_test = depth.depthTestEnabled;
	pd.depth_write = depth.depthWriteEnabled;
	pd.depth_func = (uint8_t)depth.depthCompare + 1;
	pd.stencil_enable = depth.stencilEnabled;
	pd.stencil_fail = (uint8_t)depth.stencil.failOp + 1;
	pd.stencil_depth_fail = (uint8_t)depth.stencil.depthFailOp + 1;
	pd.stencil_pass = (uint8_t)depth.stencil.passOp + 1;
	pd.stencil_func = (uint8_t)depth.stencil.compareOp + 1;
	pd.stencil_read_mask = 0xff;
	pd.stencil_write_mask = 0xff;
	pd.cull = D3D12_CULL_MODE_NONE;
	pd.front_ccw = true;
	pd.depth_clip = true;

	// The pipeline states are made here, ahead of every draw that uses them.
	if (!pipeline->Get(0xff, 0xff)) {
		ERROR_LOG(Log::G3D, PD3D12_NAME ": pipeline '%s' could not be made", tag ? tag : "");
		delete pipeline;
		return nullptr;
	}
	if (pd.stencil_enable) {
		for (int bit = 0; bit < 8; bit++)
			pipeline->Get((uint8_t)(1 << bit), 0xff);
	}
	pipeline->stride = input.stride;
	pipeline->uniformSize = desc.uniformDesc ? desc.uniformDesc->uniformBufferSize : 0;
	return pipeline;
}

DrawTexture *D3D12Context::CreateTexture(const TextureDesc &desc) {
	pd3d12_texture_desc_t td{};
	td.width = desc.width;
	td.height = desc.height;
	td.depth = desc.type == DRAW_TEX_LINEAR3D ? desc.depth : 1;
	// (nothing makes mip levels here: the texture has the levels it is given)
	td.mips = desc.mipLevels > 0 ? desc.mipLevels : 1;
	if (desc.numInitData && desc.numInitData < (int)td.mips)
		td.mips = (unsigned)desc.numInitData;
	td.format = DataFormatToDXGI(desc.format);
	td.flags = desc.type == DRAW_TEX_LINEAR3D ? PD3D12_TEX_3D : PD3D12_TEX_RECYCLE;
	switch (desc.swizzle) {
	case DRAW_SWIZZLE_R8_AS_ALPHA: td.mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(5, 5, 5, 0); break;
	case DRAW_SWIZZLE_R8_AS_GRAYSCALE: td.mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(0, 0, 0, 5); break;
	case DRAW_SWIZZLE_R8_AS_PREMUL_ALPHA: td.mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(0, 0, 0, 0); break;
	default: break;
	}
	if (td.format == DXGI_FORMAT_UNKNOWN || desc.width <= 0 || desc.height <= 0) {
		ERROR_LOG(Log::G3D, PD3D12_NAME ": no texture of format %d, %dx%d", (int)desc.format, desc.width, desc.height);
		return nullptr;
	}
	pd3d12_texture_t *texture = pd3d12_texture_create(device_, &td);
	if (!texture)
		return nullptr;
	D3D12Texture *tex = new D3D12Texture(device_, texture, desc);
	if (desc.numInitData)
		UpdateTextureLevels(tex, desc.initData, desc.initDataCallback, desc.initDataUser, (int)td.mips);
	return tex;
}

void D3D12Context::UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels) {
	D3D12Texture *tex = (D3D12Texture *)texture;
	unsigned w = tex->width, h = tex->height, d = tex->depth > 0 ? tex->depth : 1;
	unsigned bytes = pd3d12_format_bytes(DataFormatToDXGI(tex->format));
	for (int i = 0; i < numLevels; i++) {
		if (initDataCallback || d > 1 || bytes == 0) {
			unsigned rowPitch = 0, slicePitch = 0;
			uint8_t *dest = (uint8_t *)pd3d12_texture_write(device_, tex->Get(), i, 0, 0, 0, w, h, d, &rowPitch, &slicePitch);
			if (!dest)
				return;
			if (!initDataCallback || !initDataCallback(user, dest, data[i], w, h, d, rowPitch, slicePitch)) {
				// (rows of 4x4 blocks for the compressed formats)
				unsigned block = (tex->format == DATA_FORMAT_BC1_RGBA_UNORM_BLOCK || tex->format == DATA_FORMAT_BC4_UNORM_BLOCK) ? 8 : 16;
				unsigned rows = bytes ? h : (h + 3) / 4;
				unsigned row = bytes ? w * bytes : ((w + 3) / 4) * block;
				for (unsigned z = 0; z < d; z++)
					for (unsigned y = 0; y < rows; y++)
						memcpy(dest + (size_t)z * slicePitch + (size_t)y * rowPitch, data[i] + ((size_t)z * rows + y) * row, row);
			}
		} else {
			pd3d12_texture_upload(device_, tex->Get(), i, 0, 0, w, h, data[i], w * bytes);
		}
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
		d = d > 1 ? d / 2 : 1;
	}
}

DrawFramebuffer *D3D12Context::CreateFramebuffer(const FramebufferDesc &desc) {
	D3D12Framebuffer *fb = new D3D12Framebuffer(device_, desc);
	pd3d12_texture_desc_t td{};
	td.width = desc.width;
	td.height = desc.height;
	td.format = DXGI_FORMAT_R8G8B8A8_UNORM;
	td.flags = PD3D12_TEX_RENDER_TARGET;
	fb->color = pd3d12_texture_create(device_, &td);
	if (desc.z_stencil) {
		td.format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		td.flags = PD3D12_TEX_DEPTH;
		fb->depth = pd3d12_texture_create(device_, &td);
	}
	if (!fb->color || (desc.z_stencil && !fb->depth)) {
		ERROR_LOG(Log::G3D, PD3D12_NAME ": no %dx%d framebuffer", desc.width, desc.height);
		fb->Release();
		return nullptr;
	}
	return fb;
}

void D3D12Context::CopyFramebufferImage(DrawFramebuffer *srcfb, int x, int y, DrawFramebuffer *dstfb, int dstX, int dstY, int width, int height, int aspects, const char *tag) {
	D3D12Framebuffer *src = (D3D12Framebuffer *)srcfb;
	D3D12Framebuffer *dst = (D3D12Framebuffer *)dstfb;
	if (aspects & DRAW_ASPECT_COLOR)
		pd3d12_texture_copy(device_, dst->color, dstX, dstY, src->color, x, y, width, height);
	// Depth and stencil go together and whole, as on Direct3D 11.
	if ((aspects & (DRAW_ASPECT_DEPTH | DRAW_ASPECT_STENCIL)) && src->depth && dst->depth)
		pd3d12_texture_copy(device_, dst->depth, 0, 0, src->depth, 0, 0, 0, 0);
}

bool D3D12Context::CopyFramebufferToMemory(DrawFramebuffer *srcfb, int aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag) {
	D3D12Framebuffer *src = (D3D12Framebuffer *)srcfb;
	if (w <= 0 || h <= 0)
		return false;
	if (aspect == DRAW_ASPECT_COLOR) {
		if (format == DATA_FORMAT_R8G8B8A8_UNORM)
			return pd3d12_texture_read(device_, src ? src->color : nullptr, 0, x, y, w, h, pixels, pixelStride * 4);
		// Converted from where the queue left the rows: no copy of the picture in between.
		unsigned pitch = 0;
		const uint8_t *rows = (const uint8_t *)pd3d12_texture_read_lend(device_, src ? src->color : nullptr, 0, x, y, w, h, &pitch, nullptr);
		if (!rows)
			return false;
		ConvertFromRGBA8888((uint8_t *)pixels, rows, pixelStride, pitch / 4, w, h, format);
		return true;
	}
	if (!src || !src->depth)
		return false;
	if (aspect == DRAW_ASPECT_DEPTH) {
		// 24 bits of depth in the low bits of a word: D24_S8's own layout.
		if (format != DATA_FORMAT_D32F && format != DATA_FORMAT_D16 && format != DATA_FORMAT_D24_S8)
			return false;
		unsigned pitch = 0;
		const uint8_t *rows = (const uint8_t *)pd3d12_texture_read_lend(device_, src->depth, 0, x, y, w, h, &pitch, nullptr);
		if (!rows)
			return false;
		if (format == DATA_FORMAT_D32F) {
			ConvertToD32F((uint8_t *)pixels, rows, pixelStride, pitch / 4, w, h, DATA_FORMAT_D24_S8);
		} else if (format == DATA_FORMAT_D16) {
			ConvertToD16((uint8_t *)pixels, rows, pixelStride, pitch / 4, w, h, DATA_FORMAT_D24_S8);
		} else if (format == DATA_FORMAT_D24_S8) {
			for (int row = 0; row < h; row++)
				memcpy((uint8_t *)pixels + (size_t)row * pixelStride * 4, rows + (size_t)row * pitch, (size_t)w * 4);
		} else {
			return false;
		}
		return true;
	}
	if (aspect == DRAW_ASPECT_STENCIL && format == DATA_FORMAT_S8)
		return pd3d12_texture_read(device_, src->depth, 1, x, y, w, h, pixels, pixelStride);
	return false;
}

void D3D12Context::BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag) {
	D3D12Framebuffer *fb = (D3D12Framebuffer *)fbo;
	float color[4];
	unsigned clear = (rp.color == DRAW_LOAD_CLEAR ? PD3D12_CLEAR_COLOR : 0) | (rp.depth == DRAW_LOAD_CLEAR ? PD3D12_CLEAR_DEPTH : 0)
		| (rp.stencil == DRAW_LOAD_CLEAR ? PD3D12_CLEAR_STENCIL : 0);
	ColorToFloats(rp.clearColor, color);
	pd3d12_bind_target(device_, fb ? fb->color : nullptr, fb ? fb->depth : nullptr, clear, color, rp.clearDepth, rp.clearStencil);
	// The viewport and scissor are the target's now: whoever draws with its own sets them again.
	if (invalidationCallback_)
		invalidationCallback_(invalidationUser_, INVALIDATE_RENDER_PASS_STATE);
}

void D3D12Context::Clear(int aspects, uint32_t colorval, float depthVal, int stencilVal) {
	float color[4];
	unsigned clear = ((aspects & DRAW_ASPECT_COLOR) ? PD3D12_CLEAR_COLOR : 0) | ((aspects & DRAW_ASPECT_DEPTH) ? PD3D12_CLEAR_DEPTH : 0)
		| ((aspects & DRAW_ASPECT_STENCIL) ? PD3D12_CLEAR_STENCIL : 0);
	ColorToFloats(colorval, color);
	pd3d12_clear(device_, clear, color, depthVal, stencilVal);
}

void D3D12Context::BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int aspect, int layer) {
	D3D12Framebuffer *fb = (D3D12Framebuffer *)fbo;
	if (binding < 0 || binding >= (int)MAX_TEXTURE_SLOTS)
		return;
	// (stencil is not sampled: nothing is bound for it)
	pd3d12_bind_texture(device_, PARAM_TEXTURE0 + binding, aspect == DRAW_ASPECT_COLOR ? fb->color : aspect == DRAW_ASPECT_DEPTH ? fb->depth : nullptr);
}

void D3D12Context::GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h) {
	if (fbo) {
		*w = fbo->width;
		*h = fbo->height;
	} else {
		*w = backbufferWidth_;
		*h = backbufferHeight_;
	}
}

void D3D12Context::BindSamplerState(int slot, DrawSampler *sampler) {
	if (slot < MAX_TEXTURE_SLOTS)
		pd3d12_bind_sampler(device_, PARAM_SAMPLER0 + slot, sampler ? ((D3D12SamplerState *)sampler)->id : 0);
}

void D3D12Context::BindTexture(int slot, DrawTexture *texture, bool array) {
	BindNativeTexture(slot, texture ? ((D3D12Texture *)texture)->Get() : nullptr);
}

void D3D12Context::BindNativeTexture(int sampler, void *nativeTexture) {
	if (sampler >= 0 && sampler < (int)MAX_TEXTURE_SLOTS)
		pd3d12_bind_texture(device_, PARAM_TEXTURE0 + sampler, (pd3d12_texture_t *)nativeTexture);
}

void D3D12Context::UpdateDynamicUniformBuffer(const void *ub, size_t size) {
	uint64_t address = 0;
	// (a constant buffer is read in blocks of 256 bytes)
	void *memory = pd3d12_push(device_, (size + 255) & ~(size_t)255, 256, &address);
	if (!memory)
		return;
	memcpy(memory, ub, size);
	pd3d12_bind_constants(device_, PARAM_UNIFORMS, address);
}

void D3D12Context::Invalidate() {
	// Nothing else records into the list, so what is bound is what this bound;
	// callers also mean "let go of the textures" by it.
	for (unsigned i = 0; i < MAX_TEXTURE_SLOTS; i++)
		pd3d12_bind_texture(device_, PARAM_TEXTURE0 + i, nullptr);
}

void D3D12Context::BindPipeline(DrawPipeline *pipeline) {
	pipeline_ = (D3D12Pipeline *)pipeline;
	pd3d12_bind_pipeline(device_, pipeline_ ? pipeline_->Get(stencilWriteMask_, stencilCompareMask_) : nullptr);
}

bool D3D12Context::PushVertices(const void *vdata, int vertexCount) {
	if (!pipeline_ || vertexCount <= 0)
		return false;
	size_t size = (size_t)vertexCount * pipeline_->stride;
	uint64_t address = 0;
	void *memory = pd3d12_push(device_, size, 16, &address);
	if (!memory)
		return false;
	memcpy(memory, vdata, size);
	pd3d12_bind_vertices(device_, address, size);
	return true;
}

void D3D12Context::DrawUP(const void *vdata, int vertexCount) {
	if (PushVertices(vdata, vertexCount))
		pd3d12_draw(device_, vertexCount, 0);
}

uint64_t D3D12Context::GetNativeObject(DrawNative obj, void *srcObject) {
	switch (obj) {
	// The device core: what the Direct3D 12 renderer records with.
	case DRAW_NATIVE_DEVICE_EX: return (uint64_t)(uintptr_t)device_;
	case DRAW_NATIVE_THIN3D_PIPELINE_LAYOUT: return (uint64_t)(uintptr_t)layout_;
	case DRAW_NATIVE_TEXTURE_VIEW: return (uint64_t)(uintptr_t)((D3D12Texture *)srcObject)->Get();
	// What is bound to a slot, a framebuffer's colour included: a pd3d12_texture_t.
	case DRAW_NATIVE_BOUND_TEXTURE0_IMAGEVIEW: return (uint64_t)(uintptr_t)pd3d12_bound_texture(device_, PARAM_TEXTURE0);
	case DRAW_NATIVE_BOUND_TEXTURE1_IMAGEVIEW: return (uint64_t)(uintptr_t)pd3d12_bound_texture(device_, PARAM_TEXTURE0 + 1);
	// A framebuffer's textures: colour, and depth with DEPTH_VIEW.
	case DRAW_NATIVE_FRAMEBUFFER: return (uint64_t)(uintptr_t)((D3D12Framebuffer *)srcObject)->color;
	case DRAW_NATIVE_BACKBUFFER_DEPTH_TEX: return srcObject ? (uint64_t)(uintptr_t)((D3D12Framebuffer *)srcObject)->depth : 0;
	default: return 0;
	}
}

void D3D12Context::HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2) {
	switch (ev) {
	case DRAW_EVENT_GOT_BACKBUFFER:
	case DRAW_EVENT_RESIZED:
		backbufferWidth_ = width;
		backbufferHeight_ = height;
		if (!pd3d12_backbuffer_size(device_, width, height, DXGI_FORMAT_R8G8B8A8_UNORM, PD3D12_BACKBUFFER_DEPTH))
			ERROR_LOG(Log::G3D, PD3D12_NAME ": no %dx%d backbuffer", width, height);
		break;
	default:
		break;
	}
}

static void LogFromDevice(void *user, int level, const char *text) {
	if (level == PD3D12_LOG_ERROR)
		ERROR_LOG(Log::G3D, "%s", text);
	else if (level == PD3D12_LOG_WARN)
		WARN_LOG(Log::G3D, "%s", text);
	else
		INFO_LOG(Log::G3D, "%s", text);
}

DrawContext *T3DCreateD3D12Context(const PD3D12_INTERFACE *iface) {
	static const pd3d12_binding_t bindings[PARAM_COUNT] = {
		{ PD3D12_BIND_CONSTANTS, 0, 0, PD3D12_STAGE_VERTEX | PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE, 1, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE, 2, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE, 3, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 1, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 2, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 3, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_CONSTANTS, 0, 2, PD3D12_STAGE_VERTEX | PD3D12_STAGE_PIXEL },
	};
	if (!d3d12_bank_open()) {
		ERROR_LOG(Log::G3D, PD3D12_NAME ": the shader bank could not be unpacked");
		return nullptr;
	}
	pd3d12_t *device = pd3d12_create(iface, LogFromDevice, nullptr);
	pd3d12_layout_t *layout = device ? pd3d12_layout_create(device, bindings, PARAM_COUNT) : nullptr;
	if (!layout) {
		pd3d12_destroy(device);
		d3d12_bank_close();
		return nullptr;
	}
	return new D3D12Context(device, layout);
}
