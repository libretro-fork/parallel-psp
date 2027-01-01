/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

/* Decoded pictures of a Vulkan video decoder, as textures */

#pragma once

#include <boolean.h>
#include <formats/video_hw_frame.h>

#include "Common/GPU/Vulkan/VulkanRenderManager.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct vk_video
{
	VulkanContext *vulkan;
	bool tried;
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout layout;
	VkPipeline pipeline;
	VkSampler sampler;
} vk_video_t;

/* From zeros, and only once. False if the device can't do it */
bool vk_video_init(vk_video_t *v, VulkanContext *vulkan);
void vk_video_free(vk_video_t *v);
/* On the thread that records: the step that converts a picture to RGBA, and has its planes as they are too. The picture is
 * given back after that. False if it can't be: then it stays the caller's. */
bool vk_video_convert(vk_video_t *v, const video_hw_frame_t *frame, const VulkanTexture *to, const VulkanTexture *planes, vkr_callback_t *step);

#ifdef __cplusplus
}
#endif
