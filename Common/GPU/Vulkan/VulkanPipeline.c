/* Copyright (c) 2015- PPSSPP Project.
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

#include "ppsspp_config.h"

#include <stdlib.h>
#include <string.h>

#include <array/rbuf.h>
#include <compat/posix_string.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "Common/GPU/Vulkan/VulkanRenderManager.h"

#include "Common/LogC.h"
#include "Common/Thread/Parking.h"
#include "Common/Thread/Workers.h"

/* ---- Render passes ---- */

typedef struct pass
{
	VkRenderPass handle;
	VkSampleCountFlagBits samples;
} pass_t;

VkSampleCountFlagBits vkr_samples(int level)
{
	return level > 0 && level <= 4 ? (VkSampleCountFlagBits)(1 << level) : VK_SAMPLE_COUNT_1_BIT;
}

static VkAttachmentLoadOp load_op(u8 load)
{
	return load == DRAW_LOAD_CLEAR ? VK_ATTACHMENT_LOAD_OP_CLEAR : load == DRAW_LOAD_KEEP ? VK_ATTACHMENT_LOAD_OP_LOAD :
																							VK_ATTACHMENT_LOAD_OP_DONT_CARE;
}

static VkAttachmentStoreOp store_op(bool drop)
{
	return drop ? VK_ATTACHMENT_STORE_OP_DONT_CARE : VK_ATTACHMENT_STORE_OP_STORE;
}

/* What is drawn to. Without resolve, or with it what that resolves to, whose contents don't matter before */
static void color_attachment(VkAttachmentDescription *a, const vkr_load_store_t *ops, VkSampleCountFlagBits samples, bool resolve)
{
	a->format = VK_FORMAT_R8G8B8A8_UNORM;
	a->samples = samples;
	a->loadOp = resolve ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : load_op(ops->color);
	a->storeOp = store_op(ops->drop_color);
	a->stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
	a->stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
	a->initialLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
	a->finalLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
}

static void depth_attachment(VkAttachmentDescription *a, const vkr_load_store_t *ops, VkFormat format, VkSampleCountFlagBits samples, bool resolve)
{
	a->format = format;
	a->samples = samples;
	a->loadOp = resolve ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : load_op(ops->depth);
	a->storeOp = store_op(ops->drop_depth);
	a->stencilLoadOp = resolve ? VK_ATTACHMENT_LOAD_OP_DONT_CARE : load_op(ops->stencil);
	a->stencilStoreOp = store_op(ops->drop_stencil);
	a->initialLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	a->finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
}

static void reference(VkAttachmentReference2KHR *r, u32 attachment, VkImageAspectFlags aspect)
{
	memset(r, 0, sizeof(*r));
	r->sType = VK_STRUCTURE_TYPE_ATTACHMENT_REFERENCE_2_KHR;
	r->attachment = attachment;
	r->layout = aspect == VK_IMAGE_ASPECT_COLOR_BIT ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	r->aspectMask = aspect;
}

static const u32 view_mask = 3;

/* It is the only one that needs vkCreateRenderPass2, to resolve depth. */
static VkResult create_multisampled(VulkanContext *vulkan, const vkr_load_store_t *ops, int type, VkSampleCountFlagBits samples, VkRenderPass *pass)
{
	const VkImageAspectFlags depth_stencil = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	const bool has_depth = VKR_PASS_HAS_DEPTH(type);
	const u32 single = has_depth ? 2 : 1;
	VkAttachmentDescription plain[4];
	VkAttachmentDescription2KHR attachments[4];
	VkAttachmentReference2KHR color;
	VkAttachmentReference2KHR depth;
	VkAttachmentReference2KHR color_resolve;
	VkAttachmentReference2KHR depth_resolve;
	VkSubpassDescriptionDepthStencilResolveKHR resolve;
	VkSubpassDescription2KHR subpass;
	VkRenderPassCreateInfo2KHR info;
	u32 i;

	memset(plain, 0, sizeof(plain));
	color_attachment(&plain[0], ops, VK_SAMPLE_COUNT_1_BIT, true);
	color_attachment(&plain[single], ops, samples, false);
	if (has_depth)
	{
		depth_attachment(&plain[1], ops, vulkan->depth_format, VK_SAMPLE_COUNT_1_BIT, true);
		depth_attachment(&plain[3], ops, vulkan->depth_format, samples, false);
	}
	memset(attachments, 0, sizeof(attachments));
	for (i = 0; i < single * 2; i++)
	{
		attachments[i].sType = VK_STRUCTURE_TYPE_ATTACHMENT_DESCRIPTION_2_KHR;
		attachments[i].format = plain[i].format;
		attachments[i].samples = plain[i].samples;
		attachments[i].loadOp = plain[i].loadOp;
		attachments[i].storeOp = plain[i].storeOp;
		attachments[i].stencilLoadOp = plain[i].stencilLoadOp;
		attachments[i].stencilStoreOp = plain[i].stencilStoreOp;
		attachments[i].initialLayout = plain[i].initialLayout;
		attachments[i].finalLayout = plain[i].finalLayout;
	}

	reference(&color, single, VK_IMAGE_ASPECT_COLOR_BIT);
	reference(&depth, 3, depth_stencil);
	reference(&color_resolve, 0, VK_IMAGE_ASPECT_COLOR_BIT);
	reference(&depth_resolve, 1, depth_stencil);

	memset(&subpass, 0, sizeof(subpass));
	subpass.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_2_KHR;
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.viewMask = (type & VKR_PASS_MULTIVIEW) ? view_mask : 0;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color;
	subpass.pResolveAttachments = &color_resolve;
	if (has_depth)
	{
		/* TODO: Some games might benefit from the other depth resolve modes when depth texturing. */
		memset(&resolve, 0, sizeof(resolve));
		resolve.sType = VK_STRUCTURE_TYPE_SUBPASS_DESCRIPTION_DEPTH_STENCIL_RESOLVE_KHR;
		resolve.depthResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT_KHR;
		resolve.stencilResolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT_KHR;
		resolve.pDepthStencilResolveAttachment = &depth_resolve;
		subpass.pDepthStencilAttachment = &depth;
		subpass.pNext = &resolve;
	}

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO_2_KHR;
	info.attachmentCount = single * 2;
	info.pAttachments = attachments;
	info.subpassCount = 1;
	info.pSubpasses = &subpass;
	if (type & VKR_PASS_MULTIVIEW)
	{
		info.correlatedViewMaskCount = 1;
		info.pCorrelatedViewMasks = &view_mask;
	}
	return vkCreateRenderPass2(vulkan->device, &info, NULL, pass);
}

static VkResult create_single(VulkanContext *vulkan, const vkr_load_store_t *ops, int type, VkRenderPass *pass)
{
	bool has_depth;
	VkAttachmentDescription attachments[2];
	VkSubpassDescription subpass;
	VkSubpassDependency deps[2];
	VkRenderPassMultiviewCreateInfoKHR multiview;
	VkRenderPassCreateInfo info;
	static const VkAttachmentReference color = { 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
	static const VkAttachmentReference depth = { 1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL };
	has_depth = VKR_PASS_HAS_DEPTH(type);

	memset(attachments, 0, sizeof(attachments));
	color_attachment(&attachments[0], ops, VK_SAMPLE_COUNT_1_BIT, false);
	if (has_depth)
		depth_attachment(&attachments[1], ops, vulkan->depth_format, VK_SAMPLE_COUNT_1_BIT, false);

	memset(&subpass, 0, sizeof(subpass));
	subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
	subpass.colorAttachmentCount = 1;
	subpass.pColorAttachments = &color;
	if (has_depth)
		subpass.pDepthStencilAttachment = &depth;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
	info.attachmentCount = has_depth ? 2 : 1;
	info.pAttachments = attachments;
	info.subpassCount = 1;
	info.pSubpasses = &subpass;

	if (type == VKR_PASS_BACKBUFFER)
	{
		attachments[0].format = vulkan->presentation->format;
		attachments[0].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		attachments[0].finalLayout = vulkan->presentation->layout;
		attachments[1].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

		/* There are no explicit transitions for these, so these do that. The first makes sure that writes to the depth image
		 * are done before the next ones. */
		memset(deps, 0, sizeof(deps));
		deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
		deps[0].srcStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		deps[0].dstStageMask = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		deps[0].srcAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		deps[0].dstAccessMask = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		deps[0].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
		deps[1].srcSubpass = VK_SUBPASS_EXTERNAL;
		deps[1].srcStageMask = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
		deps[1].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		deps[1].srcAccessMask = VK_ACCESS_MEMORY_READ_BIT;
		deps[1].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		deps[1].dependencyFlags = VK_DEPENDENCY_BY_REGION_BIT;
		info.dependencyCount = 2;
		info.pDependencies = deps;
	}
	else if (type & VKR_PASS_MULTIVIEW)
	{
		memset(&multiview, 0, sizeof(multiview));
		multiview.sType = VK_STRUCTURE_TYPE_RENDER_PASS_MULTIVIEW_CREATE_INFO_KHR;
		multiview.subpassCount = 1;
		multiview.pViewMasks = &view_mask;
		multiview.correlationMaskCount = 1;
		multiview.pCorrelationMasks = &view_mask;
		info.pNext = &multiview;
	}
	return vkCreateRenderPass(vulkan->device, &info, NULL, pass);
}

VkRenderPass vkr_render_pass(vk_render_manager_t *m, const vkr_load_store_t *ops, int type, VkSampleCountFlagBits samples)
{
	const int index = ((ops->color * 3 + ops->depth) * 3 + ops->stencil) * 8 + (ops->drop_color ? 4 : 0) + (ops->drop_depth ? 2 : 0) + (ops->drop_stencil ? 1 : 0);
	retro_atomic_ptr_t *slot = &m->passes[index * VKR_PASS_TYPES + type];
	VulkanContext *vulkan = m->vulkan;

	for (;;)
	{
		pass_t *now = (pass_t *)retro_atomic_load_acquire_ptr(slot);
		pass_t *mine;
		VkResult result;

		if (now && now->samples == samples)
			return now->handle;
		mine = (pass_t *)malloc(sizeof(*mine));
		if (!mine)
			return VK_NULL_HANDLE;
		mine->samples = samples;
		if (type & VKR_PASS_MULTISAMPLE)
			result = create_multisampled(vulkan, ops, type, samples, &mine->handle);
		else
			result = create_single(vulkan, ops, type, &mine->handle);
		if (result != VK_SUCCESS)
		{
			ERROR_LOG(LOG_G3D, "Can't create a render pass: %s", VulkanResultToString(result));
			free(mine);
			return VK_NULL_HANDLE;
		}
		if (retro_atomic_cas_ptr(slot, (void *)now, (void *)mine))
		{
			const VkRenderPass handle = mine->handle;

			/* It was for another number of samples. It goes after any reader. */
			if (now)
			{
				vulkan_delete_render_pass(vulkan, &now->handle);
				vulkan_delete_by(vulkan, free, now);
			}
			return handle;
		}
		/* Another thread got there first. Nothing else has seen this one. */
		vkDestroyRenderPass(vulkan->device, mine->handle, NULL);
		free(mine);
	}
}

/* ---- Framebuffers ---- */

static VkImageView image_view(VulkanContext *vulkan, const vkr_image_t *i, VkImageViewType type, VkImageAspectFlags aspects, int layer, int layers)
{
	VkImageViewCreateInfo info;
	VkImageView view;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info.image = i->image;
	info.viewType = type;
	info.format = i->format;
	info.subresourceRange.aspectMask = aspects;
	info.subresourceRange.levelCount = 1;
	info.subresourceRange.baseArrayLayer = layer;
	info.subresourceRange.layerCount = layers;
	if (vkCreateImageView(vulkan->device, &info, NULL, &view) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return view;
}

static bool create_image(vkr_framebuffer_t *fb, vkr_image_t *i, VkFormat format, VkSampleCountFlagBits samples, bool color)
{
	vk_render_manager_t *m = fb->manager;
	VulkanContext *vulkan = m->vulkan;
	const VkImageAspectFlags aspects = color ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
	const VkImageAspectFlags sampled = color ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT;
	VkImageMemoryBarrier *barrier;
	VkImageCreateInfo info;
	int n;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = format;
	info.extent.width = fb->width;
	info.extent.height = fb->height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = fb->layers;
	info.samples = samples;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	info.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	info.usage |= color ? VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT : VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
	if (samples == VK_SAMPLE_COUNT_1_BIT)
		info.usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
	if (vk_heap_create_image(&vulkan->heap, &info, VK_HEAP_DEVICE, &i->image, &i->alloc) != VK_SUCCESS)
	{
		i->image = VK_NULL_HANDLE;
		return false;
	}
	i->format = format;
	i->layers = fb->layers;

	i->target = image_view(vulkan, i, fb->layers == 1 ? VK_IMAGE_VIEW_TYPE_2D : VK_IMAGE_VIEW_TYPE_2D_ARRAY, aspects, 0, fb->layers);
	i->array = image_view(vulkan, i, VK_IMAGE_VIEW_TYPE_2D_ARRAY, sampled, 0, fb->layers);
	/* Useful when multipassing shaders that don't yet exist in a single-pass-stereo version */
	for (n = 0; n < fb->layers && n < (int)ARRAY_SIZE(i->of_layer); n++)
		i->of_layer[n] = image_view(vulkan, i, VK_IMAGE_VIEW_TYPE_2D, sampled, n, 1);
	if (!i->target || !i->array || !i->of_layer[0])
		return false;

	i->layout = color ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
	barrier = vk_barriers_add(&m->barriers, i->image, VK_IMAGE_LAYOUT_UNDEFINED, i->layout, 0,
		color ? VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT : VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
		color ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT : VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT);
	if (!barrier)
		return false;
	barrier->subresourceRange.aspectMask = aspects;
	barrier->subresourceRange.layerCount = fb->layers;
	return true;
}

static void free_image(VulkanContext *vulkan, vkr_image_t *i)
{
	vkDestroyImageView(vulkan->device, i->target, NULL);
	vkDestroyImageView(vulkan->device, i->array, NULL);
	vkDestroyImageView(vulkan->device, i->of_layer[0], NULL);
	vkDestroyImageView(vulkan->device, i->of_layer[1], NULL);
	if (i->image)
		vk_heap_destroy_image(&vulkan->heap, i->image, &i->alloc);
}

static void free_framebuffer(void *arg)
{
	vkr_framebuffer_t *fb = (vkr_framebuffer_t *)arg;
	VulkanContext *vulkan = fb->manager->vulkan;
	int i;

	for (i = 0; i < VKR_PASS_TYPES; i++)
		vkDestroyFramebuffer(vulkan->device, fb->handles[i], NULL);
	free_image(vulkan, &fb->color);
	free_image(vulkan, &fb->depth);
	free_image(vulkan, &fb->color_samples);
	free_image(vulkan, &fb->depth_samples);
	free(fb);
}

vkr_framebuffer_t *vkr_create_framebuffer(vk_render_manager_t *m, int width, int height, int layers, int samples_level, bool depth, const char *tag)
{
	vkr_framebuffer_t *fb = (vkr_framebuffer_t *)calloc(1, sizeof(*fb));
	const VkFormat color_format = VK_FORMAT_R8G8B8A8_UNORM;
	const VkFormat depth_format = m->vulkan->depth_format;
	bool ok;

	if (!fb)
		return NULL;
	fb->manager = m;
	fb->width = width;
	fb->height = height;
	fb->layers = layers;
	fb->samples = vkr_samples(samples_level);
	strlcpy(fb->tag, tag ? tag : "", sizeof(fb->tag));

	ok = create_image(fb, &fb->color, color_format, VK_SAMPLE_COUNT_1_BIT, true);
	if (ok && depth)
		ok = create_image(fb, &fb->depth, depth_format, VK_SAMPLE_COUNT_1_BIT, false);
	if (ok && fb->samples != VK_SAMPLE_COUNT_1_BIT)
	{
		ok = create_image(fb, &fb->color_samples, color_format, fb->samples, true);
		if (ok && depth)
			ok = create_image(fb, &fb->depth_samples, depth_format, fb->samples, false);
	}
	if (ok)
		return fb;

	ERROR_LOG(LOG_G3D, "No memory for a framebuffer of %dx%d (%s)", width, height, fb->tag);
	vk_barriers_forget(&m->barriers, fb->color.image);
	vk_barriers_forget(&m->barriers, fb->depth.image);
	vk_barriers_forget(&m->barriers, fb->color_samples.image);
	vk_barriers_forget(&m->barriers, fb->depth_samples.image);
	free_framebuffer(fb);
	return NULL;
}

void vkr_delete_framebuffer(vkr_framebuffer_t *fb)
{
	if (fb)
		vulkan_delete_by(fb->manager->vulkan, free_framebuffer, fb);
}

VkImageView vkr_framebuffer_target_view(const vkr_framebuffer_t *fb)
{
	return fb->samples == VK_SAMPLE_COUNT_1_BIT ? fb->color.target : fb->color_samples.target;
}

/* ---- Shaders ---- */

vkr_shader_t *vkr_create_shader(VulkanContext *vulkan, VkShaderStageFlagBits stage, const char *source)
{
	vkr_shader_t *s = (vkr_shader_t *)calloc(1, sizeof(*s));

	if (!s)
		return NULL;
	s->source = strdup(source);
	if (!s->source)
	{
		free(s);
		return NULL;
	}
	s->vulkan = vulkan;
	s->stage = stage;
	retro_atomic_int_init(&s->claimed, 0);
	retro_atomic_int_init(&s->pending, 1);
	return s;
}

static void log_source(const char *source)
{
	int line = 1;

	while (*source)
	{
		const size_t length = strcspn(source, "\n");

		ERROR_LOG(LOG_G3D, "%3d: %.*s", line++, (int)length, source);
		source += length;
		if (*source)
			source++;
	}
}

VkShaderModule vkr_shader_module(vkr_shader_t *s)
{
	if (retro_atomic_load_acquire_int(&s->pending) && retro_atomic_cas_int(&s->claimed, 0, 1))
	{
		s->module = vulkan_create_shader(s->vulkan, s->stage, s->source);
		if (!s->module)
		{
			ERROR_LOG(LOG_G3D, "This shader is not among those that were compiled ahead, or the driver doesn't take it:");
			log_source(s->source);
		}
		free(s->source);
		s->source = NULL;
		retro_atomic_store_release_int(&s->pending, 0);
		parking_notify(&s->pending);
	}
	parking_wait_for_zero(&s->pending);
	return s->module;
}

static void free_shader(void *arg)
{
	vkr_shader_t *s = (vkr_shader_t *)arg;

	vkDestroyShaderModule(s->vulkan->device, s->module, NULL);
	free(s->source);
	free(s);
}

void vkr_delete_shader(vkr_shader_t *s)
{
	if (s)
		vulkan_delete_by(s->vulkan, free_shader, s);
}

/* ---- Pipelines ---- */

static bool make_variant(vkr_variant_t *v)
{
	static const VkDynamicState dynamic[] = {
		VK_DYNAMIC_STATE_VIEWPORT,
		VK_DYNAMIC_STATE_SCISSOR,
		/* The three stencil states are a unit in other places as well. */
		VK_DYNAMIC_STATE_STENCIL_COMPARE_MASK,
		VK_DYNAMIC_STATE_STENCIL_WRITE_MASK,
		VK_DYNAMIC_STATE_STENCIL_REFERENCE
	};
	const vkr_pipeline_desc_t *desc = &v->pipeline->desc;
	VulkanContext *vulkan = v->pipeline->manager->vulkan;
	VkPipelineShaderStageCreateInfo stages[2];
	VkVertexInputBindingDescription vertices;
	VkPipelineVertexInputStateCreateInfo input;
	VkPipelineInputAssemblyStateCreateInfo assembly;
	VkPipelineViewportStateCreateInfo viewport;
	VkPipelineRasterizationProvokingVertexStateCreateInfoEXT provoking;
	VkPipelineRasterizationStateCreateInfo raster;
	VkPipelineMultisampleStateCreateInfo samples;
	VkPipelineDepthStencilStateCreateInfo depth;
	VkPipelineColorBlendStateCreateInfo blend;
	VkPipelineDynamicStateCreateInfo dynamics;
	VkDynamicState states[ARRAY_SIZE(dynamic) + 1];
	VkGraphicsPipelineCreateInfo info;
	VkResult result;
	int i;

	memset(stages, 0, sizeof(stages));
	stages[0].module = vkr_shader_module(desc->vs);
	stages[1].module = vkr_shader_module(desc->fs);
	if (!stages[0].module || !stages[1].module || !v->pass)
	{
		ERROR_LOG(LOG_G3D, "Failed creating graphics pipeline - missing shader modules or render pass (%s)", v->pipeline->tag);
		return false;
	}
	for (i = 0; i < 2; i++)
	{
		stages[i].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
		stages[i].stage = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
		stages[i].pName = "main";
	}

	memset(&vertices, 0, sizeof(vertices));
	vertices.stride = desc->stride;
	vertices.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
	memset(&input, 0, sizeof(input));
	input.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
	input.vertexBindingDescriptionCount = 1;
	input.pVertexBindingDescriptions = &vertices;
	input.vertexAttributeDescriptionCount = desc->attribute_count;
	input.pVertexAttributeDescriptions = desc->attributes;

	memset(&assembly, 0, sizeof(assembly));
	assembly.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
	assembly.topology = desc->topology;
#if PPSSPP_PLATFORM(MAC) || PPSSPP_PLATFORM(IOS)
	/* Metal requires primitive restart to be on to not warn - having it off simply isn't supported. */
	assembly.primitiveRestartEnable = desc->topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP || desc->topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN || desc->topology == VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;
#endif

	memset(&viewport, 0, sizeof(viewport));
	viewport.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
	viewport.viewportCount = 1;
	viewport.scissorCount = 1;

	memset(&raster, 0, sizeof(raster));
	raster.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
	raster.depthClampEnable = desc->depth_clamp;
	raster.polygonMode = VK_POLYGON_MODE_FILL;
	raster.cullMode = desc->cull;
	raster.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
	raster.lineWidth = 1.0f;
	if (vulkan->provoking_last)
	{
		memset(&provoking, 0, sizeof(provoking));
		provoking.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_PROVOKING_VERTEX_STATE_CREATE_INFO_EXT;
		provoking.provokingVertexMode = VK_PROVOKING_VERTEX_MODE_LAST_VERTEX_EXT;
		raster.pNext = &provoking;
	}

	memset(&samples, 0, sizeof(samples));
	samples.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
	samples.rasterizationSamples = (v->type & VKR_PASS_MULTISAMPLE) ? v->samples : VK_SAMPLE_COUNT_1_BIT;
	if ((v->type & VKR_PASS_MULTISAMPLE) && (desc->uses & VKR_USES_DISCARD))
	{
		/* Extreme quality */
		samples.sampleShadingEnable = VK_TRUE;
		samples.minSampleShading = 1.0f;
	}

	memset(&depth, 0, sizeof(depth));
	depth.sType = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
	depth.depthTestEnable = desc->depth_test;
	depth.depthWriteEnable = desc->depth_write;
	depth.depthCompareOp = desc->depth_op;
	depth.stencilTestEnable = desc->stencil_test;
	depth.front = desc->stencil;
	depth.back = desc->stencil;

	memset(&blend, 0, sizeof(blend));
	blend.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
	blend.logicOpEnable = desc->logic_op;
	blend.logicOp = desc->logic;
	blend.attachmentCount = 1;
	blend.pAttachments = &desc->blend;

	memset(&dynamics, 0, sizeof(dynamics));
	dynamics.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
	dynamics.dynamicStateCount = desc->stencil_test ? ARRAY_SIZE(dynamic) : 2;
	dynamics.pDynamicStates = states;
	memcpy(states, dynamic, sizeof(dynamic));
	if (desc->uses & VKR_USES_BLEND_COLOR)
		states[dynamics.dynamicStateCount++] = VK_DYNAMIC_STATE_BLEND_CONSTANTS;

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
	info.pDynamicState = &dynamics;
	info.layout = desc->layout->layout;
	info.renderPass = v->pass;
	result = vkCreateGraphicsPipelines(vulkan->device, desc->cache, 1, &info, NULL, &v->handle);
	/* Adreno gave VK_INCOMPLETE in Burnout, which the specification doesn't have. */
	if (result != VK_SUCCESS)
	{
		ERROR_LOG(LOG_G3D, "Failed creating graphics pipeline: %s (%s)", VulkanResultToString(result), v->pipeline->tag);
		v->handle = VK_NULL_HANDLE;
		return false;
	}
	return true;
}

static void make(vkr_variant_t *v)
{
	make_variant(v);
	retro_atomic_store_release_int(&v->pending, 0);
	parking_notify(&v->pending);
}

/* On a worker, for all that have the same shaders. Once the last of them isn't pending, they may be gone. */
static void make_group(void *arg)
{
	vkr_variant_t *v = (vkr_variant_t *)arg;
	vk_render_manager_t *m = v->pipeline->manager;
	int made = 0;

	while (v)
	{
		vkr_variant_t *next = v->next;

		make(v);
		made++;
		v = next;
	}
	if (retro_atomic_fetch_sub_int(&m->compiling, made) == made)
		parking_notify(&m->compiling);
}

static int by_shaders(const void *a, const void *b)
{
	const vkr_pipeline_desc_t *x = &(*(vkr_variant_t *const *)a)->pipeline->desc;
	const vkr_pipeline_desc_t *y = &(*(vkr_variant_t *const *)b)->pipeline->desc;

	if (x->vs != y->vs)
		return (size_t)x->vs < (size_t)y->vs ? -1 : 1;
	if (x->fs != y->fs)
		return (size_t)x->fs < (size_t)y->fs ? -1 : 1;
	return 0;
}

/* Those with the same pairs of shaders go to the same thread, which is better at least on NVIDIA. */
void vkr_compile_queued(vk_render_manager_t *m)
{
	const size_t count = RBUF_LEN(m->queued);
	size_t start;
	size_t end;

	if (count > 1)
		qsort(m->queued, count, sizeof(*m->queued), by_shaders);
	for (start = 0; start < count; start = end)
	{
		for (end = start + 1; end < count && by_shaders(&m->queued[start], &m->queued[end]) == 0; end++)
			m->queued[end - 1]->next = m->queued[end];
		m->queued[end - 1]->next = NULL;
		workers_compute(make_group, m->queued[start]);
	}
	RBUF_CLEAR(m->queued);
}

/* Any thread. The one there is, or a new one, which the caller has to get made then. NULL without memory */
static vkr_variant_t *claim(vkr_pipeline_t *p, int type, bool *created)
{
	retro_atomic_ptr_t *slot = &p->variants[type];
	vkr_variant_t *v = (vkr_variant_t *)retro_atomic_load_acquire_ptr(slot);

	*created = false;
	if (v)
		return v;
	v = (vkr_variant_t *)calloc(1, sizeof(*v));
	if (!v)
		return NULL;
	v->pipeline = p;
	v->type = type;
	retro_atomic_int_init(&v->pending, 1);
	if (retro_atomic_cas_ptr(slot, NULL, (void *)v))
	{
		*created = true;
		return v;
	}
	free(v);
	return (vkr_variant_t *)retro_atomic_load_acquire_ptr(slot);
}

void vkr_want_pipeline(vkr_pipeline_t *p, const vkr_load_store_t *ops, int type, VkSampleCountFlagBits samples)
{
	vk_render_manager_t *m = p->manager;
	vkr_variant_t *v;
	bool created;

	v = claim(p, type, &created);
	if (!created)
		return;
	v->samples = samples;
	v->pass = vkr_render_pass(m, ops, type, samples);
	retro_atomic_fetch_add_int(&m->compiling, 1);
	if (RBUF_TRYFIT(m->queued, RBUF_LEN(m->queued) + 1))
		RBUF_PUSH(m->queued, v);
	else
		make_group(v);
}

VkPipeline vkr_pipeline_handle(vkr_pipeline_t *p, VkRenderPass pass, int type, VkSampleCountFlagBits samples)
{
	vk_render_manager_t *m = p->manager;
	vkr_variant_t *v;
	bool created;

	v = claim(p, type, &created);
	if (!v)
		return VK_NULL_HANDLE;
	if (created)
	{
		/* When steps were merged, they didn't know the type of their pass yet as they ended, and so the wrong one was made.
		 * That doesn't happen all that much. */
		v->samples = samples;
		v->pass = pass;
		make(v);
		m->runner.made_at_bind++;
	}
	else if (retro_atomic_load_acquire_int(&v->pending))
	{
		parking_wait_for_zero(&v->pending);
		m->runner.waits++;
	}
	return v->handle;
}

vkr_pipeline_t *vkr_create_pipeline(vk_render_manager_t *m, const vkr_pipeline_desc_t *desc, u32 types, VkSampleCountFlagBits samples,
	bool later, const char *tag)
{
	vkr_pipeline_t *p;
	int type;
	static const vkr_load_store_t ops = { DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, false, true, true };
	p = (vkr_pipeline_t *)calloc(1, sizeof(*p));

	if (!p)
		return NULL;
	p->manager = m;
	p->desc = *desc;
	strlcpy(p->tag, tag, sizeof(p->tag));
	for (type = 0; type < VKR_PASS_TYPES; type++)
		retro_atomic_ptr_init(&p->variants[type], NULL);

	for (type = 0; type < VKR_PASS_TYPES; type++)
	{
		if (!(types >> type & 1))
			continue;
		/* These could be from a damaged cache. */
		if ((desc->uses & VKR_USES_DEPTH_STENCIL) && !VKR_PASS_HAS_DEPTH(type))
			continue;
		if (samples == VK_SAMPLE_COUNT_1_BIT && (type & VKR_PASS_MULTISAMPLE))
			continue;
		vkr_want_pipeline(p, &ops, type, type == VKR_PASS_BACKBUFFER ? VK_SAMPLE_COUNT_1_BIT : samples);
	}
	if (!later)
		vkr_compile_queued(m);
	return p;
}

static void free_variant(void *arg)
{
	vkr_variant_t *v = (vkr_variant_t *)arg;

	parking_wait_for_zero(&v->pending);
	vkDestroyPipeline(v->pipeline->manager->vulkan->device, v->handle, NULL);
	free(v);
}

static void free_pipeline(void *arg)
{
	vkr_pipeline_t *p = (vkr_pipeline_t *)arg;
	int type;

	for (type = 0; type < VKR_PASS_TYPES; type++)
	{
		void *v = retro_atomic_exchange_ptr(&p->variants[type], NULL);

		if (v)
			free_variant(v);
	}
	free(p);
}

void vkr_delete_pipeline(vkr_pipeline_t *p)
{
	if (p)
		vulkan_delete_by(p->manager->vulkan, free_pipeline, p);
}

void vkr_drop_multisampled(vkr_pipeline_t *p)
{
	int type;

	for (type = 0; type < VKR_PASS_TYPES; type++)
	{
		void *v = (type & VKR_PASS_MULTISAMPLE) ? retro_atomic_exchange_ptr(&p->variants[type], NULL) : NULL;

		if (v)
			vulkan_delete_by(p->manager->vulkan, free_variant, v);
	}
}

u32 vkr_pipeline_types(const vkr_pipeline_t *p)
{
	u32 types = 0;
	int type;

	for (type = 0; type < VKR_PASS_TYPES; type++)
		if (retro_atomic_load_acquire_ptr((retro_atomic_ptr_t *)&p->variants[type]))
			types |= 1u << type;
	return types;
}

bool vkr_compiling(vk_render_manager_t *m)
{
	return retro_atomic_load_acquire_int(&m->compiling) != 0;
}

void vkr_wait_for_pipelines(vk_render_manager_t *m)
{
	vkr_compile_queued(m);
	parking_wait_for_zero(&m->compiling);
}

/* ---- Layouts and their descriptors ---- */

vkr_layout_t *vkr_create_layout(vk_render_manager_t *m, const vk_binding_t *bindings, int count, const char *tag)
{
	vkr_layout_t *l = (vkr_layout_t *)calloc(1, sizeof(*l));
	VkPipelineLayoutCreateInfo info;
	int i;

	if (!l)
		return NULL;
	l->manager = m;
	l->count = count;
	memcpy(l->bindings, bindings, count * sizeof(*bindings));
	l->set_layout = vk_desc_layout_create(m->vulkan, bindings, count);
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
	info.setLayoutCount = 1;
	info.pSetLayouts = &l->set_layout;
	if (!l->set_layout || vkCreatePipelineLayout(m->vulkan->device, &info, NULL, &l->layout) != VK_SUCCESS)
	{
		vkDestroyDescriptorSetLayout(m->vulkan->device, l->set_layout, NULL);
		free(l);
		return NULL;
	}
	/* Some games go beyond 1024 and end up having to resize like GTA, but most stay below. */
	for (i = 0; i < VULKAN_FRAMES; i++)
		vk_desc_pool_init(&l->frames[i].pool, m->vulkan, tag, bindings, count, 1024);

	retro_atomic_ptr_init(&l->next, retro_atomic_load_relaxed_ptr(&m->layouts));
	retro_atomic_store_release_ptr(&m->layouts, (void *)l);
	return l;
}

/* The thread that records, as the only one that changes the list */
static void free_layout(void *arg)
{
	vkr_layout_t *l = (vkr_layout_t *)arg;
	vk_render_manager_t *m = l->manager;
	retro_atomic_ptr_t *link = &m->layouts;
	int i;

	while (retro_atomic_load_relaxed_ptr(link) != (void *)l)
		link = &((vkr_layout_t *)retro_atomic_load_relaxed_ptr(link))->next;
	(void)retro_atomic_exchange_ptr(link, retro_atomic_load_relaxed_ptr(&l->next));
	/* The render thread may still be at it. */
	retro_atomic_thread_fence_seq_cst();
	parking_wait_for_zero(&m->layouts_read);

	for (i = 0; i < VULKAN_FRAMES; i++)
	{
		vk_desc_pool_free_now(&l->frames[i].pool);
		RBUF_FREE(l->frames[i].descriptors);
		RBUF_FREE(l->frames[i].sets);
	}
	vkDestroyPipelineLayout(m->vulkan->device, l->layout, NULL);
	vkDestroyDescriptorSetLayout(m->vulkan->device, l->set_layout, NULL);
	free(l);
}

void vkr_delete_layout(vkr_layout_t *l)
{
	/* It has to stay in the list until the frames that were recorded with it have been run, or their descriptor sets never
	 * get written. */
	if (l)
		vulkan_delete_by(l->manager->vulkan, free_layout, l);
}

static void write_set(const vkr_layout_t *l, VkDescriptorSet set, const vkr_descriptor_t *d)
{
	VkWriteDescriptorSet writes[VK_MAX_BINDINGS];
	VkDescriptorImageInfo images[VK_MAX_BINDINGS];
	VkDescriptorBufferInfo buffers[VK_MAX_BINDINGS];
	u32 count = 0;
	int i;

	memset(writes, 0, sizeof(writes));
	for (i = 0; i < l->count; i++)
	{
		VkWriteDescriptorSet *w = &writes[count];

		/* or buffer */
		if (!d[i].image.view)
			continue;
		w->sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
		w->dstSet = set;
		w->dstBinding = i;
		w->descriptorCount = 1;
		w->descriptorType = vk_binding_type(l->bindings[i]);
		if (w->descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER)
		{
			images[count].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
			images[count].imageView = d[i].image.view;
			images[count].sampler = d[i].image.sampler;
			w->pImageInfo = &images[count];
		}
		else
		{
			/* The offset comes with the draw. */
			buffers[count].buffer = d[i].buffer.buffer;
			buffers[count].range = d[i].buffer.range;
			buffers[count].offset = d[i].buffer.offset;
			w->pBufferInfo = &buffers[count];
		}
		count++;
	}
	vkUpdateDescriptorSets(l->manager->vulkan->device, count, writes, 0, NULL);
}

static void write_sets(vkr_layout_t *l, int frame)
{
	const u32 count = (u32)RBUF_LEN(l->frames[frame].sets);
	const u32 first = l->frames[frame].written;
	const vkr_descriptor_t *d = l->frames[frame].descriptors;
	VkDescriptorSet *sets = l->frames[frame].sets;
	VkDescriptorSetLayout layouts[16];
	VkDescriptorSet fresh[ARRAY_SIZE(layouts)];
	u32 used = ARRAY_SIZE(layouts);
	u32 i;

	/* A sync waited for the GPU, if there were others before. */
	vk_desc_pool_reset(&l->frames[frame].pool);
	for (i = 0; i < ARRAY_SIZE(layouts); i++)
		layouts[i] = l->set_layout;
	for (i = first; i < count; i++)
	{
		const vkr_descriptor_t *mine = &d[i * l->count];

		/* The same as the last one, often. Looking further back doesn't seem to be needed. */
		if (i > first && memcmp(mine - l->count, mine, l->count * sizeof(*mine)) == 0)
		{
			sets[i] = sets[i - 1];
			continue;
		}
		if (used == ARRAY_SIZE(layouts))
		{
			if (!vk_desc_pool_alloc(&l->frames[frame].pool, fresh, ARRAY_SIZE(layouts), layouts))
				break;
			used = 0;
		}
		sets[i] = fresh[used++];
		write_set(l, sets[i], mine);
	}
	l->frames[frame].written = count;
}

/* The render thread */
void vkr_write_descriptors(vk_render_manager_t *m, int frame)
{
	vkr_layout_t *l;

	retro_atomic_fetch_add_int(&m->layouts_read, 1);
	retro_atomic_thread_fence_seq_cst();
	for (l = (vkr_layout_t *)retro_atomic_load_acquire_ptr(&m->layouts); l; l = (vkr_layout_t *)retro_atomic_load_acquire_ptr(&l->next))
		write_sets(l, frame);
	if (retro_atomic_fetch_sub_int(&m->layouts_read, 1) == 1)
		parking_notify(&m->layouts_read);
}

/* What the recording thread has left of the last time */
void vkr_reset_descriptors(vk_render_manager_t *m, int frame)
{
	vkr_layout_t *l;

	for (l = (vkr_layout_t *)retro_atomic_load_relaxed_ptr(&m->layouts); l; l = (vkr_layout_t *)retro_atomic_load_relaxed_ptr(&l->next))
	{
		l->frames[frame].written = 0;
		RBUF_CLEAR(l->frames[frame].sets);
		RBUF_CLEAR(l->frames[frame].descriptors);
	}
}
