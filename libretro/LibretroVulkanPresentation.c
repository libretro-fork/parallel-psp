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

#include <string.h>

#include <array/rbuf.h>

#include "libretro/LibretroVulkanPresentation.h"

#include "Common/LogC.h"
#include "Common/Thread/Parking.h"

#define SELF ((lrvk_presentation_t *)p)

static void free_image(VkDevice device, lrvk_image_t *i)
{
	vkDestroyImageView(device, i->view.image_view, NULL);
	vkDestroyImage(device, i->image, NULL);
	vkFreeMemory(device, i->memory, NULL);
	memset(i, 0, sizeof(*i));
}

/* Another frame has gone by. */
static void age_retired(lrvk_presentation_t *l, VkDevice device, bool all)
{
	const size_t count = RBUF_LEN(l->retired);
	size_t kept = 0;
	size_t i;

	for (i = 0; i < count; i++)
		if (all || --l->retired[i].frames <= 0)
			free_image(device, &l->retired[i]);
		else
			l->retired[kept++] = l->retired[i];
	if (count)
		RBUF_RESIZE(l->retired, kept);
}

static bool create_image(const lrvk_presentation_t *l, VulkanContext *context, lrvk_image_t *i)
{
	VkDevice device = context->device;
	VkMemoryDedicatedAllocateInfoKHR dedicated;
	VkMemoryRequirements needs;
	VkMemoryAllocateInfo alloc;
	VkImageCreateInfo info;
	VkImageViewCreateInfo *view = &i->view.create_info;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.flags = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = l->base.format;
	info.extent.width = l->base.extent.width;
	info.extent.height = l->base.extent.height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	if (vkCreateImage(device, &info, NULL, &i->image) != VK_SUCCESS)
	{
		i->image = VK_NULL_HANDLE;
		return false;
	}

	vkGetImageMemoryRequirements(device, i->image, &needs);
	memset(&alloc, 0, sizeof(alloc));
	alloc.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
	alloc.allocationSize = needs.size;
	if (context->extensions.KHR_dedicated_allocation)
	{
		memset(&dedicated, 0, sizeof(dedicated));
		dedicated.sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO_KHR;
		dedicated.image = i->image;
		alloc.pNext = &dedicated;
	}
	if (!vulkan_memory_type(context, needs.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &alloc.memoryTypeIndex))
		return false;
	if (vkAllocateMemory(device, &alloc, NULL, &i->memory) != VK_SUCCESS)
	{
		i->memory = VK_NULL_HANDLE;
		return false;
	}
	if (vkBindImageMemory(device, i->image, i->memory, 0) != VK_SUCCESS)
		return false;

	view->sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	view->image = i->image;
	view->viewType = VK_IMAGE_VIEW_TYPE_2D;
	view->format = l->base.format;
	view->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	view->subresourceRange.levelCount = 1;
	view->subresourceRange.layerCount = 1;
	i->view.image_layout = l->base.layout;
	if (vkCreateImageView(device, view, NULL, &i->view.image_view) != VK_SUCCESS)
	{
		i->view.image_view = VK_NULL_HANDLE;
		return false;
	}
	return true;
}

static void free_images(lrvk_presentation_t *l, VkDevice device)
{
	u32 i;

	for (i = 0; i < l->base.count; i++)
	{
		free_image(device, &l->images[i]);
		l->base.images[i] = VK_NULL_HANDLE;
	}
	l->base.count = 0;
	l->mask = 0;
}

static bool create_images(lrvk_presentation_t *l, VulkanContext *context)
{
	u32 count = 0;
	u32 i;

	l->mask = l->vulkan->get_sync_index_mask(l->vulkan->handle);
	/* The highest index counts, so there may be some that are never used. */
	while (count < VULKAN_IMAGES && l->mask >> count)
		count++;
	for (i = 0; i < count; i++)
	{
		l->base.count = i + 1;
		if (!create_image(l, context, &l->images[i]))
		{
			ERROR_LOG(LOG_G3D, "No memory for images of %ux%u for the frontend", (unsigned)l->base.extent.width, (unsigned)l->base.extent.height);
			free_images(l, context->device);
			return false;
		}
		l->base.images[i] = l->images[i].image;
	}
	return true;
}

static void set_pending(lrvk_presentation_t *l, int pending)
{
	retro_atomic_store_release_int(&l->pending, pending);
	if (!pending)
		parking_notify(&l->pending);
}

static void destroy(vulkan_presentation_t *p, VulkanContext *context)
{
	free_images(SELF, context->device);
	age_retired(SELF, context->device, true);
	set_pending(SELF, 0);
}

static u32 sync_mask(const lrvk_presentation_t *l)
{
	return l->vulkan->get_sync_index_mask(l->vulkan->handle);
}

static bool stale(vulkan_presentation_t *p)
{
	return sync_mask(SELF) != SELF->mask || SELF->wanted.width != p->extent.width || SELF->wanted.height != p->extent.height;
}

static bool recreate(vulkan_presentation_t *p, VulkanContext *context)
{
	u32 i;

	/* The frontend may still be reading the frame handed over last, and commands recorded for these images may not have
	 * run: they go some frames from now, with no wait. */
	for (i = 0; i < p->count; i++)
	{
		SELF->images[i].frames = 2 * VULKAN_FRAMES;
		if (!RBUF_TRYFIT(SELF->retired, RBUF_LEN(SELF->retired) + 1))
			return false;
		RBUF_PUSH(SELF->retired, SELF->images[i]);
		memset(&SELF->images[i], 0, sizeof(SELF->images[i]));
	}
	p->count = 0;
	p->extent = SELF->wanted;
	return create_images(SELF, context);
}

static bool is_index(const lrvk_presentation_t *l, u32 index)
{
	return index < l->base.count && (l->mask >> index & 1);
}

static VkResult acquire(vulkan_presentation_t *p, VulkanContext *context, VkSemaphore signal, u32 *index)
{
	(void)signal;
	if (sync_mask(SELF) != SELF->mask)
		return VK_ERROR_OUT_OF_DATE_KHR;
	SELF->vulkan->wait_sync_index(SELF->vulkan->handle);
	age_retired(SELF, context->device, false);
	*index = SELF->vulkan->get_sync_index(SELF->vulkan->handle);
	return is_index(SELF, *index) ? VK_SUCCESS : VK_ERROR_OUT_OF_DATE_KHR;
}

static VkResult present(vulkan_presentation_t *p, VulkanContext *context, u32 index, VkSemaphore wait)
{
	(void)context;
	(void)wait;
	if (sync_mask(SELF) != SELF->mask || !is_index(SELF, index))
		return VK_ERROR_OUT_OF_DATE_KHR;
	SELF->vulkan->set_image(SELF->vulkan->handle, &SELF->images[index].view, 0, NULL, SELF->vulkan->queue_index);
	return VK_SUCCESS;
}

static void begin(vulkan_presentation_t *p)
{
	set_pending(SELF, 1);
}

static void end(vulkan_presentation_t *p)
{
	set_pending(SELF, 0);
}

static void lock_queue(vulkan_presentation_t *p)
{
	SELF->vulkan->lock_queue(SELF->vulkan->handle);
}

static void unlock_queue(vulkan_presentation_t *p)
{
	SELF->vulkan->unlock_queue(SELF->vulkan->handle);
}

static const vulkan_presentation_ops_t ops = {
	destroy, stale, recreate, acquire, present, begin, end, lock_queue, unlock_queue
};

bool lrvk_init(lrvk_presentation_t *p, VulkanContext *context, const struct retro_hw_render_interface_vulkan *vulkan, VkFormat format,
	VkExtent2D extent)
{
	p->base.ops = &ops;
	p->base.format = format;
	p->base.extent = extent;
	p->base.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	/* With a queue that both use, they can't cross from one to the other meaningfully. */
	p->base.semaphores = false;
	p->vulkan = vulkan;
	p->wanted = extent;
	retro_atomic_int_init(&p->pending, 0);
	return create_images(p, context);
}

void lrvk_free(lrvk_presentation_t *p, VulkanContext *context)
{
	destroy(&p->base, context);
	RBUF_FREE(p->retired);
}

void lrvk_resize(lrvk_presentation_t *p, u32 width, u32 height)
{
	p->wanted.width = width;
	p->wanted.height = height;
}

void lrvk_wait(lrvk_presentation_t *p)
{
	parking_wait_for_zero(&p->pending);
}
