// Copyright (c) 2015- PPSSPP Project.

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

#include <cstdio>
#include <vector>
#include <string>
#include <map>
#include <unordered_map>

#include "Common/Log.h"
#include "Common/StringUtils.h"
#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/GPU/thin3d_class.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanImage.h"
#include "Common/GPU/Vulkan/VulkanVideoSurface.h"
#include "Common/GPU/Vulkan/VulkanMemory.h"
#include "Common/GPU/Vulkan/VulkanLoader.h"
#include "Common/Thread/Promise.h"

// For descriptor set 0 (the only one), we use a simple descriptor set for all thin3d rendering: 1 UBO binding point, 3 combined texture/samples.
//
// binding 0 - uniform buffer
// binding 1 - texture/sampler
// binding 2 - texture/sampler
// binding 3 - texture/sampler
//
// Vertex data lives in a separate namespace (location = 0, 1, etc).

// This can actually be replaced with a cast as the values are in the right order.
static const VkCompareOp compToVK[] = {
	VK_COMPARE_OP_NEVER,
	VK_COMPARE_OP_LESS,
	VK_COMPARE_OP_EQUAL,
	VK_COMPARE_OP_LESS_OR_EQUAL,
	VK_COMPARE_OP_GREATER,
	VK_COMPARE_OP_NOT_EQUAL,
	VK_COMPARE_OP_GREATER_OR_EQUAL,
	VK_COMPARE_OP_ALWAYS
};

// So can this.
static const VkBlendOp blendEqToVk[] = {
	VK_BLEND_OP_ADD,
	VK_BLEND_OP_SUBTRACT,
	VK_BLEND_OP_REVERSE_SUBTRACT,
	VK_BLEND_OP_MIN,
	VK_BLEND_OP_MAX,
};

static const VkBlendFactor blendFactorToVk[] = {
	VK_BLEND_FACTOR_ZERO,
	VK_BLEND_FACTOR_ONE,
	VK_BLEND_FACTOR_SRC_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
	VK_BLEND_FACTOR_DST_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
	VK_BLEND_FACTOR_SRC_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
	VK_BLEND_FACTOR_DST_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
	VK_BLEND_FACTOR_CONSTANT_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
	VK_BLEND_FACTOR_CONSTANT_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
	VK_BLEND_FACTOR_SRC1_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
	VK_BLEND_FACTOR_SRC1_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
};

static const VkLogicOp logicOpToVK[] = {
	VK_LOGIC_OP_CLEAR,
	VK_LOGIC_OP_SET,
	VK_LOGIC_OP_COPY,
	VK_LOGIC_OP_COPY_INVERTED,
	VK_LOGIC_OP_NO_OP,
	VK_LOGIC_OP_INVERT,
	VK_LOGIC_OP_AND,
	VK_LOGIC_OP_NAND,
	VK_LOGIC_OP_OR,
	VK_LOGIC_OP_NOR,
	VK_LOGIC_OP_XOR,
	VK_LOGIC_OP_EQUIVALENT,
	VK_LOGIC_OP_AND_REVERSE,
	VK_LOGIC_OP_AND_INVERTED,
	VK_LOGIC_OP_OR_REVERSE,
	VK_LOGIC_OP_OR_INVERTED,
};

static const VkPrimitiveTopology primToVK[] = {
	VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
	VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
	VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
	// Tesselation shader primitive.
	VK_PRIMITIVE_TOPOLOGY_PATCH_LIST,
	// The rest are for geometry shaders only.
	VK_PRIMITIVE_TOPOLOGY_LINE_LIST_WITH_ADJACENCY,
	VK_PRIMITIVE_TOPOLOGY_LINE_STRIP_WITH_ADJACENCY,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST_WITH_ADJACENCY,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP_WITH_ADJACENCY,
};

static const VkStencilOp stencilOpToVK[8] = {
	VK_STENCIL_OP_KEEP,
	VK_STENCIL_OP_ZERO,
	VK_STENCIL_OP_REPLACE,
	VK_STENCIL_OP_INCREMENT_AND_CLAMP,
	VK_STENCIL_OP_DECREMENT_AND_CLAMP,
	VK_STENCIL_OP_INVERT,
	VK_STENCIL_OP_INCREMENT_AND_WRAP,
	VK_STENCIL_OP_DECREMENT_AND_WRAP,
};

VkShaderStageFlagBits StageToVulkan(ShaderStage stage) {
	switch (stage) {
	case SHADER_STAGE_VERTEX: return VK_SHADER_STAGE_VERTEX_BIT;
	case SHADER_STAGE_COMPUTE: return VK_SHADER_STAGE_COMPUTE_BIT;
	case SHADER_STAGE_FRAGMENT: return VK_SHADER_STAGE_FRAGMENT_BIT;
	}
	return VK_SHADER_STAGE_FRAGMENT_BIT;
}

// Not registering this as a resource holder, instead the pipeline is registered. It will
// invoke Compile again to recreate the shader then link them together.
struct VKShaderModule : DrawClass<VKShaderModule, DrawShader> {
	VKShaderModule(ShaderStage stageIn, std::string_view tag) : tag_(tag) {
		stage = stageIn;
		vkstage_ = StageToVulkan(stage);
	}
	bool Compile(VulkanContext *vulkan, const uint8_t *data, size_t size);
	~VKShaderModule() {
		if (module_) {
			VkShaderModule shaderModule = module_->BlockUntilReady();
			vulkan_->Delete().QueueDeleteShaderModule(shaderModule);
			vulkan_->Delete().QueueCallback([module = module_](VulkanContext *context) {
				delete module;
			});
		}
	}
	Promise<VkShaderModule> *Get() const { return module_; }

private:
	VulkanContext *vulkan_ = nullptr;
	Promise<VkShaderModule> *module_ = nullptr;
	VkShaderStageFlagBits vkstage_;
	bool ok_ = false;
	std::string source_;  // So we can recompile in case of context loss.
	std::string tag_;
};

bool VKShaderModule::Compile(VulkanContext *vulkan, const uint8_t *data, size_t size) {
	// We'll need this to free it later.
	vulkan_ = vulkan;
	source_ = (const char *)data;
	std::vector<uint32_t> spirv;
	std::string errorMessage;
	if (!GLSLtoSPV(vkstage_, source_.c_str(), GLSLVariant::VULKAN, spirv, &errorMessage, &g_spirvCache)) {
		WARN_LOG(Log::G3D, "Shader compile to module failed (%s): %s", tag_.c_str(), errorMessage.c_str());
		return false;
	}

	VkShaderModule shaderModule = VK_NULL_HANDLE;
	if (vulkan->CreateShaderModule(spirv, &shaderModule)) {
		module_ = Promise<VkShaderModule>::AlreadyDone(shaderModule);
		ok_ = true;
	} else {
		WARN_LOG(Log::G3D, "vkCreateShaderModule failed (%s)", tag_.c_str());
		ok_ = false;
	}
	return ok_;
}

struct VKPipeline : DrawClass<VKPipeline, DrawPipeline> {
	VKPipeline(VulkanContext *vulkan, size_t size, PipelineFlags _flags, const char *tag) : vulkan_(vulkan), flags(_flags), tag_(tag) {
		uboSize_ = (int)size;
		ubo_ = new uint8_t[uboSize_];
		vkrDesc = new VKRGraphicsPipelineDesc();
	}
	~VKPipeline() {
		if (pipeline) {
			pipeline->QueueForDeletion(vulkan_);
		}
		draw_drop(vs);
		draw_drop(fs);
		delete[] ubo_;
		vkrDesc->Release();
	}

	void SetDynamicUniformData(const void *data, size_t size) {
		_dbg_assert_((int)size <= uboSize_);
		memcpy(ubo_, data, size);
	}

	// Returns the binding offset, and the VkBuffer to bind.
	size_t PushUBO(VulkanPushPool *buf, VulkanContext *vulkan, VkBuffer *vkbuf) {
		return buf->Push(ubo_, uboSize_, vulkan->GetPhysicalDeviceProperties().properties.limits.minUniformBufferOffsetAlignment, vkbuf);
	}

	int GetUBOSize() const {
		return uboSize_;
	}

	VKRGraphicsPipeline *pipeline = nullptr;
	VKRGraphicsPipelineDesc *vkrDesc = nullptr;
	PipelineFlags flags;

	VKShaderModule *vs = nullptr;
	VKShaderModule *fs = nullptr;

	int stride = 0;
	int dynamicUniformSize = 0;

	bool usesStencil = false;

private:
	VulkanContext *vulkan_;
	uint8_t *ubo_;
	int uboSize_;
	std::string tag_;
};

struct VKSamplerState;

enum {
	MAX_BOUND_TEXTURES = MAX_TEXTURE_SLOTS,
};

struct VKTexture : DrawClass<VKTexture, DrawTexture> {
	VKTexture(VulkanContext *vulkan, const TextureDesc &desc)
		: vulkan_(vulkan), mipLevels_(desc.mipLevels) {
		format = desc.format;
	}
	bool Create(VkCommandBuffer cmd, VulkanBarrierBatch *postBarriers, VulkanPushPool *pushBuffer, const TextureDesc &desc);
	void Update(VkCommandBuffer cmd, VulkanBarrierBatch *postBarriers, VulkanPushPool *pushBuffer, const uint8_t *const *data, TextureCallback callback, void *user, int numLevels);

	~VKTexture() {
		Destroy();
	}

	VkImageView GetImageView() {
		if (vkTex_) {
			return vkTex_->GetImageView();
		}
		return VK_NULL_HANDLE;  // This would be bad.
	}

	VkImageView GetImageArrayView() {
		if (vkTex_) {
			return vkTex_->GetImageArrayView();
		}
		return VK_NULL_HANDLE;  // This would be bad.
	}

	void AdoptVideoImage(VulkanTexture *image, VulkanTexture *original) {
		videoPlanes_ = original;
		vkTex_ = image;
		width = image->GetWidth(); height = image->GetHeight(); depth = 1;
	}
	VulkanTexture *VideoImage() const { return vkTex_; }
	VulkanTexture *VideoPlanes() const { return videoPlanes_; }

	int NumLevels() const {
		return mipLevels_;
	}

private:
	void UpdateInternal(VkCommandBuffer cmd, VulkanPushPool *pushBuffer, const uint8_t *const *data, TextureCallback callback, void *user, int numLevels);

	void Destroy() {
		delete videoPlanes_;
		videoPlanes_ = nullptr;
		if (vkTex_) {
			vkTex_->Destroy();
			delete vkTex_;
			vkTex_ = nullptr;
		}
	}

	VulkanContext *vulkan_;
	VulkanTexture *vkTex_ = nullptr;
	VulkanTexture *videoPlanes_ = nullptr;

	int mipLevels_ = 0;
};

struct VKFramebuffer;

class VKContext : public DrawContext {
public:
	VKContext(VulkanContext *vulkan, bool useRenderThread);
	~VKContext();

	uint32_t GetDataFormatSupport(DataFormat fmt) const;

	DrawSampler *CreateSamplerState(const SamplerStateDesc &desc);
	DrawPipeline *CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag);
	DrawShader *CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t dataSize, const char *tag);

	DrawTexture *CreateTexture(const TextureDesc &desc);
	bool BeginVideoMemoryAccess() {
		if (renderManager_.InsideFrame()) return false;
		BeginFrame();
		return true;
	}
	void EndVideoMemoryAccess(bool temporaryFrame) {
		if (temporaryFrame) { EndFrame(); Present(); }
	}
	DrawTexture *ImportVideoFrame(const video_hw_frame_t &frame);
	bool ReadVideoTexture(DrawTexture *texture, uint8_t *pixels, int stride);
	bool ReadVideoPlanes(DrawTexture *texture, uint8_t *pixels, int stride);
	bool DeferVideoDecoderClose(void (*close)(void *), void *decoder);
	DrawFramebuffer *CreateFramebuffer(const FramebufferDesc &desc);

	void UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels);

	void CopyFramebufferImage(DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag);
	bool BlitFramebuffer(DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag);
	bool CopyFramebufferToMemory(DrawFramebuffer *src, int aspects, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag);

	// These functions should be self explanatory.
	void BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag);
	void BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int channelBit, int layer);

	void GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h);

	void SetScissorRect(int left, int top, int width, int height);
	void SetViewport(const DrawViewport &viewport);
	void SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask);

	void BindSamplerState(int slot, DrawSampler *sampler);
	void BindTexture(int slot, DrawTexture *texture, bool array);
	void BindNativeTexture(int sampler, void *nativeTexture);

	void BindPipeline(DrawPipeline *pipeline) {
		curPipeline_ = (VKPipeline *)pipeline;
		_dbg_assert_(curPipeline_->pipeline);
	}

	void UpdateDynamicUniformBuffer(const void *ub, size_t size);

	// TODO: Add more sophisticated draws.
	void DrawUP(const void *vdata, int vertexCount);

	void BindCurrentPipeline();
	void ApplyDynamicState();

	void Clear(int aspects, uint32_t colorval, float depthVal, int stencilVal);

	void BeginFrame();
	void EndFrame();

	void Present();
	bool DrawsHeld() const { return renderManager_.CompileBusy(); }
	bool PipelinesPending() { return renderManager_.PipelinesPending(); }

	void StopThreads() {
		renderManager_.StopThreads();
	}

	void StartThreads() {
		renderManager_.StartThreads();
	}

	void BindDescriptors(VkBuffer buffer, PackedDescriptor descriptors[4]);

	uint64_t GetNativeObject(DrawNative obj, void *srcObject);

	void HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2);

	void Invalidate();

	void InvalidateFramebuffer(FBInvalidationStage stage, int aspects);

	void SetInvalidationCallback(InvalidationCallback callback, void *user) {
		renderManager_.SetInvalidationCallback(callback, user);
	}

private:
	VulkanTexture *GetNullTexture();
	VulkanContext *vulkan_ = nullptr;

	std::unique_ptr<VulkanVideoSurface> videoSurface_;
	VulkanRenderManager renderManager_;

	VulkanTexture *nullTexture_ = nullptr;

	AutoRef<VKPipeline> curPipeline_;

	VKRPipelineLayout *pipelineLayout_ = nullptr;
	VkPipelineCache pipelineCache_ = VK_NULL_HANDLE;
	AutoRef<VKFramebuffer> curFramebuffer_;

	VkDevice device_;

	enum {
		MAX_FRAME_COMMAND_BUFFERS = 256,
	};
	AutoRef<VKTexture> boundTextures_[MAX_BOUND_TEXTURES];
	AutoRef<VKSamplerState> boundSamplers_[MAX_BOUND_TEXTURES];
	VkImageView boundImageView_[MAX_BOUND_TEXTURES]{};
	bool boundTextureArray_[MAX_BOUND_TEXTURES]{};

	mutable std::unordered_map<DataFormat, uint32_t> dataFormatSupportCache_;

	VulkanPushPool *push_ = nullptr;

	uint8_t stencilRef_ = 0;
	uint8_t stencilWriteMask_ = 0xFF;
	uint8_t stencilCompareMask_ = 0xFF;
};

// Bits per pixel, not bytes.
// VERY incomplete!
static int GetBpp(VkFormat format) {
	switch (format) {
	case VK_FORMAT_R32_SFLOAT:
	case VK_FORMAT_R8G8B8A8_UNORM:
	case VK_FORMAT_B8G8R8A8_UNORM:
		return 32;
	case VK_FORMAT_R8_UNORM:
	case VK_FORMAT_S8_UINT:
		return 8;
	case VK_FORMAT_R8G8_UNORM:
	case VK_FORMAT_R16_SFLOAT:
	case VK_FORMAT_R16_UNORM:
		return 16;
	case VK_FORMAT_R4G4B4A4_UNORM_PACK16:
	case VK_FORMAT_B4G4R4A4_UNORM_PACK16:
	case VK_FORMAT_R5G5B5A1_UNORM_PACK16:
	case VK_FORMAT_R5G6B5_UNORM_PACK16:
	case VK_FORMAT_B5G5R5A1_UNORM_PACK16:
	case VK_FORMAT_B5G6R5_UNORM_PACK16:
	case VK_FORMAT_A1R5G5B5_UNORM_PACK16:
		return 16;
	case VK_FORMAT_D24_UNORM_S8_UINT:
		return 32;
	case VK_FORMAT_D16_UNORM:
		return 16;
	case VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
		return 4;
	case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
	case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
		return 8;
	case VK_FORMAT_ASTC_4x4_UNORM_BLOCK:
		return 8;
	case VK_FORMAT_BC1_RGBA_UNORM_BLOCK:
		return 4;
	case VK_FORMAT_BC2_UNORM_BLOCK:
	case VK_FORMAT_BC3_UNORM_BLOCK:
	case VK_FORMAT_BC4_UNORM_BLOCK:
	case VK_FORMAT_BC5_UNORM_BLOCK:
	case VK_FORMAT_BC7_UNORM_BLOCK:
		return 8;
	default:
		return 0;
	}
}

static VkFormat DataFormatToVulkan(DataFormat format) {
	switch (format) {
	case DATA_FORMAT_D16: return VK_FORMAT_D16_UNORM;
	case DATA_FORMAT_D16_S8: return VK_FORMAT_D16_UNORM_S8_UINT;
	case DATA_FORMAT_D24_S8: return VK_FORMAT_D24_UNORM_S8_UINT;
	case DATA_FORMAT_D32F: return VK_FORMAT_D32_SFLOAT;
	case DATA_FORMAT_D32F_S8: return VK_FORMAT_D32_SFLOAT_S8_UINT;
	case DATA_FORMAT_S8: return VK_FORMAT_S8_UINT;

	case DATA_FORMAT_R16_UNORM: return VK_FORMAT_R16_UNORM;

	case DATA_FORMAT_R16_FLOAT: return VK_FORMAT_R16_SFLOAT;
	case DATA_FORMAT_R16G16_FLOAT: return VK_FORMAT_R16G16_SFLOAT;
	case DATA_FORMAT_R16G16B16A16_FLOAT: return VK_FORMAT_R16G16B16A16_SFLOAT;
	case DATA_FORMAT_R8_UNORM: return VK_FORMAT_R8_UNORM;
	case DATA_FORMAT_R8G8_UNORM: return VK_FORMAT_R8G8_UNORM;
	case DATA_FORMAT_R8G8B8_UNORM: return VK_FORMAT_R8G8B8_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
	case DATA_FORMAT_R4G4_UNORM_PACK8: return VK_FORMAT_R4G4_UNORM_PACK8;

	// Note: A4R4G4B4_UNORM_PACK16 is not supported.
	case DATA_FORMAT_R4G4B4A4_UNORM_PACK16: return VK_FORMAT_R4G4B4A4_UNORM_PACK16;
	case DATA_FORMAT_B4G4R4A4_UNORM_PACK16: return VK_FORMAT_B4G4R4A4_UNORM_PACK16;
	case DATA_FORMAT_R5G5B5A1_UNORM_PACK16: return VK_FORMAT_R5G5B5A1_UNORM_PACK16;
	case DATA_FORMAT_B5G5R5A1_UNORM_PACK16: return VK_FORMAT_B5G5R5A1_UNORM_PACK16;
	case DATA_FORMAT_R5G6B5_UNORM_PACK16: return VK_FORMAT_R5G6B5_UNORM_PACK16;
	case DATA_FORMAT_B5G6R5_UNORM_PACK16: return VK_FORMAT_B5G6R5_UNORM_PACK16;
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: return VK_FORMAT_A1R5G5B5_UNORM_PACK16;

	case DATA_FORMAT_R32_FLOAT: return VK_FORMAT_R32_SFLOAT;
	case DATA_FORMAT_R32G32_FLOAT: return VK_FORMAT_R32G32_SFLOAT;
	case DATA_FORMAT_R32G32B32_FLOAT: return VK_FORMAT_R32G32B32_SFLOAT;
	case DATA_FORMAT_R32G32B32A32_FLOAT: return VK_FORMAT_R32G32B32A32_SFLOAT;

	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK: return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
	case DATA_FORMAT_BC2_UNORM_BLOCK: return VK_FORMAT_BC2_UNORM_BLOCK;
	case DATA_FORMAT_BC3_UNORM_BLOCK: return VK_FORMAT_BC3_UNORM_BLOCK;
	case DATA_FORMAT_BC4_UNORM_BLOCK: return VK_FORMAT_BC4_UNORM_BLOCK;
	case DATA_FORMAT_BC5_UNORM_BLOCK: return VK_FORMAT_BC5_UNORM_BLOCK;
	case DATA_FORMAT_BC7_UNORM_BLOCK: return VK_FORMAT_BC7_UNORM_BLOCK;

	case DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK: return VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;
	case DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK: return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
	case DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK: return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;

	case DATA_FORMAT_ASTC_4x4_UNORM_BLOCK: return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;

	default:
		return VK_FORMAT_UNDEFINED;
	}
}

static inline VkSamplerAddressMode AddressModeToVulkan(DrawWrap mode) {
	switch (mode) {
	case DRAW_WRAP_CLAMP_TO_BORDER: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
	case DRAW_WRAP_CLAMP_TO_EDGE: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	case DRAW_WRAP_REPEAT_MIRROR: return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
	default:
	case DRAW_WRAP_REPEAT: return VK_SAMPLER_ADDRESS_MODE_REPEAT;
	}
}

VulkanTexture *VKContext::GetNullTexture() {
	if (!nullTexture_) {
		VkCommandBuffer cmdInit = renderManager_.GetInitCmd();
		nullTexture_ = new VulkanTexture(vulkan_, "Null");
		int w = 8;
		int h = 8;
		VulkanBarrierBatch barrier;
		nullTexture_->CreateDirect(w, h, 1, 1, VK_FORMAT_A8B8G8R8_UNORM_PACK32, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
			VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &barrier);
		barrier.Flush(cmdInit);
		uint32_t bindOffset;
		VkBuffer bindBuf;
		uint32_t *data = (uint32_t *)push_->Allocate(w * h * 4, 4, &bindBuf, &bindOffset);
		for (int y = 0; y < h; y++) {
			for (int x = 0; x < w; x++) {
				// data[y*w + x] = ((x ^ y) & 1) ? 0xFF808080 : 0xFF000000;   // gray/black checkerboard
				data[y*w + x] = 0;  // black
			}
		}
		TextureCopyBatch batch;
		nullTexture_->CopyBufferToMipLevel(cmdInit, &batch, 0, w, h, 0, bindBuf, bindOffset, w);
		nullTexture_->FinishCopyBatch(cmdInit, &batch);
		nullTexture_->EndCreate(cmdInit, false, VK_PIPELINE_STAGE_TRANSFER_BIT);
	}
	return nullTexture_;
}

struct VKSamplerState : DrawClass<VKSamplerState, DrawSampler> {
	VKSamplerState(VulkanContext *vulkan, const SamplerStateDesc &desc) : vulkan_(vulkan) {
		VkSamplerCreateInfo s = { VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
		s.addressModeU = AddressModeToVulkan(desc.wrapU);
		s.addressModeV = AddressModeToVulkan(desc.wrapV);
		s.addressModeW = AddressModeToVulkan(desc.wrapW);
		s.anisotropyEnable = desc.maxAniso > 1.0f;
		s.maxAnisotropy = desc.maxAniso;
		s.magFilter = desc.magFilter == DRAW_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
		s.minFilter = desc.minFilter == DRAW_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
		s.mipmapMode = desc.mipFilter == DRAW_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
		s.maxLod = VK_LOD_CLAMP_NONE;
		VkResult res = vkCreateSampler(vulkan_->GetDevice(), &s, nullptr, &sampler_);
	}
	~VKSamplerState() {
		vulkan_->Delete().QueueDeleteSampler(sampler_);
	}

	VkSampler GetSampler() { return sampler_; }

private:
	VulkanContext *vulkan_;
	VkSampler sampler_;
};

DrawSampler *VKContext::CreateSamplerState(const SamplerStateDesc &desc) {
	return new VKSamplerState(vulkan_, desc);
}

void VKContext::BindSamplerState(int slot, DrawSampler *sampler) {
	boundSamplers_[slot] = (VKSamplerState *)sampler;
}

enum class TextureState {
	UNINITIALIZED,
	STAGED,
	INITIALIZED,
	PENDING_DESTRUCTION,
};

bool VKTexture::Create(VkCommandBuffer cmd, VulkanBarrierBatch *postBarriers, VulkanPushPool *pushBuffer, const TextureDesc &desc) {
	// Zero-sized textures not allowed.
	if (desc.width * desc.height * desc.depth <= 0) {
		ERROR_LOG(Log::G3D,  "Bad texture dimensions %dx%dx%d", desc.width, desc.height, desc.depth);
		return false;
	}
	_dbg_assert_(pushBuffer);
	_dbg_assert_(desc.tag != nullptr);
	_dbg_assert_(desc.mipLevels > 0);
	_dbg_assert_(desc.format != DATA_FORMAT_UNDEFINED);
	// _dbg_assert_(desc.type == DRAW_TEX_LINEAR2D);
	this->format = desc.format;
	mipLevels_ = desc.mipLevels;
	this->width = desc.width;
	this->height = desc.height;
	this->depth = desc.depth;
	vkTex_ = new VulkanTexture(vulkan_, desc.tag);
	VkFormat vulkanFormat = DataFormatToVulkan(this->format);
	int usageBits = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	if (mipLevels_ > desc.numInitData) {
		// Gonna have to generate some, which requires TRANSFER_SRC
		usageBits |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	}

	static const VkComponentMapping r8AsAlpha[4] = { {VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R} };
	static const VkComponentMapping r8AsColor[4] = { {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE} };
	static const VkComponentMapping r8AsPremulAlpha[4] = { {VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R} };

	const VkComponentMapping *swizzle = nullptr;
	switch (desc.swizzle) {
	case DRAW_SWIZZLE_R8_AS_ALPHA: swizzle = r8AsAlpha; break;
	case DRAW_SWIZZLE_R8_AS_GRAYSCALE: swizzle = r8AsColor; break;
	case DRAW_SWIZZLE_R8_AS_PREMUL_ALPHA: swizzle = r8AsPremulAlpha; break;
	case DRAW_SWIZZLE_DEFAULT:
		break;
	}
	VulkanBarrierBatch barrier;
	if (!vkTex_->CreateDirect(this->width, this->height, 1, mipLevels_, vulkanFormat, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, usageBits, &barrier, swizzle)) {
		ERROR_LOG(Log::G3D,  "Failed to create VKTexture: %dx%dx%d fmt %s, %d levels, tag '%s'", this->width, this->height, this->depth, VulkanFormatToString(vulkanFormat), mipLevels_, desc.tag);
		return false;
	}
	barrier.Flush(cmd);
	VkImageLayout layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
	if (desc.numInitData) {
		UpdateInternal(cmd, pushBuffer, desc.initData, desc.initDataCallback, desc.initDataUser, desc.numInitData);
		// Generate the rest of the mips automatically.
		if (desc.numInitData < mipLevels_) {
			vkTex_->GenerateMips(cmd, desc.numInitData, false);
			layout = VK_IMAGE_LAYOUT_GENERAL;
		}
	}
	vkTex_->EndCreate(cmd, false, VK_PIPELINE_STAGE_TRANSFER_BIT, layout);
	return true;
}

void VKTexture::Update(VkCommandBuffer cmd, VulkanBarrierBatch *postBarriers, VulkanPushPool *pushBuffer, const uint8_t * const *data, TextureCallback initDataCallback, void *user, int numLevels) {
	// Before we can use UpdateInternal, we need to transition the image to the same state as after CreateDirect,
	// making it ready for writing.
	vkTex_->PrepareForTransferDst(cmd, numLevels);
	UpdateInternal(cmd, pushBuffer, data, initDataCallback, user, numLevels);
	vkTex_->RestoreAfterTransferDst(numLevels, postBarriers);
}

void VKTexture::UpdateInternal(VkCommandBuffer cmd, VulkanPushPool *pushBuffer, const uint8_t * const *data, TextureCallback initDataCallback, void *user, int numLevels) {
	int w = this->width;
	int h = this->height;
	int d = this->depth;
	VkFormat vulkanFormat = DataFormatToVulkan(this->format);
	int bpp = GetBpp(vulkanFormat);
	_dbg_assert_(bpp != 0);
	int bytesPerPixel = bpp / 8;
	TextureCopyBatch batch;
	batch.reserve(numLevels);
	for (int i = 0; i < numLevels; i++) {
		uint32_t offset;
		VkBuffer buf;
		size_t size = w * h * d * bytesPerPixel;
		uint8_t *dest = (uint8_t *)pushBuffer->Allocate(size, 16, &buf, &offset);
		if (initDataCallback) {
			if (!initDataCallback(user, dest, data[i], w, h, d, w * bytesPerPixel, h * w * bytesPerPixel)) {
				memcpy(dest, data[i], size);
			}
		} else {
			memcpy(dest, data[i], size);
		}
		vkTex_->CopyBufferToMipLevel(cmd, &batch, i, w, h, 0, buf, offset, w);
		w = (w + 1) / 2;
		h = (h + 1) / 2;
		d = (d + 1) / 2;
	}
	vkTex_->FinishCopyBatch(cmd, &batch);
}

static DataFormat DataFormatFromVulkanDepth(VkFormat fmt) {
	switch (fmt) {
	case VK_FORMAT_D24_UNORM_S8_UINT:
		return DATA_FORMAT_D24_S8;
	case VK_FORMAT_D16_UNORM:
		return DATA_FORMAT_D16;
	case VK_FORMAT_D32_SFLOAT:
		return DATA_FORMAT_D32F;
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
		return DATA_FORMAT_D32F_S8;
	case VK_FORMAT_D16_UNORM_S8_UINT:
		return DATA_FORMAT_D16_S8;
	default:
		break;
	}

	return DATA_FORMAT_UNDEFINED;
}

static draw_ops_t vk_ops;

static inline VKContext *VKSelf(DrawContext *draw) { return static_cast<VKContext *>(draw); }

static void FillOps() {
	DrawContextOps<VKContext>::Fill(&vk_ops);
	vk_ops.invalidate_framebuffer = [](DrawContext *draw, FBInvalidationStage stage, int aspects) { VKSelf(draw)->InvalidateFramebuffer(stage, aspects); };
	vk_ops.draws_held = [](DrawContext *draw) { return VKSelf(draw)->DrawsHeld(); };
	vk_ops.pipelines_pending = [](DrawContext *draw) { return VKSelf(draw)->PipelinesPending(); };
	vk_ops.stop_threads = [](DrawContext *draw) { VKSelf(draw)->StopThreads(); };
	vk_ops.start_threads = [](DrawContext *draw) { VKSelf(draw)->StartThreads(); };
	vk_ops.video_import = [](DrawContext *) { return true; };
	vk_ops.video_begin_access = [](DrawContext *draw) { return VKSelf(draw)->BeginVideoMemoryAccess(); };
	vk_ops.video_end_access = [](DrawContext *draw, bool temporaryFrame) { VKSelf(draw)->EndVideoMemoryAccess(temporaryFrame); };
	vk_ops.video_import_frame = [](DrawContext *draw, const video_hw_frame *frame) { return VKSelf(draw)->ImportVideoFrame(*frame); };
	vk_ops.video_read = [](DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride) { return VKSelf(draw)->ReadVideoTexture(texture, pixels, stride); };
	vk_ops.video_read_planes = [](DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride) { return VKSelf(draw)->ReadVideoPlanes(texture, pixels, stride); };
	vk_ops.video_defer_close = [](DrawContext *draw, void (*close)(void *), void *decoder) { return VKSelf(draw)->DeferVideoDecoderClose(close, decoder); };
}

VKContext::VKContext(VulkanContext *vulkan, bool useRenderThread)
	: DrawContext(), vulkan_(vulkan), renderManager_(vulkan, useRenderThread) {
	FillOps();
	ops = &vk_ops;
	shader_language_init(&shaderLanguageDesc, GLSL_VULKAN);

	caps.fragmentShaderFullPrecisionFloat = true;
	caps.anisoSupported = vulkan->GetDeviceFeatures().enabled.standard.samplerAnisotropy != 0;
	caps.dualSourceBlend = vulkan->GetDeviceFeatures().enabled.standard.dualSrcBlend != 0;
	caps.depthClampSupported = vulkan->GetDeviceFeatures().enabled.standard.depthClamp != 0;

	caps.maxTextureSize = vulkan->GetPhysicalDeviceProperties().properties.limits.maxImageDimension2D;
	if (vulkan->GetDeviceFeatures().enabled.standard.shaderClipDistance) {
		caps.maxClipDistances = vulkan->GetPhysicalDeviceProperties().properties.limits.maxClipDistances;
	}
	if (vulkan->GetDeviceFeatures().enabled.standard.shaderCullDistance) {
		caps.maxCullDistances = vulkan->GetPhysicalDeviceProperties().properties.limits.maxCullDistances;
	}

	caps.framebufferBlitSupported = true;
	caps.framebufferCopySupported = true;
	caps.framebufferDepthBlitSupported = vulkan->GetDeviceInfo().canBlitToPreferredDepthStencilFormat;
	caps.framebufferStencilBlitSupported = caps.framebufferDepthBlitSupported;
	caps.framebufferSeparateDepthCopySupported = true;   // Will pretty much always be the case.
	// This doesn't affect what depth/stencil format is actually used, see VulkanQueueRunner.
	caps.preferredDepthBufferFormat = DataFormatFromVulkanDepth(vulkan->GetDeviceInfo().preferredDepthStencilFormat);
	caps.texture3DSupported = true;
	caps.textureDepthSupported = true;
	caps.fragmentShaderDepthWriteSupported = true;
	caps.fragmentShaderStencilWriteSupported = vulkan->Extensions().EXT_shader_stencil_export;
	caps.blendMinMaxSupported = true;
	caps.logicOpSupported = vulkan->GetDeviceFeatures().enabled.standard.logicOp != 0;
	caps.samplerLodControl = true;

	// Note that it must also be enabled on the pipelines (which we do).
	caps.provokingVertexLast = vulkan->GetDeviceFeatures().enabled.provokingVertex.provokingVertexLast;

	const auto &limits = vulkan->GetPhysicalDeviceProperties().properties.limits;

	auto deviceProps = vulkan->GetPhysicalDeviceProperties(vulkan_->GetCurrentPhysicalDeviceIndex()).properties;

	switch (deviceProps.vendorID) {
	case VULKAN_VENDOR_AMD: caps.vendor = DRAW_VENDOR_AMD; break;
	case VULKAN_VENDOR_ARM: caps.vendor = DRAW_VENDOR_ARM; break;
	case VULKAN_VENDOR_IMGTEC: caps.vendor = DRAW_VENDOR_IMGTEC; break;
	case VULKAN_VENDOR_NVIDIA: caps.vendor = DRAW_VENDOR_NVIDIA; break;
	case VULKAN_VENDOR_QUALCOMM: caps.vendor = DRAW_VENDOR_QUALCOMM; break;
	case VULKAN_VENDOR_INTEL: caps.vendor = DRAW_VENDOR_INTEL; break;
	case VULKAN_VENDOR_APPLE: caps.vendor = DRAW_VENDOR_APPLE; break;
	case VULKAN_VENDOR_MESA: caps.vendor = DRAW_VENDOR_MESA; break;
	default:
		WARN_LOG(Log::G3D, "Unknown vendor ID %08x", deviceProps.vendorID);
		caps.vendor = DRAW_VENDOR_UNKNOWN;
		break;
	}

	if (caps.vendor == DRAW_VENDOR_IMGTEC) {
		// Enable some things that cut down pipeline counts but may have other costs.
		caps.verySlowShaderCompiler = true;
	}

	// VkSampleCountFlagBits is arranged correctly for our purposes.
	// Only support MSAA levels that have support for all three of color, depth, stencil.

	bool multisampleAllowed = true;
	bool turnip = false;


    if (caps.vendor == DRAW_VENDOR_QUALCOMM) {
		turnip = containsNoCase(deviceProps.deviceName, "turnip");

		if (deviceProps.deviceID < 0x6000000) { // On sub 6xx series GPUs, disallow multisample.
			INFO_LOG(Log::G3D, "Multisampling was disabled due to old driver version (Adreno)");
			multisampleAllowed = false;
		}

		// Adreno 5xx devices, all known driver versions, fail to discard stencil when depth write is off.
		// See: https://github.com/hrydgard/ppsspp/pull/11684
		if (deviceProps.deviceID >= 0x05000000 && deviceProps.deviceID < 0x06000000) {
			if (deviceProps.driverVersion < 0x80180000) {
				bugs |= GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_ADRENO;
			}
		}
		// Color write mask not masking write in certain scenarios with a depth test, see #10421.
		// Known still present on driver 0x80180000 and Adreno 5xx (possibly more.)
		// Known working on driver 0x801EA000 and Adreno 620.
		if (!turnip && (deviceProps.driverVersion < 0x801EA000 || deviceProps.deviceID < 0x06000000))
			bugs |= GPU_BUG_COLORWRITEMASK_BROKEN_WITH_DEPTHTEST;

		// Trying to follow all the rules in https://registry.khronos.org/vulkan/specs/1.3/html/vkspec.html#synchronization-pipeline-barriers-subpass-self-dependencies
		// and https://registry.khronos.org/vulkan/specs/1.3/html/vkspec.html#renderpass-feedbackloop, but still it doesn't
		// quite work - artifacts on triangle boundaries on Adreno.
		bugs |= GPU_BUG_SUBPASS_FEEDBACK_BROKEN;
	} else if (caps.vendor == DRAW_VENDOR_AMD) {
		// See issue #10074, and also #10065 (AMD) and #10109 for the choice of the driver version to check for.
		if (deviceProps.driverVersion < 0x00407000) {
			bugs |= GPU_BUG_DUAL_SOURCE_BLENDING_BROKEN;
		}
	} else if (caps.vendor == DRAW_VENDOR_INTEL) {
		// Workaround for Intel driver bug. TODO: Re-enable after some driver version
		bugs |= GPU_BUG_DUAL_SOURCE_BLENDING_BROKEN;
	} else if (caps.vendor == DRAW_VENDOR_ARM) {
		// Really old Vulkan drivers for Mali didn't have proper versions. We try to detect that (can't be 100% but pretty good).
		bool isOldVersion = IsHashMaliDriverVersion(deviceProps);

		int majorVersion = VK_API_VERSION_MAJOR(deviceProps.driverVersion);

		// These GPUs (up to some certain hardware version?) have a bug where draws where gl_Position.w == .z
		// corrupt the depth buffer. This is easily worked around by simply scaling Z down a tiny bit when this case
		// is detected. See: https://github.com/hrydgard/ppsspp/issues/11937
		bugs |= GPU_BUG_EQUAL_WZ_CORRUPTS_DEPTH;

		// Nearly identical to the the Adreno bug, see #13833 (Midnight Club map broken) and other issues.
		// It has the additional caveat that combining depth writes with NEVER depth tests crashes the driver.
		// Reported fixed in major version 40 - let's add a check once confirmed.
		bugs |= GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_MALI;

		// This started in driver 31 or 32, fixed in 40 - let's add a check once confirmed.
		if (majorVersion >= 32) {
			bugs |= GPU_BUG_MALI_CONSTANT_LOAD_BUG;  // See issue #15661
		}

		if (deviceProps.driverVersion == 0xaa9c4b29) {
			bugs |= GPU_BUG_EMPTY_RENDERPASS_BROKEN_MALI;
		}

		// Attempt to workaround #17386
		if (isOldVersion) {
			if (!strcmp(deviceProps.deviceName, "Mali-T880") ||
				!strcmp(deviceProps.deviceName, "Mali-T860") ||
				!strcmp(deviceProps.deviceName, "Mali-T830")) {
				bugs |= GPU_BUG_UNIFORM_INDEXING_BROKEN;
			}
		}

		if (isOldVersion) {
			// Very rough heuristic.
			multisampleAllowed = false;
		}
	} else if (caps.vendor == DRAW_VENDOR_IMGTEC) {
		// Not sure about driver versions, so let's just ban, impact is tiny.
		bugs |= GPU_BUG_PVR_BAD_16BIT_TEXFORMATS;
	}

	if (!vulkan->Extensions().KHR_depth_stencil_resolve) {
		INFO_LOG(Log::G3D, "KHR_depth_stencil_resolve not supported, disabling multisampling");
		multisampleAllowed = false;
	}

	if (!vulkan->Extensions().KHR_create_renderpass2) {
		WARN_LOG(Log::G3D, "KHR_create_renderpass2 not supported, disabling multisampling");
		multisampleAllowed = false;
	} else {
		// This is hit using a replacement adreno driver, "EggNS mesa skyport".
		// _dbg_assert_(vkCreateRenderPass2 != nullptr);
	}

	// We limit multisampling functionality to reasonably recent and known-good tiling GPUs.
	if (multisampleAllowed) {
		// Check for depth stencil resolve. Without it, depth textures won't work, and we don't want that mess
		// of compatibility reports, so we'll just disable multisampling in this case for now.
		// There are potential workarounds for devices that don't support it, but those are nearly non-existent now.
		const auto &resolveProperties = vulkan->GetPhysicalDeviceProperties().depthStencilResolve;
		if (((resolveProperties.supportedDepthResolveModes & resolveProperties.supportedStencilResolveModes) & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT) != 0) {
			caps.multiSampleLevelsMask = (limits.framebufferColorSampleCounts & limits.framebufferDepthSampleCounts & limits.framebufferStencilSampleCounts);
			INFO_LOG(Log::G3D, "Multisample levels mask: %d", caps.multiSampleLevelsMask);
		} else {
			INFO_LOG(Log::G3D, "Not enough depth/stencil resolve modes supported, disabling multisampling. Color: %d Depth: %d Stencil: %d",
				limits.framebufferColorSampleCounts, limits.framebufferDepthSampleCounts, limits.framebufferStencilSampleCounts);
			caps.multiSampleLevelsMask = 1;
		}
	} else {
		caps.multiSampleLevelsMask = 1;
	}

	// Vulkan can support this through input attachments and various extensions, but not worth
	// the trouble.
	caps.framebufferFetchSupported = false;

	device_ = vulkan->GetDevice();

	VkBufferUsageFlags usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	push_ = new VulkanPushPool(vulkan_, "pushBuffer", 4 * 1024 * 1024, 32, usage);

	// binding 0 - uniform data
	// binding 1 - combined sampler/image 0
	// binding 2 - combined sampler/image 1
	// ...etc
	BindingType bindings[MAX_BOUND_TEXTURES + 1];
	bindings[0] = BindingType::UNIFORM_BUFFER_DYNAMIC_ALL;
	for (int i = 0; i < MAX_BOUND_TEXTURES; ++i) {
		bindings[1 + i] = BindingType::COMBINED_IMAGE_SAMPLER;
	}
	pipelineLayout_ = renderManager_.CreatePipelineLayout(bindings, ARRAY_SIZE(bindings), "thin3d_layout");

	VkPipelineCacheCreateInfo pc{ VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO };
	VkResult res = vkCreatePipelineCache(vulkan_->GetDevice(), &pc, nullptr, &pipelineCache_);
}

VKContext::~VKContext() {
	draw_destroy_presets(this);

	delete nullTexture_;
	push_->Destroy();
	delete push_;
	renderManager_.DestroyPipelineLayout(pipelineLayout_);
	vulkan_->Delete().QueueDeletePipelineCache(pipelineCache_);
}

void VKContext::BeginFrame() {
	renderManager_.BeginFrame();
	push_->BeginFrame();
}

void VKContext::EndFrame() {
	// Do all the work to submit the command buffers etc.
	renderManager_.Finish();
	// Unbind stuff, to avoid accidentally relying on it across frames (and provide some protection against forgotten unbinds of deleted things).
	Invalidate();
}

void VKContext::Present() {
	renderManager_.Present();
	frameCount++;
}

void VKContext::Invalidate() {
	curPipeline_ = nullptr;

	for (auto &view : boundImageView_) {
		view = VK_NULL_HANDLE;
	}
	for (auto &sampler : boundSamplers_) {
		sampler = nullptr;
	}
	for (auto &texture : boundTextures_) {
		texture = nullptr;
	}
}

void VKContext::BindDescriptors(VkBuffer buf, PackedDescriptor descriptors[4]) {
	descriptors[0].buffer.buffer = buf;
	descriptors[0].buffer.offset = 0;  // dynamic
	descriptors[0].buffer.range = curPipeline_->GetUBOSize();

	for (int i = 0; i < MAX_BOUND_TEXTURES; ++i) {
		VkImageView view;
		VkSampler sampler;
		if (boundTextures_[i]) {
			view = boundTextureArray_[i] ? boundTextures_[i]->GetImageArrayView() : boundTextures_[i]->GetImageView();
		} else {
			view = boundImageView_[i];
		}
		sampler = boundSamplers_[i] ? boundSamplers_[i]->GetSampler() : VK_NULL_HANDLE;

		if (view && sampler) {
			descriptors[i + 1].image.view = view;
			descriptors[i + 1].image.sampler = sampler;
		} else {
			descriptors[i + 1].image.view = VK_NULL_HANDLE;
			descriptors[i + 1].image.sampler = VK_NULL_HANDLE;
		}
	}
}

static inline void CopySide(VkStencilOpState &dest, const StencilSetup &src) {
	dest.compareOp = compToVK[(int)src.compareOp];
	dest.failOp = stencilOpToVK[(int)src.failOp];
	dest.passOp = stencilOpToVK[(int)src.passOp];
	dest.depthFailOp = stencilOpToVK[(int)src.depthFailOp];
}

DrawPipeline *VKContext::CreateGraphicsPipeline(const PipelineDesc &desc, const char *tag) {
	PipelineFlags pipelineFlags = (PipelineFlags)0;
	if (!desc.vs || !desc.fs) {
		ERROR_LOG(Log::G3D, "Null shader in pipeline creation");
		return nullptr;
	}
	if (desc.depthStencil.depthTestEnabled || desc.depthStencil.stencilEnabled) {
		pipelineFlags |= PipelineFlags::USES_DEPTH_STENCIL;
	}
	// TODO: We need code to set USES_BLEND_CONSTANT here too, if we're ever gonna use those in thin3d code.

	VKPipeline *pipeline = new VKPipeline(vulkan_, desc.uniformDesc ? desc.uniformDesc->uniformBufferSize : 16 * sizeof(float), pipelineFlags, tag);

	VKRGraphicsPipelineDesc &gDesc = *pipeline->vkrDesc;

	pipeline->vs = (VKShaderModule *)desc.vs;
	pipeline->fs = (VKShaderModule *)desc.fs;
	pipeline->vs->AddRef();
	pipeline->fs->AddRef();
	gDesc.vertexShader = pipeline->vs->Get();
	gDesc.fragmentShader = pipeline->fs->Get();

	const InputLayoutDesc &input = *desc.inputLayout;
	pipeline->stride = input.stride;
	gDesc.ibd.binding = 0;
	gDesc.ibd.stride = input.stride;
	gDesc.ibd.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	for (int i = 0; i < input.numAttributes; i++) {
		gDesc.attrs[i].binding = 0;
		gDesc.attrs[i].format = DataFormatToVulkan(input.attributes[i].format);
		gDesc.attrs[i].location = input.attributes[i].location;
		gDesc.attrs[i].offset = input.attributes[i].offset;
	}
	gDesc.vis.vertexAttributeDescriptionCount = input.numAttributes;
	gDesc.vis.vertexBindingDescriptionCount = 1;
	gDesc.vis.pVertexBindingDescriptions = &gDesc.ibd;
	gDesc.vis.pVertexAttributeDescriptions = gDesc.attrs;

	const BlendStateDesc &blend = desc.blend;
	gDesc.blend0.blendEnable = blend.enabled;
	gDesc.blend0.colorBlendOp = blendEqToVk[(int)blend.eqCol];
	gDesc.blend0.alphaBlendOp = blendEqToVk[(int)blend.eqAlpha];
	gDesc.blend0.colorWriteMask = blend.colorMask;
	gDesc.blend0.dstAlphaBlendFactor = blendFactorToVk[(int)blend.dstAlpha];
	gDesc.blend0.dstColorBlendFactor = blendFactorToVk[(int)blend.dstCol];
	gDesc.blend0.srcAlphaBlendFactor = blendFactorToVk[(int)blend.srcAlpha];
	gDesc.blend0.srcColorBlendFactor = blendFactorToVk[(int)blend.srcCol];
	gDesc.cbs.attachmentCount = 1;
	gDesc.cbs.logicOp = logicOpToVK[(int)blend.logicOp];
	gDesc.cbs.logicOpEnable = blend.logicEnabled;
	gDesc.cbs.pAttachments = &gDesc.blend0;

	gDesc.dss.depthCompareOp = compToVK[(int)desc.depthStencil.depthCompare];
	gDesc.dss.depthTestEnable = desc.depthStencil.depthTestEnabled;
	gDesc.dss.depthWriteEnable = desc.depthStencil.depthWriteEnabled;
	gDesc.dss.stencilTestEnable = desc.depthStencil.stencilEnabled;
	gDesc.dss.depthBoundsTestEnable = false;
	if (desc.depthStencil.stencilEnabled) {
		CopySide(gDesc.dss.front, desc.depthStencil.stencil);
		CopySide(gDesc.dss.back, desc.depthStencil.stencil);
	}

	gDesc.topology = primToVK[(int)desc.prim];

	// We treat the three stencil states as a unit in other places, so let's do that here too.
	const VkDynamicState dynamics[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK, VK_DYNAMIC_STATE_STENCIL_REFERENCE, VK_DYNAMIC_STATE_STENCIL_WRITE_MASK };
	gDesc.ds.dynamicStateCount = desc.depthStencil.stencilEnabled ? ARRAY_SIZE(dynamics) : 2;
	for (size_t i = 0; i < gDesc.ds.dynamicStateCount; i++) {
		gDesc.dynamicStates[i] = dynamics[i];
	}
	gDesc.ds.pDynamicStates = gDesc.dynamicStates;

	gDesc.views.viewportCount = 1;
	gDesc.views.scissorCount = 1;
	gDesc.views.pViewports = nullptr;  // dynamic
	gDesc.views.pScissors = nullptr;  // dynamic

	gDesc.pipelineLayout = pipelineLayout_;

	gDesc.rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	gDesc.rs.cullMode = VK_CULL_MODE_NONE;
	gDesc.rs.polygonMode = VK_POLYGON_MODE_FILL;
	gDesc.rs.lineWidth = 1.0f;

	if (renderManager_.GetVulkanContext()->GetDeviceFeatures().enabled.provokingVertex.provokingVertexLast) {
		ChainStruct(gDesc.rs, &gDesc.rs_provoking);
		gDesc.rs_provoking.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
	}

	// For the backbuffer and for a framebuffer with or without depth: the compile thread
	// makes all three now, so that none is made at the first step that draws with it.
	const u32 variants = (1 << (size_t)RenderPassType::BACKBUFFER) | (1 << (size_t)RenderPassType::DEFAULT) | (1 << (size_t)RenderPassType::HAS_DEPTH);
	pipeline->pipeline = renderManager_.CreateGraphicsPipeline(&gDesc, pipelineFlags, variants, VK_SAMPLE_COUNT_1_BIT, false, tag ? tag : "thin3d");
	_dbg_assert_(pipeline->pipeline);

	if (desc.uniformDesc) {
		pipeline->dynamicUniformSize = (int)desc.uniformDesc->uniformBufferSize;
	}
	if (desc.depthStencil.stencilEnabled) {
		pipeline->usesStencil = true;
	}
	return pipeline;
}

void VKContext::SetScissorRect(int left, int top, int width, int height) {
	renderManager_.SetScissor(left, top, width, height);
}

void VKContext::SetViewport(const DrawViewport &viewport) {
	// Ignore viewports more than the first.
	VkViewport vkViewport;
	vkViewport.x = viewport.TopLeftX;
	vkViewport.y = viewport.TopLeftY;
	vkViewport.width = viewport.Width;
	vkViewport.height = viewport.Height;
	vkViewport.minDepth = viewport.MinDepth;
	vkViewport.maxDepth = viewport.MaxDepth;
	renderManager_.SetViewport(vkViewport);
}

void VKContext::SetStencilParams(uint8_t refValue, uint8_t writeMask, uint8_t compareMask) {
	if (curPipeline_->usesStencil)
		renderManager_.SetStencilParams(writeMask, compareMask, refValue);
	stencilRef_ = refValue;
	stencilWriteMask_ = writeMask;
	stencilCompareMask_ = compareMask;
}

DrawTexture *VKContext::CreateTexture(const TextureDesc &desc) {
	VkCommandBuffer initCmd = renderManager_.GetInitCmd();
	if (!push_ || !initCmd) {
		// Too early! Fail.
		ERROR_LOG(Log::G3D,  "Can't create textures before the first frame has started.");
		return nullptr;
	}
	VKTexture *tex = new VKTexture(vulkan_, desc);
	if (tex->Create(initCmd, &renderManager_.PostInitBarrier(), push_, desc)) {
		return tex;
	} else {
		ERROR_LOG(Log::G3D,  "Failed to create texture");
		tex->Release();
		return nullptr;
	}
}

DrawTexture *VKContext::ImportVideoFrame(const video_hw_frame_t &frame) {
	if (frame.api != VIDEO_HW_API_VULKAN || !frame.width || !frame.height
		|| frame.width > 2048 || frame.height > 2048)
		return nullptr;
	if (!videoSurface_) videoSurface_.reset(new VulkanVideoSurface(vulkan_));
	if (!videoSurface_->Init()) return nullptr;
	auto *image = new VulkanTexture(vulkan_, "Video surface");
	if (!image->CreateDirect(frame.width, frame.height, 1, 1, VK_FORMAT_R8G8B8A8_UNORM,
		VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
		nullptr)) {
		delete image;
		return nullptr;
	}
	auto *original = new VulkanTexture(vulkan_, "Original video planes");
	if (!original->CreateDirect(frame.width, frame.height, 1, 1, VK_FORMAT_R8G8B8A8_UNORM,
		VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, nullptr)) {
		delete original; delete image; return nullptr;
	}
	auto *task = videoSurface_->Prepare(frame, image, original);
	if (!task) { delete original; delete image; return nullptr; }
	TextureDesc desc{};
	desc.width = frame.width; desc.height = frame.height; desc.depth = 1;
	desc.mipLevels = 1; desc.format = DATA_FORMAT_R8G8B8A8_UNORM;
	auto *texture = new VKTexture(vulkan_, desc);
	texture->AdoptVideoImage(image, original);
	renderManager_.QueueGpuCallback(VulkanVideoSurface::Record, VulkanVideoSurface::Dispose, task);
	return texture;
}

bool VKContext::ReadVideoTexture(DrawTexture *texture, uint8_t *pixels, int stride) {
	if (!texture || !pixels) return false;
	auto *image = ((VKTexture *)texture)->VideoImage();
	if (!image || stride < image->GetWidth()) return false;
	const bool temporaryFrame = BeginVideoMemoryAccess();
	renderManager_.CopyImageToMemorySync(image->GetImage(), 0, 0, 0, image->GetWidth(), image->GetHeight(),
		DATA_FORMAT_R8G8B8A8_UNORM, pixels, stride, "Video CPU access");
	EndVideoMemoryAccess(temporaryFrame);
	return true;
}

bool VKContext::ReadVideoPlanes(DrawTexture *texture, uint8_t *pixels, int stride) {
	if (!texture || !pixels) return false;
	auto *image = ((VKTexture *)texture)->VideoPlanes();
	if (!image || stride < image->GetWidth()) return false;
	const bool temporaryFrame = BeginVideoMemoryAccess();
	renderManager_.CopyImageToMemorySync(image->GetImage(), 0, 0, 0, image->GetWidth(), image->GetHeight(),
		DATA_FORMAT_R8G8B8A8_UNORM, pixels, stride, "Video YUV CPU access");
	EndVideoMemoryAccess(temporaryFrame);
	return true;
}

bool VKContext::DeferVideoDecoderClose(void (*close)(void *), void *decoder) {
	if (!close || !decoder) return false;
	vulkan_->Delete().QueueCallback([close, decoder](VulkanContext *) { close(decoder); });
	return true;
}

void VKContext::UpdateTextureLevels(DrawTexture *texture, const uint8_t *const *data, TextureCallback initDataCallback, void *user, int numLevels) {
	VkCommandBuffer initCmd = renderManager_.GetInitCmd();
	if (!push_ || !initCmd) {
		// Too early! Fail.
		ERROR_LOG(Log::G3D, "Can't create textures before the first frame has started.");
		return;
	}

	VKTexture *tex = (VKTexture *)texture;

	_dbg_assert_(numLevels <= tex->NumLevels());
	tex->Update(initCmd, &renderManager_.PostInitBarrier(), push_, data, initDataCallback, user, numLevels);
}

void VKContext::BindTexture(int slot, DrawTexture *texture, bool array) {
	_dbg_assert_(slot >= 0 && slot < MAX_BOUND_TEXTURES);
	VKTexture *tex = static_cast<VKTexture *>(texture);
	boundTextures_[slot] = tex;
	boundTextureArray_[slot] = array;
	// If a texture is bound, we set these up in BindDescriptors too.
	// But we might need to set the view here anyway so it can be queried using GetNativeObject.
	if (tex)
		boundImageView_[slot] = array ? tex->GetImageArrayView() : tex->GetImageView();
	else
		boundImageView_[slot] = array ? GetNullTexture()->GetImageArrayView() : GetNullTexture()->GetImageView();
}

void VKContext::BindNativeTexture(int sampler, void *nativeTexture) {
	_dbg_assert_(sampler >= 0 && sampler < MAX_BOUND_TEXTURES);
	boundTextures_[sampler] = nullptr;
	boundImageView_[sampler] = (VkImageView)nativeTexture;
}

DrawShader *VKContext::CreateShaderModule(ShaderStage stage, ShaderLanguage language, const uint8_t *data, size_t size, const char *tag) {
	VKShaderModule *shader = new VKShaderModule(stage, tag);
	if (shader->Compile(vulkan_, data, size)) {
		return shader;
	} else {
		ERROR_LOG(Log::G3D, "Failed to compile shader %s:\n%s", tag, (const char *)LineNumberString((const char *)data).c_str());
		shader->Release();
		return nullptr;
	}
}

void VKContext::UpdateDynamicUniformBuffer(const void *ub, size_t size) {
	curPipeline_->SetDynamicUniformData(ub, size);
}

void VKContext::ApplyDynamicState() {
	// TODO: blend constants, stencil, viewports should be here, after bindpipeline..
	if (curPipeline_->usesStencil) {
		renderManager_.SetStencilParams(stencilWriteMask_, stencilCompareMask_, stencilRef_);
	}
}

void VKContext::DrawUP(const void *vdata, int vertexCount) {
	_dbg_assert_(vertexCount >= 0);
	if (vertexCount <= 0) {
		return;
	}

	VkBuffer vulkanVbuf, vulkanUBObuf;
	size_t dataSize = vertexCount * curPipeline_->stride;
	uint32_t vbBindOffset;
	uint8_t *dataPtr = push_->Allocate(dataSize, 4, &vulkanVbuf, &vbBindOffset);
	memcpy(dataPtr, vdata, dataSize);

	uint32_t ubo_offset = (uint32_t)curPipeline_->PushUBO(push_, vulkan_, &vulkanUBObuf);

	BindCurrentPipeline();
	ApplyDynamicState();
	int descSetIndex;
	PackedDescriptor *descriptors = renderManager_.PushDescriptorSet(4, &descSetIndex);
	BindDescriptors(vulkanUBObuf, descriptors);
	renderManager_.Draw(descSetIndex, 1, &ubo_offset, vulkanVbuf, (int)vbBindOffset, vertexCount);
}

void VKContext::BindCurrentPipeline() {
	renderManager_.BindPipeline(curPipeline_->pipeline, curPipeline_->flags, pipelineLayout_);
}

void VKContext::Clear(int aspects, uint32_t colorval, float depthVal, int stencilVal) {
	int mask = 0;
	if (aspects & DRAW_ASPECT_COLOR)
		mask |= VK_IMAGE_ASPECT_COLOR_BIT;
	if (aspects & DRAW_ASPECT_DEPTH)
		mask |= VK_IMAGE_ASPECT_DEPTH_BIT;
	if (aspects & DRAW_ASPECT_STENCIL)
		mask |= VK_IMAGE_ASPECT_STENCIL_BIT;
	renderManager_.Clear(colorval, depthVal, stencilVal, mask);
}

DrawContext *T3DCreateVulkanContext(VulkanContext *vulkan, bool useRenderThread) {
	return new VKContext(vulkan, useRenderThread);
}

uint32_t VKContext::GetDataFormatSupport(DataFormat fmt) const {
	auto iter = dataFormatSupportCache_.find(fmt);
	if (iter != dataFormatSupportCache_.end()) {
		return iter->second;
	}

	VkFormat vulkan_format = DataFormatToVulkan(fmt);
	VkFormatProperties properties;
	vkGetPhysicalDeviceFormatProperties(vulkan_->GetCurrentPhysicalDevice(), vulkan_format, &properties);
	uint32_t flags = 0;
	if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) {
		flags |= FMT_RENDERTARGET;
	}
	if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
		flags |= FMT_DEPTHSTENCIL;
	}
	if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) {
		flags |= FMT_TEXTURE;
	}
	if (properties.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT) {
		flags |= FMT_INPUTLAYOUT;
	}
	if ((properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_SRC_BIT) && (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_BLIT_DST_BIT)) {
		flags |= FMT_BLIT;
	}
	if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT) {
		flags |= FMT_STORAGE_IMAGE;
	}
	dataFormatSupportCache_[fmt] = flags;
	return flags;
}

// A VKFramebuffer is a VkFramebuffer (note caps difference) plus all the textures it owns.
// It also has a reference to the command buffer that it was last rendered to with.
// If it needs to be transitioned, and the frame number matches, use it, otherwise
// use this frame's init command buffer.
struct VKFramebuffer : DrawClass<VKFramebuffer, DrawFramebuffer> {
	VKFramebuffer(VKRFramebuffer *fb, int multiSampleLevel) : buf_(fb) {
		this->width = fb->width;
		this->height = fb->height;
		this->layers = fb->numLayers;
		this->multiSampleLevel = multiSampleLevel;
	}
	~VKFramebuffer() {
		buf_->Vulkan()->Delete().QueueCallback([buf = buf_](VulkanContext *vulkan) {
			delete buf;
		});
		buf_ = nullptr;
	}
	VKRFramebuffer *GetFB() const { return buf_; }
private:
	VKRFramebuffer *buf_;
};

DrawFramebuffer *VKContext::CreateFramebuffer(const FramebufferDesc &desc) {

	VKRFramebuffer *vkrfb = new VKRFramebuffer(vulkan_, &renderManager_.PostInitBarrier(), desc.width, desc.height, desc.numLayers, desc.multiSampleLevel, desc.z_stencil, desc.tag);
	return new VKFramebuffer(vkrfb, desc.multiSampleLevel);
}

void VKContext::CopyFramebufferImage(DrawFramebuffer *srcfb, int x, int y, DrawFramebuffer *dstfb, int dstX, int dstY, int width, int height, int aspects, const char *tag) {
	VKFramebuffer *src = (VKFramebuffer *)srcfb;
	VKFramebuffer *dst = (VKFramebuffer *)dstfb;

	int aspectMask = 0;
	if (aspects & DRAW_ASPECT_COLOR) aspectMask |= VK_IMAGE_ASPECT_COLOR_BIT;
	if (aspects & DRAW_ASPECT_DEPTH) aspectMask |= VK_IMAGE_ASPECT_DEPTH_BIT;
	if (aspects & DRAW_ASPECT_STENCIL) aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;

	renderManager_.CopyFramebuffer(src->GetFB(), VkRect2D{ {x, y}, {(uint32_t)width, (uint32_t)height } }, dst->GetFB(), VkOffset2D{ dstX, dstY }, aspectMask, tag);
}

bool VKContext::BlitFramebuffer(DrawFramebuffer *srcfb, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dstfb, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag) {
	VKFramebuffer *src = (VKFramebuffer *)srcfb;
	VKFramebuffer *dst = (VKFramebuffer *)dstfb;

	int aspectMask = 0;
	if (aspects & DRAW_ASPECT_COLOR) aspectMask |= VK_IMAGE_ASPECT_COLOR_BIT;
	if (aspects & DRAW_ASPECT_DEPTH) aspectMask |= VK_IMAGE_ASPECT_DEPTH_BIT;
	if (aspects & DRAW_ASPECT_STENCIL) aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;

	renderManager_.BlitFramebuffer(src->GetFB(), VkRect2D{ {srcX1, srcY1}, {(uint32_t)(srcX2 - srcX1), (uint32_t)(srcY2 - srcY1) } }, dst->GetFB(), VkRect2D{ {dstX1, dstY1}, {(uint32_t)(dstX2 - dstX1), (uint32_t)(dstY2 - dstY1) } }, aspectMask, filter == FB_BLIT_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST, tag);
	return true;
}

bool VKContext::CopyFramebufferToMemory(DrawFramebuffer *srcfb, int aspects, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag) {
	VKFramebuffer *src = (VKFramebuffer *)srcfb;
	if (!src) {
		// There is no backbuffer to read.
		return false;
	}

	int aspectMask = 0;
	if (aspects & DRAW_ASPECT_COLOR) aspectMask |= VK_IMAGE_ASPECT_COLOR_BIT;
	if (aspects & DRAW_ASPECT_DEPTH) aspectMask |= VK_IMAGE_ASPECT_DEPTH_BIT;
	if (aspects & DRAW_ASPECT_STENCIL) aspectMask |= VK_IMAGE_ASPECT_STENCIL_BIT;

	return renderManager_.CopyFramebufferToMemory(src->GetFB(), aspectMask, x, y, w, h, format, (uint8_t *)pixels, pixelStride, mode, tag);
}

void VKContext::BindFramebufferAsRenderTarget(DrawFramebuffer *fbo, const RenderPassInfo &rp, const char *tag) {
	_dbg_assert_(fbo != nullptr || equals(tag, "BackBuffer"))

	VKFramebuffer *fb = (VKFramebuffer *)fbo;
	VKRRenderPassLoadAction color = (VKRRenderPassLoadAction)rp.color;
	VKRRenderPassLoadAction depth = (VKRRenderPassLoadAction)rp.depth;
	VKRRenderPassLoadAction stencil = (VKRRenderPassLoadAction)rp.stencil;

	renderManager_.BindFramebufferAsRenderTarget(fb ? fb->GetFB() : nullptr, color, depth, stencil, rp.clearColor, rp.clearDepth, rp.clearStencil, tag);
	curFramebuffer_ = fb;
}

void VKContext::BindFramebufferAsTexture(DrawFramebuffer *fbo, int binding, int channelBit, int layer) {
	VKFramebuffer *fb = (VKFramebuffer *)fbo;

	// TODO: There are cases where this is okay, actually. But requires layout transitions and stuff -
	// we're not ready for this.

	int aspect = 0;
	switch (channelBit) {
	case DRAW_ASPECT_COLOR:
		aspect = VK_IMAGE_ASPECT_COLOR_BIT;
		break;
	case DRAW_ASPECT_DEPTH:
		aspect = VK_IMAGE_ASPECT_DEPTH_BIT;
		break;
	default:
		// Hm, can we texture from stencil?
		break;
	}

	boundTextures_[binding] = nullptr;
	boundImageView_[binding] = renderManager_.BindFramebufferAsTexture(fb->GetFB(), binding, aspect, layer);
}

void VKContext::GetFramebufferDimensions(DrawFramebuffer *fbo, int *w, int *h) {
	VKFramebuffer *fb = (VKFramebuffer *)fbo;
	if (fb) {
		*w = fb->GetFB()->width;
		*h = fb->GetFB()->height;
	} else {
		*w = vulkan_->GetBackbufferWidth();
		*h = vulkan_->GetBackbufferHeight();
	}
}

void VKContext::HandleEvent(DrawEvent ev, int width, int height, void *param1, void *param2) {
	switch (ev) {
	case DRAW_EVENT_LOST_BACKBUFFER:
		renderManager_.DestroyBackbuffers();
		break;
	case DRAW_EVENT_GOT_BACKBUFFER:
		renderManager_.CreateBackbuffers();
		break;
	default:
		break;
	}
}

void VKContext::InvalidateFramebuffer(FBInvalidationStage stage, int aspects) {
	VkImageAspectFlags flags = 0;
	if (aspects & DRAW_ASPECT_COLOR)
		flags |= VK_IMAGE_ASPECT_COLOR_BIT;
	if (aspects & DRAW_ASPECT_DEPTH)
		flags |= VK_IMAGE_ASPECT_DEPTH_BIT;
	if (aspects & DRAW_ASPECT_STENCIL)
		flags |= VK_IMAGE_ASPECT_STENCIL_BIT;
	if (stage == FB_INVALIDATION_LOAD) {
		renderManager_.SetLoadDontCare(flags);
	} else if (stage == FB_INVALIDATION_STORE) {
		renderManager_.SetStoreDontCare(flags);
	}
}

uint64_t VKContext::GetNativeObject(DrawNative obj, void *srcObject) {
	switch (obj) {
	case DRAW_NATIVE_CONTEXT:
		return (uint64_t)vulkan_;
	case DRAW_NATIVE_INIT_COMMANDBUFFER:
		return (uint64_t)renderManager_.GetInitCmd();
	case DRAW_NATIVE_BOUND_TEXTURE0_IMAGEVIEW:
		return (uint64_t)boundImageView_[0];
	case DRAW_NATIVE_BOUND_TEXTURE1_IMAGEVIEW:
		return (uint64_t)boundImageView_[1];
	case DRAW_NATIVE_RENDER_MANAGER:
		return (uint64_t)(uintptr_t)&renderManager_;
	case DRAW_NATIVE_NULL_IMAGEVIEW:
		return (uint64_t)GetNullTexture()->GetImageView();
	case DRAW_NATIVE_NULL_IMAGEVIEW_ARRAY:
		return (uint64_t)GetNullTexture()->GetImageArrayView();
	case DRAW_NATIVE_TEXTURE_VIEW:
		return (uint64_t)(((VKTexture *)srcObject)->GetImageView());
	case DRAW_NATIVE_BOUND_FRAMEBUFFER_COLOR_IMAGEVIEW_ALL_LAYERS:
		return (uint64_t)curFramebuffer_->GetFB()->color.texAllLayersView;
	case DRAW_NATIVE_BOUND_FRAMEBUFFER_COLOR_IMAGEVIEW_RT:
		return (uint64_t)curFramebuffer_->GetFB()->GetRTView();
	case DRAW_NATIVE_THIN3D_PIPELINE_LAYOUT:
		return (uint64_t)pipelineLayout_;
	case DRAW_NATIVE_FRAMEBUFFER:
		return srcObject ? (uint64_t)((VKFramebuffer *)srcObject)->GetFB() : 0;
	case DRAW_NATIVE_PUSH_POOL:
		return (uint64_t)push_;
	default:
		ERROR_LOG(Log::G3D, "GetNativeObject: unknown object %d", (int)obj);
		return 0;
	}
}
