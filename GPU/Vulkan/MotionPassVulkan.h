// Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// The temporal upscaler's motion vector pass (GPU/Common/temporal_upscaler.h) on
// Vulkan: a render pass of its own once the displayed frame is drawn, into the
// vectors' image, tested against a copy of the depth the frame left. That copy and
// the vectors are what the frontend's upscaler reads beside the picture.
//
// The pipelines are made when the device is, never at a draw. The images are made for
// a size, one set per image the frame is presented in, and follow the same rotation.

#include <vector>

#include "Common/GPU/Vulkan/VulkanLoader.h"
#include "GPU/Common/temporal_upscaler.h"

class VulkanContext;
class VulkanPushPool;
class VulkanRenderManager;
class VKRFramebuffer;
struct FrameData;

class MotionPassVulkan {
public:
	explicit MotionPassVulkan(VulkanContext *vulkan);
	~MotionPassVulkan();
	MotionPassVulkan(const MotionPassVulkan &) = delete;
	MotionPassVulkan &operator=(const MotionPassVulkan &) = delete;

	// False where the device cannot draw the vectors: frames are then shown as they are.
	bool Init();
	bool Ready() const { return ready_; }

	// At display: uploads the frame's geometry and queues the pass after what was drawn
	// so far. source is the displayed framebuffer.
	void Queue(VulkanRenderManager *renderManager, VKRFramebuffer *source, const tu_frame_t &frame,
		VulkanPushPool *pushVertex, VulkanPushPool *pushIndex);

private:
	enum { MAX_SETS = 8, MAX_TASKS = 8 };
	struct ImageSet {
		VkImage motion = VK_NULL_HANDLE;
		VkImage depth = VK_NULL_HANDLE;
		VkDeviceMemory motionMemory = VK_NULL_HANDLE;
		VkDeviceMemory depthMemory = VK_NULL_HANDLE;
		VkImageView motionView = VK_NULL_HANDLE;
		VkImageView depthAttachmentView = VK_NULL_HANDLE;
		VkImageView depthView = VK_NULL_HANDLE;  // the depth aspect alone, for the frontend
		VkFramebuffer framebuffer = VK_NULL_HANDLE;
	};
	struct Task {
		MotionPassVulkan *self;
		VKRFramebuffer *source;
		tu_frame_t frame;
		std::vector<tu_draw_t> draws;
		ImageSet set;
		VkBuffer positions, prevPositions, indices;
		uint32_t positionsOffset, prevPositionsOffset, indicesOffset;
	};

	bool CreateImages(int width, int height, uint32_t count, VkFormat depthFormat);
	bool CreateImage(VkFormat format, VkImageUsageFlags usage, int width, int height, VkImage *image, VkDeviceMemory *memory);
	void DestroyImages();
	bool CreatePipelines();
	static void Record(void *context, VkCommandBuffer cmd, FrameData &frameData);

	VulkanContext *vulkan_;
	bool ready_ = false;
	bool clamp_ = false;
	VkRenderPass renderPass_ = VK_NULL_HANDLE;
	VkFormat renderPassDepthFormat_ = VK_FORMAT_UNDEFINED;
	VkPipelineLayout pipelineLayout_ = VK_NULL_HANDLE;
	VkShaderModule vertexShader_ = VK_NULL_HANDLE;
	VkShaderModule fragmentShader_ = VK_NULL_HANDLE;
	VkPipeline pipelines_[2][TU_DEPTH_COUNT][TU_CULL_COUNT][TU_TOPOLOGY_COUNT]{};
	ImageSet sets_[MAX_SETS];
	uint32_t setCount_ = 0;
	uint32_t nextSet_ = 0;
	int width_ = 0;
	int height_ = 0;
	VkFormat depthFormat_ = VK_FORMAT_UNDEFINED;
	Task tasks_[MAX_TASKS];
	uint32_t nextTask_ = 0;
};
