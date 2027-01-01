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

#include <stdlib.h>
#include <string.h>

#include <array/rbuf.h>
#include <retro_miscellaneous.h>

#include "Common/GPU/Vulkan/VulkanObjects.h"

#include "Common/LogC.h"

/* ---- Barriers ---- */

static void fill_barrier(VkImageMemoryBarrier *m, VkImage image, VkImageLayout from, VkImageLayout to, VkAccessFlags src_access,
	VkAccessFlags dst_access)
{
	m->sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
	m->pNext = NULL;
	m->srcAccessMask = src_access;
	m->dstAccessMask = dst_access;
	m->oldLayout = from;
	m->newLayout = to;
	m->srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	m->dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
	m->image = image;
	m->subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	m->subresourceRange.baseMipLevel = 0;
	/* VK_REMAINING_MIP_LEVELS and the other would usually do, but really old Mali drivers have problems with those. */
	m->subresourceRange.levelCount = 1;
	m->subresourceRange.baseArrayLayer = 0;
	m->subresourceRange.layerCount = 1;
}

VkImageMemoryBarrier *vk_barriers_add(vk_barriers_t *b, VkImage image, VkImageLayout from, VkImageLayout to,
	VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage)
{
	const size_t count = RBUF_LEN(b->images);
	const size_t room = MAX(count + 1, 16);
	VkImageMemoryBarrier *m;

	if (!RBUF_TRYFIT(b->images, room))
		return NULL;
	RBUF_RESIZE(b->images, count + 1);
	m = &b->images[count];
	fill_barrier(m, image, from, to, src_access, dst_access);
	b->src |= src_stage;
	b->dst |= dst_stage;
	return m;
}

#define HARD_ACCESS (VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_SHADER_READ_BIT)

void vk_barriers_color(vk_barriers_t *b, VkImage image, VkImageLayout *layout, VkImageLayout to, int layers)
{
	VkAccessFlags src_access = 0;
	VkAccessFlags dst_access = 0;
	VkPipelineStageFlags src = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
	VkPipelineStageFlags dst = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
	VkImageMemoryBarrier *m;

	switch (*layout)
	{
	case VK_IMAGE_LAYOUT_UNDEFINED:
		break;
	case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
		src_access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		src = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		break;
	case VK_IMAGE_LAYOUT_GENERAL:
		/* Either from the Mali workaround, back to an attachment, or from a copy inside the image. This covers both. */
		src_access = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
		src = VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		break;
	case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
		/* Images are only sampled in fragment shaders. */
		src_access = VK_ACCESS_SHADER_READ_BIT;
		src = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
		src_access = VK_ACCESS_TRANSFER_WRITE_BIT;
		src = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
		src_access = VK_ACCESS_TRANSFER_READ_BIT;
		src = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	default:
		/* Sync hard. */
		src_access = HARD_ACCESS;
		break;
	}

	switch (to)
	{
	case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
		dst_access = VK_ACCESS_SHADER_READ_BIT;
		dst = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
		dst_access = VK_ACCESS_TRANSFER_READ_BIT;
		dst = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
		dst_access = VK_ACCESS_TRANSFER_WRITE_BIT;
		dst = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
		dst_access = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT;
		dst = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
		break;
	case VK_IMAGE_LAYOUT_GENERAL:
		/* For copies inside the image */
		dst_access = VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_TRANSFER_WRITE_BIT;
		dst = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	default:
		dst_access = HARD_ACCESS;
		break;
	}

	m = vk_barriers_add(b, image, *layout, to, src_access, dst_access, src, dst);
	if (m)
		m->subresourceRange.layerCount = layers;
	*layout = to;
}

void vk_barriers_depth_stencil(vk_barriers_t *b, VkImage image, VkImageLayout *layout, VkImageLayout to, int layers)
{
	VkAccessFlags src_access = 0;
	VkAccessFlags dst_access = 0;
	VkPipelineStageFlags src = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
	VkPipelineStageFlags dst = VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT;
	VkImageMemoryBarrier *m;

	switch (*layout)
	{
	case VK_IMAGE_LAYOUT_UNDEFINED:
		break;
	case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
		src_access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
		src = VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;
		break;
	case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
		src_access = VK_ACCESS_SHADER_READ_BIT;
		src = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
		src_access = VK_ACCESS_TRANSFER_WRITE_BIT;
		src = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
		src_access = VK_ACCESS_TRANSFER_READ_BIT;
		src = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	default:
		/* Sync hard. */
		src_access = HARD_ACCESS;
		break;
	}

	switch (to)
	{
	case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL:
		dst_access = VK_ACCESS_SHADER_READ_BIT;
		dst = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL:
		dst_access = VK_ACCESS_TRANSFER_READ_BIT;
		dst = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL:
		dst_access = VK_ACCESS_TRANSFER_WRITE_BIT;
		dst = VK_PIPELINE_STAGE_TRANSFER_BIT;
		break;
	case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
		dst_access = VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
		dst = VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT;
		break;
	default:
		dst_access = HARD_ACCESS;
		break;
	}

	m = vk_barriers_add(b, image, *layout, to, src_access, dst_access, src, dst);
	if (m)
	{
		m->subresourceRange.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
		m->subresourceRange.layerCount = layers;
	}
	*layout = to;
}

void vk_barriers_forget(vk_barriers_t *b, VkImage image)
{
	const size_t count = RBUF_LEN(b->images);
	size_t kept = 0;
	size_t i;

	for (i = 0; i < count; i++)
		if (b->images[i].image != image)
			b->images[kept++] = b->images[i];
	if (count)
		RBUF_RESIZE(b->images, kept);
}

void vk_barriers_flush(vk_barriers_t *b, VkCommandBuffer cmd)
{
	const u32 count = (u32)RBUF_LEN(b->images);

	if (count)
		vkCmdPipelineBarrier(cmd, b->src, b->dst, VK_DEPENDENCY_BY_REGION_BIT, 0, NULL, 0, NULL, count, b->images);
	RBUF_CLEAR(b->images);
	b->src = 0;
	b->dst = 0;
}

void vk_barriers_free(vk_barriers_t *b)
{
	RBUF_FREE(b->images);
}

/* ---- What is written each frame ---- */

/* in frames */
#define PUSH_KEEP 600

static bool new_block(vk_push_pool_t *p, u32 size, int frame, bool first)
{
	const size_t count = RBUF_LEN(p->blocks);
	VkBufferCreateInfo info;
	vk_push_block_t b;

	if (!RBUF_TRYFIT(p->blocks, count + 1))
		return false;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
	info.size = size;
	info.usage = p->usage;
	info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

	memset(&b, 0, sizeof(b));
	/* Coherent, so writes need no flush; mapped for the block's lifetime. */
	if (vk_heap_create_buffer(&p->vulkan->heap, &info, VK_HEAP_UPLOAD, &b.buffer, &b.alloc) != VK_SUCCESS)
	{
		ERROR_LOG(LOG_G3D, "%s: no memory for a block of %u bytes", p->name, (unsigned)size);
		return false;
	}
	b.data = (u8 *)b.alloc.mapped;
	b.size = size;
	b.frame = frame;
	b.first = first;
	b.last_used = p->count;
	RBUF_PUSH(p->blocks, b);
	return true;
}

void vk_push_init(vk_push_pool_t *p, VulkanContext *vulkan, const char *name, u32 block_size, u32 slack, VkBufferUsageFlags usage)
{
	int i;

	memset(p, 0, sizeof(*p));
	p->vulkan = vulkan;
	p->name = name;
	p->usage = usage;
	p->block_size = block_size;
	p->slack = slack;
	for (i = 0; i < VULKAN_FRAMES; i++)
		new_block(p, block_size, i, true);
	/* None of them, until a frame begins */
	p->block = (u32)RBUF_LEN(p->blocks);
}

static void delete_block(vk_push_pool_t *p, vk_push_block_t *b)
{
	vulkan_delete_buffer(p->vulkan, &b->buffer, &b->alloc);
}

void vk_push_free(vk_push_pool_t *p)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(p->blocks); i++)
		delete_block(p, &p->blocks[i]);
	RBUF_FREE(p->blocks);
	p->block = 0;
}

void vk_push_begin_frame(vk_push_pool_t *p)
{
	const u32 count = (u32)RBUF_LEN(p->blocks);
	u32 i;

	p->count++;
	p->block = count;
	for (i = 0; i < count; i++)
	{
		vk_push_block_t *b = &p->blocks[i];

		if (b->frame != p->vulkan->frame)
			continue;
		b->used = 0;
		if (b->first)
		{
			/* Each frame starts with its own, and there is one. */
			p->block = i;
			b->last_used = p->count;
		}
		else
			b->frame = -1;
	}

	/* A single pass of bubblesort moves the bigger ones earlier in the sequence. Over multiple frames this will quickly
	 * converge to the right order. */
	for (i = VULKAN_FRAMES; i + 1 < count; i++)
	{
		if (p->blocks[i].frame == -1 && p->blocks[i + 1].frame == -1 && p->blocks[i].size < p->blocks[i + 1].size)
		{
			const vk_push_block_t b = p->blocks[i];

			p->blocks[i] = p->blocks[i + 1];
			p->blocks[i + 1] = b;
		}
	}

	/* With lots of little ones, the last goes if it hasn't been used in a while. A few big ones stay. */
	if (count > VULKAN_FRAMES * 2 && p->blocks[count - 1].frame == -1 && p->count - p->blocks[count - 1].last_used > PUSH_KEEP)
	{
		delete_block(p, &p->blocks[count - 1]);
		RBUF_RESIZE(p->blocks, count - 1);
	}
}

/* Goes on with one that has room for size: the first that is this frame's, or nobody's. */
static bool next_block(vk_push_pool_t *p, u32 size)
{
	const u32 count = (u32)RBUF_LEN(p->blocks);
	const int frame = p->vulkan->frame;
	u32 larger = p->block_size * 2;

	for (p->block = p->block < count ? p->block + 1 : 0; p->block < count; p->block++)
	{
		vk_push_block_t *b = &p->blocks[p->block];

		if ((b->frame == frame || b->frame == -1) && b->size >= size && !b->used)
		{
			b->last_used = p->count;
			b->frame = frame;
			return true;
		}
	}
	while (larger < size)
		larger *= 2;
	return new_block(p, larger, frame, false);
}

u8 *vk_push_alloc(vk_push_pool_t *p, u32 size, u32 alignment, VkBuffer *buffer, u32 *offset)
{
	vk_push_block_t *b = p->block < RBUF_LEN(p->blocks) ? &p->blocks[p->block] : NULL;
	u32 at = b ? (b->used + alignment - 1) & ~(alignment - 1) : 0;

	if (!b || at + size + p->slack > b->size)
	{
		if (!next_block(p, size + p->slack))
		{
			*buffer = VK_NULL_HANDLE;
			*offset = 0;
			return NULL;
		}
		b = &p->blocks[p->block];
		at = 0;
	}
	b->used = at + size;
	*buffer = b->buffer;
	*offset = at;
	return b->data + at;
}

u32 vk_push(vk_push_pool_t *p, const void *data, u32 size, u32 alignment, VkBuffer *buffer)
{
	u32 offset;
	u8 *to = vk_push_alloc(p, size, alignment, buffer, &offset);

	if (to)
		memcpy(to, data, size);
	return offset;
}

u32 vk_push_used(const vk_push_pool_t *p)
{
	u32 used = 0;
	size_t i;

	for (i = 0; i < RBUF_LEN(p->blocks); i++)
		if (p->blocks[i].frame == p->vulkan->frame)
			used += p->blocks[i].used;
	return used;
}

/* ---- Textures ---- */

static const VkComponentMapping identity = {
	VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_IDENTITY
};

/* One barrier, for the first levels from base on */
static void texture_barrier(const VulkanTexture *t, VkCommandBuffer cmd, int base, int levels, VkImageLayout from, VkImageLayout to,
	VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src, VkPipelineStageFlags dst)
{
	VkImageMemoryBarrier m;

	fill_barrier(&m, t->image, from, to, src_access, dst_access);
	m.subresourceRange.baseMipLevel = base;
	m.subresourceRange.levelCount = levels;
	vkCmdPipelineBarrier(cmd, src, dst, 0, 0, NULL, 0, NULL, 1, &m);
}

static VkImageView create_view(const VulkanTexture *t, VkImageViewType type, int base, int levels, const VkComponentMapping *swizzle)
{
	VkImageViewCreateInfo info;
	VkImageView view;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
	info.image = t->image;
	info.viewType = type;
	info.format = t->format;
	info.components = *swizzle;
	info.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	info.subresourceRange.baseMipLevel = base;
	info.subresourceRange.levelCount = levels;
	info.subresourceRange.layerCount = 1;
	if (vkCreateImageView(t->vulkan->device, &info, NULL, &view) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return view;
}

bool vulkan_texture_create(VulkanTexture *t, VulkanContext *vulkan, const vk_texture_desc_t *desc, VkImageLayout layout,
	VkCommandBuffer cmd, const char *tag)
{
	const int largest = (int)vulkan->props.limits.maxImageDimension2D;
	VkImageCreateInfo info;
	VkResult result;

	if (desc->width <= 0 || desc->height <= 0 || desc->levels <= 0)
	{
		ERROR_LOG(LOG_G3D, "Can't create a zero-size texture (%s)", tag);
		return false;
	}
	if (desc->width > largest || desc->height > largest)
	{
		ERROR_LOG(LOG_G3D, "Can't create a texture of format %s this large (%dx%d, at most %d: %s)",
			vulkan_format_name(desc->format), desc->width, desc->height, largest, tag);
		return false;
	}
	t->vulkan = vulkan;
	t->width = desc->width;
	t->height = desc->height;
	t->depth = desc->depth;
	t->levels = desc->levels;
	t->format = desc->format;
	t->usage = desc->usage;
	t->swizzle = desc->swizzle ? *desc->swizzle : identity;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
	info.imageType = desc->depth > 1 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
	info.format = desc->format;
	info.extent.width = desc->width;
	info.extent.height = desc->height;
	info.extent.depth = desc->depth;
	info.mipLevels = desc->levels;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.tiling = VK_IMAGE_TILING_OPTIMAL;
	info.usage = desc->usage;
	info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
	result = vk_heap_create_image(&vulkan->heap, &info, VK_HEAP_DEVICE, &t->image, &t->alloc);
	if (result != VK_SUCCESS)
	{
		ERROR_LOG(LOG_G3D, "Can't create an image: %s (%s)", VulkanResultToString(result), tag);
		t->image = VK_NULL_HANDLE;
		return false;
	}
	t->view = create_view(t, desc->depth > 1 ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D, 0, desc->levels, &t->swizzle);
	if (desc->depth <= 1)
		t->array_view = create_view(t, VK_IMAGE_VIEW_TYPE_2D_ARRAY, 0, desc->levels, &t->swizzle);
	if (!t->view)
	{
		ERROR_LOG(LOG_G3D, "Can't create an image view (%s)", tag);
		vulkan_texture_free(t);
		return false;
	}

	if (layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
		texture_barrier(t, cmd, 0, desc->levels, VK_IMAGE_LAYOUT_UNDEFINED, layout, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	else if (layout == VK_IMAGE_LAYOUT_GENERAL)
		texture_barrier(t, cmd, 0, desc->levels, VK_IMAGE_LAYOUT_UNDEFINED, layout, 0, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT,
			VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT);
	return true;
}

void vulkan_texture_free(VulkanTexture *t)
{
	if (!t->vulkan)
		return;
	vulkan_delete_image_view(t->vulkan, &t->view);
	vulkan_delete_image_view(t->vulkan, &t->array_view);
	vulkan_delete_image(t->vulkan, &t->image, &t->alloc);
}

bool vulkan_texture_matches(const VulkanTexture *t, const vk_texture_desc_t *desc)
{
	const VkComponentMapping *s = desc->swizzle ? desc->swizzle : &identity;

	return t->image && t->width == desc->width && t->height == desc->height && t->depth == desc->depth && t->levels == desc->levels && t->format == desc->format && t->usage == desc->usage && t->swizzle.r == s->r && t->swizzle.g == s->g && t->swizzle.b == s->b && t->swizzle.a == s->a;
}

VkImageView vulkan_texture_level_view(const VulkanTexture *t, int level)
{
	return create_view(t, VK_IMAGE_VIEW_TYPE_2D, level, 1, &identity);
}

void vk_copy_finish(vk_copy_batch_t *b, VkCommandBuffer cmd, const VulkanTexture *t)
{
	if (b->count)
		vkCmdCopyBufferToImage(cmd, b->buffer, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, b->count, b->copies);
	b->count = 0;
}

void vk_copy_add(vk_copy_batch_t *b, VkCommandBuffer cmd, const VulkanTexture *t, int level, int width, int height, int slice,
	VkBuffer buffer, u32 offset, u32 stride)
{
	VkBufferImageCopy *c;

	if (b->count == ARRAY_SIZE(b->copies) || (b->count && b->buffer != buffer))
		vk_copy_finish(b, cmd, t);
	b->buffer = buffer;
	c = &b->copies[b->count++];
	c->bufferOffset = offset;
	c->bufferRowLength = stride;
	c->bufferImageHeight = 0;
	c->imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
	c->imageSubresource.mipLevel = level;
	c->imageSubresource.baseArrayLayer = 0;
	c->imageSubresource.layerCount = 1;
	c->imageOffset.x = 0;
	c->imageOffset.y = 0;
	c->imageOffset.z = slice;
	c->imageExtent.width = width;
	c->imageExtent.height = height;
	c->imageExtent.depth = 1;
}

void vulkan_texture_generate_mips(const VulkanTexture *t, VkCommandBuffer cmd, int first, bool from_compute)
{
	int level;

	/* What is there can be read, and the rest be written. */
	if (from_compute)
		texture_barrier(t, cmd, 0, first, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_SHADER_WRITE_BIT,
			VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	else
		texture_barrier(t, cmd, 0, first, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	texture_barrier(t, cmd, first, t->levels - first, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

	for (level = first; level < t->levels; level++)
	{
		VkImageBlit blit;

		memset(&blit, 0, sizeof(blit));
		blit.srcSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
		blit.srcSubresource.layerCount = 1;
		blit.srcSubresource.mipLevel = level - 1;
		blit.srcOffsets[1].x = MAX(t->width >> (level - 1), 1);
		blit.srcOffsets[1].y = MAX(t->height >> (level - 1), 1);
		blit.srcOffsets[1].z = 1;
		blit.dstSubresource = blit.srcSubresource;
		blit.dstSubresource.mipLevel = level;
		blit.dstOffsets[1].x = MAX(t->width >> level, 1);
		blit.dstOffsets[1].y = MAX(t->height >> level, 1);
		blit.dstOffsets[1].z = 1;
		vkCmdBlitImage(cmd, t->image, VK_IMAGE_LAYOUT_GENERAL, t->image, VK_IMAGE_LAYOUT_GENERAL, 1, &blit, VK_FILTER_LINEAR);
		texture_barrier(t, cmd, level, 1, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL, VK_ACCESS_TRANSFER_WRITE_BIT,
			VK_ACCESS_TRANSFER_READ_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
	}
}

void vulkan_texture_finish(const VulkanTexture *t, VkCommandBuffer cmd, VkPipelineStageFlags stage, VkImageLayout layout)
{
	texture_barrier(t, cmd, 0, t->levels, layout, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
		stage == VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT ? VK_ACCESS_SHADER_WRITE_BIT : VK_ACCESS_TRANSFER_WRITE_BIT,
		VK_ACCESS_SHADER_READ_BIT, stage, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

void vulkan_texture_begin_update(const VulkanTexture *t, VkCommandBuffer cmd, int levels)
{
	texture_barrier(t, cmd, 0, levels, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
}

void vulkan_texture_end_update(const VulkanTexture *t, vk_barriers_t *barriers, int levels)
{
	VkImageMemoryBarrier *m = vk_barriers_add(barriers, t->image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
		VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

	if (m)
		m->subresourceRange.levelCount = levels;
}

/* ---- Descriptors ---- */

static const struct
{
	VkDescriptorType type;
	VkShaderStageFlags stages;
} bindings_of[] = {
	{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_SHADER_STAGE_FRAGMENT_BIT },
	{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT },
	{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT },
	{ VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT },
	{ VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_SHADER_STAGE_COMPUTE_BIT },
	{ VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT }
};

VkDescriptorType vk_binding_type(vk_binding_t binding)
{
	return bindings_of[binding].type;
}

VkDescriptorSetLayout vk_desc_layout_create(VulkanContext *vulkan, const vk_binding_t *bindings, int count)
{
	VkDescriptorSetLayoutBinding b[VK_MAX_BINDINGS];
	VkDescriptorSetLayoutCreateInfo info;
	VkDescriptorSetLayout layout;
	int i;

	memset(b, 0, sizeof(b));
	for (i = 0; i < count; i++)
	{
		b[i].binding = i;
		b[i].descriptorCount = 1;
		b[i].descriptorType = bindings_of[bindings[i]].type;
		b[i].stageFlags = bindings_of[bindings[i]].stages;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
	info.bindingCount = count;
	info.pBindings = b;
	if (vkCreateDescriptorSetLayout(vulkan->device, &info, NULL, &layout) != VK_SUCCESS)
		return VK_NULL_HANDLE;
	return layout;
}

static void make_pool(vk_desc_pool_t *p)
{
	VkDescriptorPoolSize sizes[VK_MAX_BINDINGS];
	VkDescriptorPoolCreateInfo info;
	int i;

	vulkan_delete_desc_pool(p->vulkan, &p->pool);
	for (i = 0; i < p->size_count; i++)
	{
		sizes[i].type = p->sizes[i].type;
		sizes[i].descriptorCount = p->sizes[i].descriptorCount * p->max;
	}
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
	info.maxSets = p->max;
	info.poolSizeCount = p->size_count;
	info.pPoolSizes = sizes;
	if (vkCreateDescriptorPool(p->vulkan->device, &info, NULL, &p->pool) != VK_SUCCESS)
		p->pool = VK_NULL_HANDLE;
	p->used = 0;
}

void vk_desc_pool_init(vk_desc_pool_t *p, VulkanContext *vulkan, const char *tag, const vk_binding_t *bindings, int count, u32 max)
{
	int i;
	int n;

	memset(p, 0, sizeof(*p));
	p->vulkan = vulkan;
	p->tag = tag;
	p->max = max;
	for (i = 0; i < count; i++)
	{
		const VkDescriptorType type = bindings_of[bindings[i]].type;

		for (n = 0; n < p->size_count && p->sizes[n].type != type; n++)
			;
		if (n == p->size_count)
			p->sizes[p->size_count++].type = type;
		p->sizes[n].descriptorCount++;
	}
	make_pool(p);
}

static VkResult alloc_sets(vk_desc_pool_t *p, VkDescriptorSet *sets, int count, const VkDescriptorSetLayout *layouts)
{
	VkDescriptorSetAllocateInfo info;

	if (!p->pool)
		return VK_ERROR_OUT_OF_DEVICE_MEMORY;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
	info.descriptorPool = p->pool;
	info.descriptorSetCount = count;
	info.pSetLayouts = layouts;
	return vkAllocateDescriptorSets(p->vulkan->device, &info, sets);
}

bool vk_desc_pool_alloc(vk_desc_pool_t *p, VkDescriptorSet *sets, int count, const VkDescriptorSetLayout *layouts)
{
	if (!p->pool || p->used + count > p->max)
	{
		if (p->pool)
			p->max *= 2;
		INFO_LOG(LOG_G3D, "Descriptor pool %s: %u sets from now on", p->tag, (unsigned)p->max);
		make_pool(p);
	}
	if (alloc_sets(p, sets, count, layouts) != VK_SUCCESS)
	{
		/* It shouldn't get fragmented, as it is wiped every frame, but that is what some drivers say. */
		WARN_LOG(LOG_G3D, "Descriptor pool %s failed: making it again", p->tag);
		make_pool(p);
		if (alloc_sets(p, sets, count, layouts) != VK_SUCCESS)
			return false;
	}
	p->used += count;
	return true;
}

void vk_desc_pool_reset(vk_desc_pool_t *p)
{
	if (p->pool && p->used)
		vkResetDescriptorPool(p->vulkan->device, p->pool, 0);
	p->used = 0;
}

void vk_desc_pool_free(vk_desc_pool_t *p)
{
	if (p->vulkan)
		vulkan_delete_desc_pool(p->vulkan, &p->pool);
}

void vk_desc_pool_free_now(vk_desc_pool_t *p)
{
	if (p->pool)
		vkDestroyDescriptorPool(p->vulkan->device, p->pool, NULL);
	p->pool = VK_NULL_HANDLE;
}
