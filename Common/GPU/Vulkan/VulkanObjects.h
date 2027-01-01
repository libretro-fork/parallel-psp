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

/* Buffers, textures, barriers and descriptor pools for VulkanContext.h */

#pragma once

#include <boolean.h>

#include "Common/GPU/Vulkan/VulkanContext.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Barriers ---- */

/* Several for images, which go to the GPU as one */
typedef struct vk_barriers
{
	VkImageMemoryBarrier *images;       /* of array/rbuf.h */
	VkPipelineStageFlags src;
	VkPipelineStageFlags dst;
} vk_barriers_t;

/* Of its first level and layer, and its color. That can be changed until the next one is added. NULL without memory */
VkImageMemoryBarrier *vk_barriers_add(vk_barriers_t *b, VkImage image, VkImageLayout from, VkImageLayout to,
	VkAccessFlags src_access, VkAccessFlags dst_access, VkPipelineStageFlags src_stage, VkPipelineStageFlags dst_stage);
/* Finds access and stages from the layouts. Not universally usable, but works for what this draws. */
void vk_barriers_color(vk_barriers_t *b, VkImage image, VkImageLayout *layout, VkImageLayout to, int layers);
void vk_barriers_depth_stencil(vk_barriers_t *b, VkImage image, VkImageLayout *layout, VkImageLayout to, int layers);
/* Drops what is pending for an image that is going away. */
void vk_barriers_forget(vk_barriers_t *b, VkImage image);
void vk_barriers_flush(vk_barriers_t *b, VkCommandBuffer cmd);
void vk_barriers_free(vk_barriers_t *b);

/* ---- What is written each frame ---- */

typedef struct vk_push_block
{
	VkBuffer buffer;
	vk_heap_alloc_t alloc;
	u8 *data;
	u32 size;
	u32 used;
	int frame;                          /* -1: any may take it. */
	bool first;                         /* one of those each frame starts with, which stay */
	u32 last_used;
} vk_push_block_t;

/* Memory for vertices, uniforms and uploads. The frames share their blocks, so that a later one can use what an earlier
 * one needed once. For the thread that records */
typedef struct vk_push_pool
{
	VulkanContext *vulkan;
	const char *name;
	VkBufferUsageFlags usage;
	u32 block_size;
	u32 slack;
	vk_push_block_t *blocks;            /* of array/rbuf.h */
	u32 block;                          /* that is filled */
	u32 count;                          /* of frames */
} vk_push_pool_t;

/* Slack is reserved space at the end of each block, for decoders that write more than they have with their last store. */
void vk_push_init(vk_push_pool_t *p, VulkanContext *vulkan, const char *name, u32 block_size, u32 slack, VkBufferUsageFlags usage);
void vk_push_free(vk_push_pool_t *p);
void vk_push_begin_frame(vk_push_pool_t *p);
/* To be written right away. alignment is a power of two. It is okay to ask for 0 bytes. NULL without memory */
u8 *vk_push_alloc(vk_push_pool_t *p, u32 size, u32 alignment, VkBuffer *buffer, u32 *offset);
/* If you can write the data directly into memory from the above, do so. Returns the offset. */
u32 vk_push(vk_push_pool_t *p, const void *data, u32 size, u32 alignment, VkBuffer *buffer);
u32 vk_push_used(const vk_push_pool_t *p);

/* ---- Textures ---- */

typedef struct VulkanTexture
{
	VulkanContext *vulkan;
	VkImage image;
	vk_heap_alloc_t alloc;
	VkImageView view;
	VkImageView array_view;             /* the same as an array of one, if it isn't 3D */
	int width;
	int height;
	int depth;
	int levels;
	VkFormat format;
	VkImageUsageFlags usage;
	VkComponentMapping swizzle;
} VulkanTexture;

typedef struct vk_texture_desc
{
	int width;
	int height;
	int depth;
	int levels;
	VkFormat format;
	VkImageUsageFlags usage;
	const VkComponentMapping *swizzle;  /* NULL for none */
} vk_texture_desc_t;

/* From zeros. cmd takes it to layout, if that isn't VK_IMAGE_LAYOUT_UNDEFINED: VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL to
 * upload to, or VK_IMAGE_LAYOUT_GENERAL for a compute shader. */
bool vulkan_texture_create(VulkanTexture *t, VulkanContext *vulkan, const vk_texture_desc_t *desc, VkImageLayout layout,
	VkCommandBuffer cmd, const char *tag);
void vulkan_texture_free(VulkanTexture *t);
/* Whether it is what that would make, so that it can be uploaded to again in place of a new one */
bool vulkan_texture_matches(const VulkanTexture *t, const vk_texture_desc_t *desc);
/* Like a level of it, for a compute shader. To be deleted by the caller */
VkImageView vulkan_texture_level_view(const VulkanTexture *t, int level);

/* Copies from a buffer, as one if they can be. A region per level, usually */
typedef struct vk_copy_batch
{
	VkBuffer buffer;
	int count;
	VkBufferImageCopy copies[12];
} vk_copy_batch_t;

/* From zeros. stride is in pixels, slice is that of a 3D texture. */
void vk_copy_add(vk_copy_batch_t *b, VkCommandBuffer cmd, const VulkanTexture *t, int level, int width, int height, int slice,
	VkBuffer buffer, u32 offset, u32 stride);
void vk_copy_finish(vk_copy_batch_t *b, VkCommandBuffer cmd, const VulkanTexture *t);

/* Low-quality mipmaps by bilinear blit, but works okay. They and what was there before are then in
 * VK_IMAGE_LAYOUT_GENERAL. */
void vulkan_texture_generate_mips(const VulkanTexture *t, VkCommandBuffer cmd, int first, bool from_compute);
/* The last step, once it was filled by stage and is in layout */
void vulkan_texture_finish(const VulkanTexture *t, VkCommandBuffer cmd, VkPipelineStageFlags stage, VkImageLayout layout);
/* For updating levels later. Careful with the timelines! */
void vulkan_texture_begin_update(const VulkanTexture *t, VkCommandBuffer cmd, int levels);
void vulkan_texture_end_update(const VulkanTexture *t, vk_barriers_t *barriers, int levels);

/* ---- Descriptors ---- */

typedef enum vk_binding
{
	VK_BINDING_IMAGE_SAMPLER,
	VK_BINDING_DYNAMIC_UNIFORMS_VERTEX,
	VK_BINDING_DYNAMIC_UNIFORMS_ALL,
	VK_BINDING_STORAGE_BUFFER,          /* This and the others are for compute shaders. */
	VK_BINDING_STORAGE_IMAGE,
	VK_BINDING_UNIFORMS
} vk_binding_t;

enum { VK_MAX_BINDINGS = 5 };

VkDescriptorType vk_binding_type(vk_binding_t binding);
/* binding i is bindings[i]. VK_NULL_HANDLE if it fails */
VkDescriptorSetLayout vk_desc_layout_create(VulkanContext *vulkan, const vk_binding_t *bindings, int count);

/* Sets for one frame */
typedef struct vk_desc_pool
{
	VulkanContext *vulkan;
	const char *tag;
	VkDescriptorPool pool;
	VkDescriptorPoolSize sizes[VK_MAX_BINDINGS];    /* for one set */
	int size_count;
	u32 max;                            /* sets */
	u32 used;
} vk_desc_pool_t;

void vk_desc_pool_init(vk_desc_pool_t *p, VulkanContext *vulkan, const char *tag, const vk_binding_t *bindings, int count, u32 max);
/* When full, this goes on with a new one, of twice the size. */
bool vk_desc_pool_alloc(vk_desc_pool_t *p, VkDescriptorSet *sets, int count, const VkDescriptorSetLayout *layouts);
void vk_desc_pool_reset(vk_desc_pool_t *p);
void vk_desc_pool_free(vk_desc_pool_t *p);
/* When the GPU is done with it */
void vk_desc_pool_free_now(vk_desc_pool_t *p);

#ifdef __cplusplus
}
#endif
