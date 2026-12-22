// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
#include <cstring>

#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanFramebuffer.h"
#include "Common/GPU/Vulkan/VulkanMemory.h"
#include "Common/GPU/Vulkan/VulkanPresentation.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Common/Log.h"
#include "GPU/Vulkan/MotionPassShaders.h"
#include "GPU/Vulkan/MotionPassVulkan.h"

using namespace PPSSPP_VK;

static const VkFormat MOTION_FORMAT = VK_FORMAT_R16G16_SFLOAT;

static bool HasStencil(VkFormat format) {
	return format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_D16_UNORM_S8_UINT;
}

static VkImageAspectFlags DepthAspects(VkFormat format) {
	return VK_IMAGE_ASPECT_DEPTH_BIT | (HasStencil(format) ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}

MotionPassVulkan::MotionPassVulkan(VulkanContext *vulkan) : vulkan_(vulkan) {}

MotionPassVulkan::~MotionPassVulkan() {
	DestroyImages();
	VulkanDeleteList &deletes = vulkan_->Delete();
	for (auto &byClamp : pipelines_) {
		for (auto &byDepth : byClamp) {
			for (auto &byCull : byDepth) {
				for (VkPipeline &pipeline : byCull) {
					// (without depth clamp both halves hold the same pipelines)
					if (pipeline && (&byClamp == &pipelines_[0] || clamp_))
						deletes.QueueDeletePipeline(pipeline);
					pipeline = VK_NULL_HANDLE;
				}
			}
		}
	}
	if (renderPass_) deletes.QueueDeleteRenderPass(renderPass_);
	if (pipelineLayout_) deletes.QueueDeletePipelineLayout(pipelineLayout_);
	if (vertexShader_) deletes.QueueDeleteShaderModule(vertexShader_);
	if (fragmentShader_) deletes.QueueDeleteShaderModule(fragmentShader_);
}

bool MotionPassVulkan::Init() {
	const VkDevice device = vulkan_->GetDevice();
	const VkFormat depthFormat = vulkan_->GetDeviceInfo().preferredDepthStencilFormat;
	VkFormatProperties props{};
	vkGetPhysicalDeviceFormatProperties(vulkan_->GetCurrentPhysicalDevice(), MOTION_FORMAT, &props);
	const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	if ((props.optimalTilingFeatures & needed) != needed)
		return false;
	vkGetPhysicalDeviceFormatProperties(vulkan_->GetCurrentPhysicalDevice(), depthFormat, &props);
	if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT))
		return false;

	VkAttachmentDescription attachments[2]{};
	attachments[0].format = MOTION_FORMAT;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	attachments[1].format = depthFormat;
	attachments[1].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	attachments[1].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[1].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[1].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
	attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
	VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
	VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL};
	VkSubpassDescription subpass{};
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &colorRef;
	subpass.pDepthStencilAttachment = &depthRef;
	// The vectors are read by the frontend after the pass.
	VkSubpassDependency dependencies[2]{};
	dependencies[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[0].dstSubpass = 0;
	dependencies[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	dependencies[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	dependencies[0].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	dependencies[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
	dependencies[1].srcSubpass = 0;
	dependencies[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	dependencies[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	dependencies[1].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	dependencies[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	dependencies[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
	rp.attachmentCount = 2;
	rp.pAttachments = attachments;
	rp.subpassCount = 1;
	rp.pSubpasses = &subpass;
	rp.dependencyCount = 2;
	rp.pDependencies = dependencies;
	if (vkCreateRenderPass(device, &rp, nullptr, &renderPass_) != VK_SUCCESS)
		return false;
	renderPassDepthFormat_ = depthFormat;

	VkPushConstantRange range{VK_SHADER_STAGE_VERTEX_BIT, 0, 32 * sizeof(float)};
	VkPipelineLayoutCreateInfo layout{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges = &range;
	if (vkCreatePipelineLayout(device, &layout, nullptr, &pipelineLayout_) != VK_SUCCESS)
		return false;

	VkShaderModuleCreateInfo module{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
	module.codeSize = sizeof(g_motionVertexSpirv);
	module.pCode = g_motionVertexSpirv;
	if (vkCreateShaderModule(device, &module, nullptr, &vertexShader_) != VK_SUCCESS)
		return false;
	module.codeSize = sizeof(g_motionFragmentSpirv);
	module.pCode = g_motionFragmentSpirv;
	if (vkCreateShaderModule(device, &module, nullptr, &fragmentShader_) != VK_SUCCESS)
		return false;

	clamp_ = vulkan_->GetDeviceFeatures().enabled.standard.depthClamp != VK_FALSE;
	ready_ = CreatePipelines();
	return ready_;
}

bool MotionPassVulkan::CreatePipelines() {
	static const VkPrimitiveTopology topologies[MOTION_TOPOLOGY_COUNT] = {
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
	};
	static const VkCullModeFlags culls[MOTION_CULL_COUNT] = { VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT };
	static const VkCompareOp compares[MOTION_DEPTH_COUNT] = { VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL };

	VkPipelineShaderStageCreateInfo stages[2]{};
	stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
	stages[0].module = vertexShader_;
	stages[0].pName = "main";
	stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
	stages[1].module = fragmentShader_;
	stages[1].pName = "main";
	// Where each vertex is, and where it was: a stream each.
	VkVertexInputBindingDescription bindings[2] = {
		{0, 4 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX},
		{1, 4 * sizeof(float), VK_VERTEX_INPUT_RATE_VERTEX},
	};
	VkVertexInputAttributeDescription attributes[2] = {
		{0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
		{1, 1, VK_FORMAT_R32G32B32A32_SFLOAT, 0},
	};
	VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
	vertexInput.vertexBindingDescriptionCount = 2;
	vertexInput.pVertexBindingDescriptions = bindings;
	vertexInput.vertexAttributeDescriptionCount = 2;
	vertexInput.pVertexAttributeDescriptions = attributes;
	VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
	VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;
	VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	// As the game's pipelines have it: a device may want one mode within a command buffer.
	VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT};
	provoking.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
	if (vulkan_->GetDeviceFeatures().enabled.provokingVertex.provokingVertexLast) {
		raster.pNext = &provoking;
	}
	VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
	multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	VkPipelineDepthStencilStateCreateInfo depthStencil{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
	VkPipelineColorBlendAttachmentState blendAttachment{};
	blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
	VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
	blend.attachmentCount = 1;
	blend.pAttachments = &blendAttachment;
	const VkDynamicState dynamicStates[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = dynamicStates;
	VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &vertexInput;
	info.pInputAssemblyState = &inputAssembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &multisample;
	info.pDepthStencilState = &depthStencil;
	info.pColorBlendState = &blend;
	info.pDynamicState = &dynamic;
	info.layout = pipelineLayout_;
	info.renderPass = renderPass_;

	const VkDevice device = vulkan_->GetDevice();
	for (int clamp = 0; clamp < (clamp_ ? 2 : 1); clamp++) {
		for (int depth = 0; depth < MOTION_DEPTH_COUNT; depth++) {
			for (int cull = 0; cull < MOTION_CULL_COUNT; cull++) {
				for (int topology = 0; topology < MOTION_TOPOLOGY_COUNT; topology++) {
					inputAssembly.topology = topologies[topology];
					raster.cullMode = culls[cull];
					raster.depthClampEnable = clamp ? VK_TRUE : VK_FALSE;
					depthStencil.depthTestEnable = depth != MOTION_DEPTH_ALWAYS ? VK_TRUE : VK_FALSE;
					depthStencil.depthCompareOp = compares[depth];
					if (vkCreateGraphicsPipelines(device, VK_NULL_HANDLE, 1, &info, nullptr, &pipelines_[clamp][depth][cull][topology]) != VK_SUCCESS)
						return false;
				}
			}
		}
	}
	if (!clamp_)
		memcpy(pipelines_[1], pipelines_[0], sizeof(pipelines_[0]));
	return true;
}

bool MotionPassVulkan::CreateImage(VkFormat format, VkImageUsageFlags usage, int width, int height, VkImage *image, VkDeviceMemory *memory) {
	const VkDevice device = vulkan_->GetDevice();
	VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = format;
	info.extent = { (uint32_t)width, (uint32_t)height, 1 };
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = usage;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(device, &info, nullptr, image) != VK_SUCCESS)
		return false;
	VkMemoryRequirements requirements;
	vkGetImageMemoryRequirements(device, *image, &requirements);
	VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
	alloc.allocationSize = requirements.size;
	if (!vulkan_->MemoryTypeFromProperties(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &alloc.memoryTypeIndex))
		return false;
	if (vkAllocateMemory(device, &alloc, nullptr, memory) != VK_SUCCESS)
		return false;
	return vkBindImageMemory(device, *image, *memory, 0) == VK_SUCCESS;
}

bool MotionPassVulkan::CreateImages(int width, int height, uint32_t count, VkFormat depthFormat) {
	const VkDevice device = vulkan_->GetDevice();
	DestroyImages();
	if (count > MAX_SETS)
		count = MAX_SETS;
	width_ = width;
	height_ = height;
	depthFormat_ = depthFormat;
	setCount_ = count;
	nextSet_ = 0;
	for (uint32_t i = 0; i < count; i++) {
		ImageSet &set = sets_[i];
		if (!CreateImage(MOTION_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, width, height, &set.motion, &set.motionMemory) ||
			!CreateImage(depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, width, height, &set.depth, &set.depthMemory)) {
			DestroyImages();
			return false;
		}
		VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
		view.viewType = VK_IMAGE_VIEW_TYPE_2D;
		view.subresourceRange.levelCount = 1;
		view.subresourceRange.layerCount = 1;
		view.image = set.motion;
		view.format = MOTION_FORMAT;
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		bool ok = vkCreateImageView(device, &view, nullptr, &set.motionView) == VK_SUCCESS;
		view.image = set.depth;
		view.format = depthFormat;
		view.subresourceRange.aspectMask = DepthAspects(depthFormat);
		ok = ok && vkCreateImageView(device, &view, nullptr, &set.depthAttachmentView) == VK_SUCCESS;
		view.subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
		ok = ok && vkCreateImageView(device, &view, nullptr, &set.depthView) == VK_SUCCESS;
		const VkImageView views[2] = { set.motionView, set.depthAttachmentView };
		VkFramebufferCreateInfo fb{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
		fb.renderPass = renderPass_;
		fb.attachmentCount = 2;
		fb.pAttachments = views;
		fb.width = (uint32_t)width;
		fb.height = (uint32_t)height;
		fb.layers = 1;
		ok = ok && vkCreateFramebuffer(device, &fb, nullptr, &set.framebuffer) == VK_SUCCESS;
		if (!ok) {
			DestroyImages();
			return false;
		}
	}
	return true;
}

// What was made goes once the frames that could still read it have gone by.
void MotionPassVulkan::DestroyImages() {
	for (ImageSet &set : sets_) {
		if (set.motion || set.depth) {
			vulkan_->Delete().QueueCallback([set](VulkanContext *vulkan) {
				const VkDevice device = vulkan->GetDevice();
				if (set.framebuffer) vkDestroyFramebuffer(device, set.framebuffer, nullptr);
				if (set.motionView) vkDestroyImageView(device, set.motionView, nullptr);
				if (set.depthAttachmentView) vkDestroyImageView(device, set.depthAttachmentView, nullptr);
				if (set.depthView) vkDestroyImageView(device, set.depthView, nullptr);
				if (set.motion) vkDestroyImage(device, set.motion, nullptr);
				if (set.depth) vkDestroyImage(device, set.depth, nullptr);
				if (set.motionMemory) vkFreeMemory(device, set.motionMemory, nullptr);
				if (set.depthMemory) vkFreeMemory(device, set.depthMemory, nullptr);
			});
		}
		set = ImageSet{};
	}
	setCount_ = 0;
	width_ = height_ = 0;
}

void MotionPassVulkan::Queue(VulkanRenderManager *renderManager, VKRFramebuffer *source, const MotionFrame &frame,
		VulkanPushPool *pushVertex, VulkanPushPool *pushIndex) {
	if (!ready_ || !source || !source->HasDepth() || source->sampleCount != VK_SAMPLE_COUNT_1_BIT || source->numLayers != 1)
		return;
	if (source->depth.format != renderPassDepthFormat_ || frame.srcX < 0 || frame.srcY < 0 ||
		frame.srcX + frame.width > source->width || frame.srcY + frame.height > source->height)
		return;
	VulkanPresentation *presentation = vulkan_->GetPresentation();
	uint32_t count = presentation ? presentation->GetImageCount() : (uint32_t)VulkanContext::MAX_INFLIGHT_FRAMES;
	if (count < 2)
		count = 2;
	if (frame.width != width_ || frame.height != height_ || count != setCount_ || source->depth.format != depthFormat_) {
		if (!CreateImages(frame.width, frame.height, count, source->depth.format))
			return;
	}

	Task &task = tasks_[nextTask_];
	nextTask_ = (nextTask_ + 1) % MAX_TASKS;
	task.self = this;
	task.source = source;
	task.frame = frame;
	task.draws.assign(frame.draws, frame.draws + frame.numDraws);
	task.frame.draws = nullptr;
	task.frame.positions = task.frame.prevPositions = nullptr;
	task.frame.indices = nullptr;
	task.set = sets_[nextSet_];
	nextSet_ = (nextSet_ + 1) % setCount_;
	task.positions = task.prevPositions = task.indices = VK_NULL_HANDLE;
	task.positionsOffset = task.prevPositionsOffset = task.indicesOffset = 0;
	if (frame.numVertices) {
		const size_t bytes = (size_t)frame.numVertices * 4 * sizeof(float);
		memcpy(pushVertex->Allocate(bytes, 4, &task.positions, &task.positionsOffset), frame.positions, bytes);
		memcpy(pushVertex->Allocate(bytes, 4, &task.prevPositions, &task.prevPositionsOffset), frame.prevPositions, bytes);
	}
	if (frame.numIndices) {
		const size_t bytes = (size_t)frame.numIndices * sizeof(uint16_t);
		memcpy(pushIndex->Allocate(bytes, 4, &task.indices, &task.indicesOffset), frame.indices, bytes);
	}
	renderManager->QueueGpuCallback(&MotionPassVulkan::Record, nullptr, &task);
}

static void LayoutBarrier(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspects, VkImageLayout from, VkImageLayout to) {
	VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
	barrier.srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	barrier.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	barrier.oldLayout = from;
	barrier.newLayout = to;
	barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	barrier.image = image;
	barrier.subresourceRange.aspectMask = aspects;
	barrier.subresourceRange.levelCount = 1;
	barrier.subresourceRange.layerCount = 1;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

// On the thread that records the frame's commands, in their order.
void MotionPassVulkan::Record(void *context, VkCommandBuffer cmd, FrameData &frameData) {
	Task &task = *(Task *)context;
	MotionPassVulkan *self = task.self;
	const MotionFrame &frame = task.frame;
	const ImageSet &set = task.set;
	VKRImage &sourceDepth = task.source->depth;
	const VkImageAspectFlags aspects = DepthAspects(sourceDepth.format);

	// The depth the frame left, as large as the picture.
	if (sourceDepth.layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
		LayoutBarrier(cmd, sourceDepth.image, aspects, sourceDepth.layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		sourceDepth.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	}
	LayoutBarrier(cmd, set.depth, aspects, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	VkImageCopy copy{};
	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	copy.srcSubresource.layerCount = 1;
	copy.srcOffset = { frame.srcX, frame.srcY, 0 };
	copy.dstSubresource = copy.srcSubresource;
	copy.extent = { (uint32_t)frame.width, (uint32_t)frame.height, 1 };
	vkCmdCopyImage(cmd, sourceDepth.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, set.depth, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
	LayoutBarrier(cmd, set.depth, aspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);

	VkClearValue clears[2]{};
	VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
	begin.renderPass = self->renderPass_;
	begin.framebuffer = set.framebuffer;
	begin.renderArea.extent = { (uint32_t)frame.width, (uint32_t)frame.height };
	begin.clearValueCount = 2;
	begin.pClearValues = clears;
	vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
	if (!task.draws.empty()) {
		const VkBuffer buffers[2] = { task.positions, task.prevPositions };
		const VkDeviceSize offsets[2] = { task.positionsOffset, task.prevPositionsOffset };
		vkCmdBindVertexBuffers(cmd, 0, 2, buffers, offsets);
		if (task.indices)
			vkCmdBindIndexBuffer(cmd, task.indices, task.indicesOffset, VK_INDEX_TYPE_UINT16);
		VkPipeline bound = VK_NULL_HANDLE;
		for (const MotionDraw &draw : task.draws) {
			const VkPipeline pipeline = self->pipelines_[draw.clamp ? 1 : 0][draw.depth][draw.cull][draw.topology];
			if (pipeline != bound) {
				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
				bound = pipeline;
			}
			const VkViewport viewport = { draw.viewport[0], draw.viewport[1], draw.viewport[2], draw.viewport[3], 0.0f, 1.0f };
			const VkRect2D scissor = { { draw.scissor[0], draw.scissor[1] }, { (uint32_t)draw.scissor[2], (uint32_t)draw.scissor[3] } };
			vkCmdSetViewport(cmd, 0, 1, &viewport);
			vkCmdSetScissor(cmd, 0, 1, &scissor);
			vkCmdPushConstants(cmd, self->pipelineLayout_, VK_SHADER_STAGE_VERTEX_BIT, 0, 32 * sizeof(float), draw.cur);
			if (draw.indexCount)
				vkCmdDrawIndexed(cmd, draw.indexCount, 1, draw.firstIndex, (int32_t)draw.firstVertex, 0);
			else
				vkCmdDraw(cmd, draw.vertexCount, 1, draw.firstVertex, 0);
		}
	}
	vkCmdEndRenderPass(cmd);
	LayoutBarrier(cmd, set.depth, aspects, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

	retro_hw_upscaler_image motion{}, depth{};
	motion.image = (uint64_t)set.motion;
	motion.view = (uint64_t)set.motionView;
	motion.format = (unsigned)MOTION_FORMAT;
	motion.state = (unsigned)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	motion.width = (unsigned)frame.width;
	motion.height = (unsigned)frame.height;
	depth.image = (uint64_t)set.depth;
	depth.view = (uint64_t)set.depthView;
	depth.format = (unsigned)sourceDepth.format;
	depth.state = (unsigned)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	depth.width = (unsigned)frame.width;
	depth.height = (unsigned)frame.height;
	g_temporalUpscaler.Submit(motion, depth, frame);
}
