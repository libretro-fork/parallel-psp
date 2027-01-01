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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <formats/image.h>

#include "Common/GPU/Vulkan/VulkanVideoSurface.h"

#include "Common/GPU/Vulkan/VulkanVideoSurfaceSpv.h"

/* One picture */
typedef struct conversion
{
	const vk_video_t *v;
	video_hw_frame_t frame;
	VkImage to;
	VkImage planes;
	VkDescriptorPool pool;
	VkDescriptorSet set;
	bool recorded;
} conversion_t;

bool vk_video_init(vk_video_t *v, VulkanContext *vulkan)
{
	VkDevice device;
	VkDescriptorSetLayoutBinding b[4];
	VkDescriptorSetLayoutCreateInfo set_layout;
	VkPushConstantRange range;
	VkPipelineLayoutCreateInfo layout;
	VkShaderModuleCreateInfo shader;
	VkShaderModule module;
	VkComputePipelineCreateInfo pipeline;
	VkSamplerCreateInfo sampler;
	VkResult result;
	int i;
	static const vk_binding_t bindings[4] = { VK_BINDING_IMAGE_SAMPLER, VK_BINDING_IMAGE_SAMPLER, VK_BINDING_STORAGE_IMAGE, VK_BINDING_STORAGE_IMAGE };
	device = vulkan->device;

	if (v->tried)
		return v->pipeline && v->sampler;
	v->tried = true;
	v->vulkan = vulkan;
	if (!(vulkan->queue_flags & VK_QUEUE_COMPUTE_BIT))
		return false;

	memset(b, 0, sizeof(b));
	for (i = 0; i < 4; i++)
	{
		b[i].binding = i;
		b[i].descriptorType = vk_binding_type(bindings[i]);
		b[i].descriptorCount = 1;
		b[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	}
	memset(&set_layout, 0, sizeof(set_layout));
	set_layout.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	set_layout.bindingCount = 4;
	set_layout.pBindings = b;
	if (vkCreateDescriptorSetLayout(device, &set_layout, NULL, &v->set_layout) != VK_SUCCESS)
		return false;

	range.stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
	range.offset = 0;
	range.size = 2 * sizeof(s32);
	memset(&layout, 0, sizeof(layout));
	layout.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	layout.setLayoutCount = 1;
	layout.pSetLayouts = &v->set_layout;
	layout.pushConstantRangeCount = 1;
	layout.pPushConstantRanges = &range;
	if (vkCreatePipelineLayout(device, &layout, NULL, &v->layout) != VK_SUCCESS)
		return false;

	memset(&shader, 0, sizeof(shader));
	shader.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	shader.codeSize = sizeof(videoSurfaceSpv);
	shader.pCode = videoSurfaceSpv;
	if (vkCreateShaderModule(device, &shader, NULL, &module) != VK_SUCCESS)
		return false;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
	pipeline.layout = v->layout;
	pipeline.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
	pipeline.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
	pipeline.stage.module = module;
	pipeline.stage.pName = "main";
	result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipeline, NULL, &v->pipeline);
	vkDestroyShaderModule(device, module, NULL);
	if (result != VK_SUCCESS)
	{
		v->pipeline = VK_NULL_HANDLE;
		return false;
	}

	memset(&sampler, 0, sizeof(sampler));
	sampler.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	sampler.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	return vkCreateSampler(device, &sampler, NULL, &v->sampler) == VK_SUCCESS;
}

void vk_video_free(vk_video_t *v)
{
	if (!v->vulkan)
		return;
	vulkan_delete_pipeline(v->vulkan, &v->pipeline);
	vulkan_delete_pipeline_layout(v->vulkan, &v->layout);
	vulkan_delete_desc_layout(v->vulkan, &v->set_layout);
	vulkan_delete_sampler(v->vulkan, &v->sampler);
}

/* ---- On the render thread ---- */

static void fill_barrier(VkImageMemoryBarrier *b, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src, VkAccessFlags dst)
{
	memset(b, 0, sizeof(*b));
	b->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	b->srcAccessMask = src;
	b->dstAccessMask = dst;
	b->oldLayout = from;
	b->newLayout = to;
	b->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b->image = image;
	b->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	b->subresourceRange.levelCount = 1;
	b->subresourceRange.layerCount = 1;
}

static void record(void *context, VkCommandBuffer cmd, vkr_frame_t *frame)
{
	conversion_t *c = (conversion_t *)context;
	const VkImageLayout lent = (VkImageLayout)c->frame.layout;
	VkImageMemoryBarrier b[3];
	VkImage image;
	s32 size[2];

	if (c->recorded)
		return;
	memcpy(&image, &c->frame.image, sizeof(image));
	fill_barrier(&b[0], image, lent, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
	fill_barrier(&b[1], c->to, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT);
	fill_barrier(&b[2], c->planes, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_SHADER_WRITE_BIT);
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, NULL, 0, NULL, 3, b);

	vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c->v->pipeline);
	vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, c->v->layout, 0, 1, &c->set, 0, NULL);
	size[0] = (s32)c->frame.width;
	size[1] = (s32)c->frame.height;
	vkCmdPushConstants(cmd, c->v->layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(size), size);
	vkCmdDispatch(cmd, (c->frame.width + 7) / 8, (c->frame.height + 7) / 8, 1);

	fill_barrier(&b[0], image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, lent, VK_ACCESS_SHADER_READ_BIT, 0);
	fill_barrier(&b[1], c->to, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
	fill_barrier(&b[2], c->planes, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 3, b);
	vkr_frame_add_video(frame, &c->frame);
	c->recorded = true;
}

static void dispose(void *context)
{
	conversion_t *c = (conversion_t *)context;

	if (!c->recorded)
		video_hw_frame_abandon(&c->frame);
	vulkan_delete_desc_pool(c->v->vulkan, &c->pool);
	free(c);
}

/* ---- */

static void write_set(const conversion_t *c, const VulkanTexture *to, const VulkanTexture *planes)
{
	VkDescriptorImageInfo images[4];
	VkWriteDescriptorSet writes[4];
	int i;

	memset(images, 0, sizeof(images));
	memset(writes, 0, sizeof(writes));
	for (i = 0; i < 4; i++)
	{
		const bool plane = i < 2;

		images[i].imageLayout = plane ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
		if (plane)
		{
			images[i].sampler = c->v->sampler;
			memcpy(&images[i].imageView, &c->frame.plane_views[i], sizeof(VkImageView));
		}
		else
			images[i].imageView = i == 2 ? to->view : planes->view;
		writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		writes[i].dstSet = c->set;
		writes[i].dstBinding = i;
		writes[i].descriptorCount = 1;
		writes[i].descriptorType = plane ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
		writes[i].pImageInfo = &images[i];
	}
	vkUpdateDescriptorSets(c->v->vulkan->device, 4, writes, 0, NULL);
}

bool vk_video_convert(vk_video_t *v, const video_hw_frame_t *f, const VulkanTexture *to, const VulkanTexture *planes, vkr_callback_t *step)
{
	static const VkDescriptorPoolSize sizes[2] = {
		{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 },
		{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2 }
	};
	VkDevice device = v->vulkan->device;
	VkDescriptorPoolCreateInfo pool;
	VkDescriptorSetAllocateInfo set;
	conversion_t *c;

	if (f->api != VIDEO_HW_API_VULKAN || f->pixfmt != IMAGE_PIXFMT_NV12 || !f->image || !f->plane_views[0] || !f->plane_views[1] || !f->wait || !f->done || !f->abandon || f->array_slice || f->crop_x || f->crop_y || f->width != (unsigned)to->width || f->height != (unsigned)to->height)
		return false;
	c = (conversion_t *)calloc(1, sizeof(*c));
	if (!c)
		return false;
	c->v = v;
	c->frame = *f;
	c->to = to->image;
	c->planes = planes->image;

	memset(&pool, 0, sizeof(pool));
	pool.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	pool.maxSets = 1;
	pool.poolSizeCount = 2;
	pool.pPoolSizes = sizes;
	if (vkCreateDescriptorPool(device, &pool, NULL, &c->pool) != VK_SUCCESS)
	{
		free(c);
		return false;
	}
	memset(&set, 0, sizeof(set));
	set.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	set.descriptorPool = c->pool;
	set.descriptorSetCount = 1;
	set.pSetLayouts = &v->set_layout;
	if (vkAllocateDescriptorSets(device, &set, &c->set) != VK_SUCCESS)
	{
		vkDestroyDescriptorPool(device, c->pool, NULL);
		free(c);
		return false;
	}
	write_set(c, to, planes);
	step->record = record;
	step->dispose = dispose;
	step->context = c;
	return true;
}
