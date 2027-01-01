/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The temporal upscaler's motion vector pass on Vulkan: a render pass of its own once the displayed frame is drawn, into the
 * vectors' image, tested against a copy of the depth the frame left. That copy and the vectors are what the frontend's
 * upscaler reads beside the picture.
 *
 * The pipelines are made when the device is, never at a draw. The images are made for a size, one set per image the frame is
 * presented in, and follow the same rotation. */
#include <retro_posix_source.h>

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <array/rbuf.h>
#include <retro_miscellaneous.h>

#include "GPU/Vulkan/GPU_Vulkan.h"

#include "GPU/Vulkan/MotionPassShaders.h"

enum
{
	MAX_SETS = 8,
	TASKS = 8, /* more than there are frames in flight */
	MOTION_FORMAT = VK_FORMAT_R16G16_SFLOAT
};

typedef struct motion_image
{
	VkImage image;
	vk_heap_alloc_t alloc;
	VkImageView target;
	VkImageView view; /* without stencil, for the frontend */
} motion_image_t;

typedef struct motion_set
{
	motion_image_t motion;
	motion_image_t depth;
	VkFramebuffer framebuffer;
} motion_set_t;

typedef struct motion_task
{
	vk_motion_t *pass;
	vkr_framebuffer_t *source;
	tu_frame_t frame;
	tu_draw_t *draws; /* of array/rbuf.h, and kept for the memory */
	motion_set_t set;
	VkBuffer vertices[2]; /* where each is, and where it was */
	VkDeviceSize offsets[2];
	VkBuffer indices;
	u32 indices_offset;
} motion_task_t;

struct vk_motion
{
	VulkanContext *vulkan;
	bool clamp; /* Without, [1] is the same as [0]. */
	VkRenderPass pass;
	VkPipelineLayout layout;
	VkPipeline pipelines[2][TU_DEPTH_COUNT][TU_CULL_COUNT][TU_TOPOLOGY_COUNT];
	motion_set_t sets[MAX_SETS];
	u32 set_count;
	u32 next_set;
	int width;
	int height;
	motion_task_t tasks[TASKS];
	u32 next_task;
};

static VkImageAspectFlags depth_aspects(VkFormat format)
{
	const bool stencil = format == VK_FORMAT_D24_UNORM_S8_UINT || format == VK_FORMAT_D32_SFLOAT_S8_UINT || format == VK_FORMAT_D16_UNORM_S8_UINT;

	return VK_IMAGE_ASPECT_DEPTH_BIT | (stencil ? VK_IMAGE_ASPECT_STENCIL_BIT : 0);
}

/* ---- Images ---- */

static void free_image(vk_motion_t *m, motion_image_t *i)
{
	vulkan_delete_image_view(m->vulkan, &i->target);
	vulkan_delete_image_view(m->vulkan, &i->view);
	vulkan_delete_image(m->vulkan, &i->image, &i->alloc);
}

/* What was made goes once the frames that could still read it have gone by. */
static void free_sets(vk_motion_t *m)
{
	u32 i;

	for (i = 0; i < m->set_count; i++)
	{
		vulkan_delete_framebuffer(m->vulkan, &m->sets[i].framebuffer);
		free_image(m, &m->sets[i].motion);
		free_image(m, &m->sets[i].depth);
	}
	m->set_count = 0;
}

static bool create_view(const vk_motion_t *m, VkImage image, VkFormat format, VkImageAspectFlags aspects, VkImageView *to)
{
	VkImageViewCreateInfo view;

	memset(&view, 0, sizeof(view));
	view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view.image = image;
	view.viewType = VK_IMAGE_VIEW_TYPE_2D;
	view.format = format;
	view.subresourceRange.aspectMask = aspects;
	view.subresourceRange.levelCount = 1;
	view.subresourceRange.layerCount = 1;
	if (vkCreateImageView(m->vulkan->device, &view, NULL, to) == VK_SUCCESS)
		return true;
	*to = VK_NULL_HANDLE;
	return false;
}

static bool create_image(vk_motion_t *m, motion_image_t *i, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspects, VkImageAspectFlags view)
{
	VkImageCreateInfo info;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = format;
	info.extent.width = (u32)m->width;
	info.extent.height = (u32)m->height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = usage | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vk_heap_create_image(&m->vulkan->heap, &info, VK_HEAP_DEVICE, &i->image, &i->alloc) != VK_SUCCESS)
	{
		i->image = VK_NULL_HANDLE;
		return false;
	}
	return create_view(m, i->image, format, aspects, &i->target) && create_view(m, i->image, format, view, &i->view);
}

static bool create_set(vk_motion_t *m, motion_set_t *s)
{
	const VkFormat depth = m->vulkan->depth_format;
	VkFramebufferCreateInfo info;
	VkImageView targets[2];

	if (!create_image(m, &s->motion, (VkFormat)MOTION_FORMAT, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, VK_IMAGE_ASPECT_COLOR_BIT))
		return false;
	if (!create_image(m, &s->depth, depth, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, depth_aspects(depth), VK_IMAGE_ASPECT_DEPTH_BIT))
		return false;
	targets[0] = s->motion.target;
	targets[1] = s->depth.target;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
	info.renderPass = m->pass;
	info.attachmentCount = 2;
	info.pAttachments = targets;
	info.width = (u32)m->width;
	info.height = (u32)m->height;
	info.layers = 1;
	if (vkCreateFramebuffer(m->vulkan->device, &info, NULL, &s->framebuffer) == VK_SUCCESS)
		return true;
	s->framebuffer = VK_NULL_HANDLE;
	return false;
}

static bool create_sets(vk_motion_t *m, int width, int height, u32 count)
{
	free_sets(m);
	m->width = width;
	m->height = height;
	m->next_set = 0;
	while (m->set_count < count)
	{
		m->set_count++;
		if (!create_set(m, &m->sets[m->set_count - 1]))
		{
			free_sets(m);
			return false;
		}
	}
	return true;
}

/* ---- Pipelines ---- */

static bool create_pass(vk_motion_t *m)
{
	VkAttachmentDescription attachments[2];
	VkSubpassDescription subpass;
	VkSubpassDependency around[2];
	VkRenderPassCreateInfo info;

	VkAttachmentReference color, depth;

	memset(attachments, 0, sizeof(attachments));
	attachments[0].format = (VkFormat)MOTION_FORMAT;
	attachments[0].samples = VK_SAMPLE_COUNT_1_BIT;
	attachments[0].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
	attachments[0].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
	attachments[0].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	attachments[0].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	attachments[0].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	attachments[1] = attachments[0];
	attachments[1].format = m->vulkan->depth_format;
	attachments[1].loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
	attachments[1].initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
	attachments[1].finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
	color.attachment = 0;
	color.layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	depth.attachment = 1;
	depth.layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL;
	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color;
	subpass.pDepthStencilAttachment = &depth;

	/* The vectors are read by the frontend after the pass. */
	memset(around, 0, sizeof(around));
	around[0].srcSubpass = VK_SUBPASS_EXTERNAL;
	around[0].dstSubpass = 0;
	around[0].srcStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	around[0].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
	around[0].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	around[0].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
	around[1].srcSubpass = 0;
	around[1].dstSubpass = VK_SUBPASS_EXTERNAL;
	around[1].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
	around[1].dstStageMask = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	around[1].srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
	around[1].dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	info.attachmentCount = 2;
	info.pAttachments = attachments;
	info.subpassCount = 1;
	info.pSubpasses = &subpass;
	info.dependencyCount = 2;
	info.pDependencies = around;
	return vkCreateRenderPass(m->vulkan->device, &info, NULL, &m->pass) == VK_SUCCESS;
}

static bool create_layout(vk_motion_t *m)
{
	VkPushConstantRange range;
	VkPipelineLayoutCreateInfo info;

	range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
	range.offset = 0;
	range.size = 32 * sizeof(float);
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	info.pushConstantRangeCount = 1;
	info.pPushConstantRanges = &range;
	return vkCreatePipelineLayout(m->vulkan->device, &info, NULL, &m->layout) == VK_SUCCESS;
}

static VkShaderModule create_shader(const vk_motion_t *m, const u32 *code, size_t size)
{
	VkShaderModuleCreateInfo info;
	VkShaderModule module;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
	info.codeSize = size;
	info.pCode = code;
	return vkCreateShaderModule(m->vulkan->device, &info, NULL, &module) == VK_SUCCESS ? module : VK_NULL_HANDLE;
}

static bool create_pipelines(vk_motion_t *m, VkShaderModule vs, VkShaderModule fs)
{
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription streams[2];
	VkVertexInputAttributeDescription attributes[2];
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking;
	VkPipelineMultisampleStateCreateInfo samples;
	VkPipelineDepthStencilStateCreateInfo depth;
	VkPipelineColorBlendAttachmentState blend_color;
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamic;
	VkGraphicsPipelineCreateInfo info;
	static const VkPrimitiveTopology topologies[TU_TOPOLOGY_COUNT] = {
		VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN
	};
	static const VkCullModeFlags culls[TU_CULL_COUNT] = { VK_CULL_MODE_NONE, VK_CULL_MODE_FRONT_BIT, VK_CULL_MODE_BACK_BIT };
	static const VkCompareOp compares[TU_DEPTH_COUNT] = { VK_COMPARE_OP_ALWAYS, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL };
	static const VkDynamicState states[2] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
	int i, c, d, k, t;

	memset(stages, 0, sizeof(stages));
	memset(streams, 0, sizeof(streams));
	memset(attributes, 0, sizeof(attributes));
	for (i = 0; i < 2; i++)
	{
		stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
		stages[i].module = i ? fs : vs;
		stages[i].pName = "main";
		/* Where each vertex is, and where it was: a stream each. */
		streams[i].binding = i;
		streams[i].stride = 4 * sizeof(float);
		attributes[i].location = i;
		attributes[i].binding = i;
		attributes[i].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	}
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 2;
	input.pVertexBindingDescriptions = streams;
	input.vertexAttributeDescriptionCount = 2;
	input.pVertexAttributeDescriptions = attributes;
	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;
	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	/* As the game's pipelines have it: a device may want one mode within a command buffer. */
	memset(&provoking, 0, sizeof(provoking));
	provoking.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT;
	provoking.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
	if (m->vulkan->provoking_last)
		raster.pNext = &provoking;
	memset(&samples, 0, sizeof(samples));
	samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	samples.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
	memset(&depth, 0, sizeof(depth));
	depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	memset(&blend_color, 0, sizeof(blend_color));
	blend_color.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT;
	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.attachmentCount = 1;
	blend.pAttachments = &blend_color;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamic.dynamicStateCount = 2;
	dynamic.pDynamicStates = states;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
	info.stageCount = 2;
	info.pStages = stages;
	info.pVertexInputState = &input;
	info.pInputAssemblyState = &assembly;
	info.pViewportState = &viewport;
	info.pRasterizationState = &raster;
	info.pMultisampleState = &samples;
	info.pDepthStencilState = &depth;
	info.pColorBlendState = &blend;
	info.pDynamicState = &dynamic;
	info.layout = m->layout;
	info.renderPass = m->pass;

	for (c = 0; c < (m->clamp ? 2 : 1); c++)
	{
		raster.depthClampEnable = c ? VK_TRUE : VK_FALSE;
		for (d = 0; d < TU_DEPTH_COUNT; d++)
		{
			depth.depthTestEnable = d != TU_DEPTH_ALWAYS;
			depth.depthCompareOp = compares[d];
			for (k = 0; k < TU_CULL_COUNT; k++)
			{
				raster.cullMode = culls[k];
				for (t = 0; t < TU_TOPOLOGY_COUNT; t++)
				{
					assembly.topology = topologies[t];
					if (vkCreateGraphicsPipelines(m->vulkan->device, VK_NULL_HANDLE, 1, &info, NULL, &m->pipelines[c][d][k][t]) != VK_SUCCESS)
					{
						m->pipelines[c][d][k][t] = VK_NULL_HANDLE;
						return false;
					}
				}
			}
		}
	}
	if (!m->clamp)
		memcpy(m->pipelines[1], m->pipelines[0], sizeof(m->pipelines[0]));
	return true;
}

static bool can_draw(const VulkanContext *vulkan)
{
	const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT;
	VkFormatProperties props;

	vkGetPhysicalDeviceFormatProperties(vulkan->gpu, (VkFormat)MOTION_FORMAT, &props);
	if ((props.optimalTilingFeatures & needed) != needed)
		return false;
	vkGetPhysicalDeviceFormatProperties(vulkan->gpu, vulkan->depth_format, &props);
	return (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT) != 0;
}

vk_motion_t *vk_motion_create(VulkanContext *vulkan)
{
	vk_motion_t *m = can_draw(vulkan) ? (vk_motion_t *)calloc(1, sizeof(*m)) : NULL;
	bool ok;

	VkShaderModule vs, fs;

	if (!m)
		return NULL;
	m->vulkan = vulkan;
	m->clamp = vulkan->features.depthClamp != VK_FALSE;
	vs = create_shader(m, g_motionVertexSpirv, sizeof(g_motionVertexSpirv));
	fs = create_shader(m, g_motionFragmentSpirv, sizeof(g_motionFragmentSpirv));
	ok = vs && fs && create_pass(m) && create_layout(m) && create_pipelines(m, vs, fs);
	vkDestroyShaderModule(vulkan->device, vs, NULL);
	vkDestroyShaderModule(vulkan->device, fs, NULL);
	if (ok)
		return m;
	vk_motion_destroy(m);
	return NULL;
}

static void free_memory(void *arg)
{
	vk_motion_t *m = (vk_motion_t *)arg;
	int i;

	for (i = 0; i < TASKS; i++)
		RBUF_FREE(m->tasks[i].draws);
	free(m);
}

void vk_motion_destroy(vk_motion_t *m)
{
	int i;

	if (!m)
		return;
	free_sets(m);
	for (i = 0; i < (m->clamp ? 2 : 1) * TU_DEPTH_COUNT * TU_CULL_COUNT * TU_TOPOLOGY_COUNT; i++)
		vulkan_delete_pipeline(m->vulkan, &m->pipelines[0][0][0][0] + i);
	vulkan_delete_render_pass(m->vulkan, &m->pass);
	vulkan_delete_pipeline_layout(m->vulkan, &m->layout);
	/* The render thread may not have recorded the last ones yet. */
	vulkan_delete_by(m->vulkan, free_memory, m);
}

/* ---- Drawing ---- */

static void change_layout(VkCommandBuffer cmd, VkImage image, VkImageAspectFlags aspects, VkImageLayout from, VkImageLayout to)
{
	VkImageMemoryBarrier b;

	memset(&b, 0, sizeof(b));
	b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	b.srcAccessMask = from == VK_IMAGE_LAYOUT_UNDEFINED ? 0 : (VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT);
	b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
	b.oldLayout = from;
	b.newLayout = to;
	b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	b.image = image;
	b.subresourceRange.aspectMask = aspects;
	b.subresourceRange.levelCount = 1;
	b.subresourceRange.layerCount = 1;
	vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, NULL, 0, NULL, 1, &b);
}

/* The depth the frame left, as large as the picture */
static void copy_depth(const motion_task_t *task, VkCommandBuffer cmd)
{
	vkr_image_t *from = &task->source->depth;
	const VkImageAspectFlags aspects = depth_aspects(from->format);
	VkImageCopy copy;

	if (from->layout != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL)
	{
		change_layout(cmd, from->image, aspects, from->layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
		from->layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	}
	change_layout(cmd, task->set.depth.image, aspects, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	memset(&copy, 0, sizeof(copy));
	copy.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT;
	copy.srcSubresource.layerCount = 1;
	copy.srcOffset.x = task->frame.src_x;
	copy.srcOffset.y = task->frame.src_y;
	copy.dstSubresource = copy.srcSubresource;
	copy.extent.width = (u32)task->frame.width;
	copy.extent.height = (u32)task->frame.height;
	copy.extent.depth = 1;
	vkCmdCopyImage(cmd, from->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, task->set.depth.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
	change_layout(cmd, task->set.depth.image, aspects, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL);
}

/* The matrices are what the shader has as its constants. */
typedef char matrices_come_first[offsetof(tu_draw_t, cur) == 0 && offsetof(tu_draw_t, prev) == 16 * sizeof(float) ? 1 : -1];

static void draw_all(const motion_task_t *task, VkCommandBuffer cmd)
{
	const vk_motion_t *m = task->pass;
	const size_t count = RBUF_LEN(task->draws);
	VkPipeline bound = VK_NULL_HANDLE;
	size_t i;

	if (!count)
		return;
	vkCmdBindVertexBuffers(cmd, 0, 2, task->vertices, task->offsets);
	if (task->indices)
		vkCmdBindIndexBuffer(cmd, task->indices, task->indices_offset, VK_INDEX_TYPE_UINT16);
	for (i = 0; i < count; i++)
	{
		const tu_draw_t *d = &task->draws[i];
		const VkPipeline pipeline = m->pipelines[d->clamp ? 1 : 0][d->depth][d->cull][d->topology];
		VkViewport viewport;
		VkRect2D scissor;

		if (pipeline != bound)
			vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
		bound = pipeline;
		viewport.x = d->viewport[0];
		viewport.y = d->viewport[1];
		viewport.width = d->viewport[2];
		viewport.height = d->viewport[3];
		viewport.minDepth = 0.0f;
		viewport.maxDepth = 1.0f;
		scissor.offset.x = d->scissor[0];
		scissor.offset.y = d->scissor[1];
		scissor.extent.width = (u32)d->scissor[2];
		scissor.extent.height = (u32)d->scissor[3];
		vkCmdSetViewport(cmd, 0, 1, &viewport);
		vkCmdSetScissor(cmd, 0, 1, &scissor);
		vkCmdPushConstants(cmd, m->layout, VK_SHADER_STAGE_VERTEX_BIT, 0, sizeof(d->cur) + sizeof(d->prev), d);
		if (d->index_count)
			vkCmdDrawIndexed(cmd, d->index_count, 1, d->first_index, (s32)d->first_vertex, 0);
		else
			vkCmdDraw(cmd, d->vertex_count, 1, d->first_vertex, 0);
	}
}

static void describe(struct retro_hw_upscaler_image *to, const motion_image_t *i, VkFormat format, const tu_frame_t *frame)
{
	memset(to, 0, sizeof(*to));
	to->image = (uint64_t)i->image;
	to->view = (uint64_t)i->view;
	to->format = (unsigned)format;
	to->state = (unsigned)VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	to->width = (unsigned)frame->width;
	to->height = (unsigned)frame->height;
}

/* On the thread that records the frame's commands, in their order */
static void record(void *context, VkCommandBuffer cmd, vkr_frame_t *frame)
{
	const motion_task_t *task = (const motion_task_t *)context;
	const VkFormat format = task->source->depth.format;
	VkRenderPassBeginInfo begin;
	VkClearValue clears[2];

	struct retro_hw_upscaler_image motion, depth;

	(void)frame;
	copy_depth(task, cmd);
	memset(clears, 0, sizeof(clears));
	memset(&begin, 0, sizeof(begin));
	begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
	begin.renderPass = task->pass->pass;
	begin.framebuffer = task->set.framebuffer;
	begin.renderArea.extent.width = (u32)task->frame.width;
	begin.renderArea.extent.height = (u32)task->frame.height;
	begin.clearValueCount = 2;
	begin.pClearValues = clears;
	vkCmdBeginRenderPass(cmd, &begin, VK_SUBPASS_CONTENTS_INLINE);
	draw_all(task, cmd);
	vkCmdEndRenderPass(cmd);
	change_layout(cmd, task->set.depth.image, depth_aspects(format), VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
	describe(&motion, &task->set.motion, (VkFormat)MOTION_FORMAT, &task->frame);
	describe(&depth, &task->set.depth, format, &task->frame);
	tu_submit(&motion, &depth, &task->frame);
}

/* Written where they are drawn from: no copy of the frame's vertices in between */
static bool push_geometry(motion_task_t *task, const tu_frame_t *frame, vk_push_pool_t *vertices, vk_push_pool_t *indices)
{
	const u32 stride = 4 * sizeof(float);
	u8 *to[2];
	u32 offset;
	int i;

	task->vertices[0] = task->vertices[1] = task->indices = VK_NULL_HANDLE;
	if (frame->num_vertices)
	{
		for (i = 0; i < 2; i++)
		{
			to[i] = vk_push_alloc(vertices, frame->num_vertices * stride, 4, &task->vertices[i], &offset);
			if (!to[i])
				return false;
			task->offsets[i] = offset;
		}
		tu_frame_vertices(to[0], stride, to[1], stride);
	}
	if (frame->num_indices)
	{
		u8 *at = vk_push_alloc(indices, frame->num_indices * sizeof(u16), 4, &task->indices, &task->indices_offset);

		if (!at)
			return false;
		tu_frame_indices((uint16_t *)at);
	}
	return true;
}

void vk_motion_add(vk_motion_t *m, vk_render_manager_t *render, vkr_framebuffer_t *source, const tu_frame_t *frame,
	vk_push_pool_t *vertices, vk_push_pool_t *indices)
{
	u32 count = m->vulkan->presentation ? m->vulkan->presentation->count : VULKAN_FRAMES;
	motion_task_t *task = &m->tasks[m->next_task];
	vkr_callback_t callback;

	if (!source || !source->depth.image || source->samples != VK_SAMPLE_COUNT_1_BIT || source->layers != 1 || source->depth.format != m->vulkan->depth_format)
		return;
	if (frame->src_x < 0 || frame->src_y < 0 || frame->src_x + frame->width > source->width || frame->src_y + frame->height > source->height)
		return;
	count = MIN(MAX(count, 2), MAX_SETS);
	if ((frame->width != m->width || frame->height != m->height || count != m->set_count) && !create_sets(m, frame->width, frame->height, count))
		return;

	if (!RBUF_TRYFIT(task->draws, frame->num_draws) || !push_geometry(task, frame, vertices, indices))
		return;
	RBUF_RESIZE(task->draws, frame->num_draws);
	if (frame->num_draws)
		memcpy(task->draws, frame->draws, frame->num_draws * sizeof(*frame->draws));
	task->pass = m;
	task->source = source;
	task->frame = *frame;
	task->frame.draws = NULL;
	task->set = m->sets[m->next_set];
	m->next_set = (m->next_set + 1) % m->set_count;
	m->next_task = (m->next_task + 1) % TASKS;
	callback.record = record;
	callback.dispose = NULL;
	callback.context = task;
	vkr_add_callback(render, &callback, "motion vectors");
}
