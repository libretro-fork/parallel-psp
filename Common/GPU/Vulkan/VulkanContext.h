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

/* The Vulkan device, its memory, and what is deleted once the GPU is done with it */

#pragma once

#include <stddef.h>

#include <boolean.h>
#include <queues/mpsc_stack.h>
#include <retro_atomic.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/Vulkan/VulkanHeap.h"
#include "Common/GPU/Vulkan/VulkanLoader.h"

#ifdef __cplusplus
extern "C" {
#endif

enum
{
	VULKAN_VENDOR_NVIDIA = 0x10de,
	VULKAN_VENDOR_INTEL = 0x8086,
	VULKAN_VENDOR_AMD = 0x1002,
	VULKAN_VENDOR_ARM = 0x13b5,         /* Mali */
	VULKAN_VENDOR_QUALCOMM = 0x5143,
	VULKAN_VENDOR_IMGTEC = 0x1010,      /* PowerVR */
	VULKAN_VENDOR_APPLE = 0x106b,       /* through MoltenVK */
	VULKAN_VENDOR_MESA = 0x10005        /* lavapipe */
};

enum
{
	/* 1 for no frame overlap and thus minimal latency but worst performance. 2 is an OK compromise, while 3 performs
	 * best but risks slightly higher latency. */
	VULKAN_FRAMES = 3,
	VULKAN_IMAGES = 32                  /* that are presented in turn, at most */
};

/* ---- Where finished frames go ---- */

typedef struct VulkanContext VulkanContext;
typedef struct vulkan_presentation vulkan_presentation_t;

/* The frontend is the one that has the surface and the swapchain: it is handed each frame. */
typedef struct vulkan_presentation_ops
{
	/* Its images. They can be made again. */
	void (*destroy)(vulkan_presentation_t *p, VulkanContext *vulkan);
	/* NULL if they never change. This is asked before a frame is begun. */
	bool (*stale)(vulkan_presentation_t *p);
	/* New ones, when nothing uses the old ones any more but the frontend */
	bool (*recreate)(vulkan_presentation_t *p, VulkanContext *vulkan);
	/* Like vkAcquireNextImageKHR and vkQueuePresentKHR */
	VkResult (*acquire)(vulkan_presentation_t *p, VulkanContext *vulkan, VkSemaphore signal, u32 *index);
	VkResult (*present)(vulkan_presentation_t *p, VulkanContext *vulkan, u32 index, VkSemaphore wait);
	/* Around what was queued to present a frame, which another thread may do. NULL is fine, for both of them. */
	void (*begin)(vulkan_presentation_t *p);
	void (*end)(vulkan_presentation_t *p);
	/* The queue may be someone else's as well. NULL if not */
	void (*lock_queue)(vulkan_presentation_t *p);
	void (*unlock_queue)(vulkan_presentation_t *p);
} vulkan_presentation_ops_t;

struct vulkan_presentation
{
	const vulkan_presentation_ops_t *ops;
	VkFormat format;
	VkExtent2D extent;
	VkImageLayout layout;               /* that a finished image is left in */
	bool semaphores;                    /* Those of acquire and present are used. */
	u32 count;
	VkImage images[VULKAN_IMAGES];
};

/* ---- The device ---- */

typedef struct vulkan_deletion vulkan_deletion_t;

struct VulkanContext
{
	VkInstance instance;                /* the frontend's */
	VkPhysicalDevice *gpus;
	u32 gpu_count;

	VkPhysicalDevice gpu;
	VkPhysicalDeviceProperties props;
	VkPhysicalDeviceDepthStencilResolveProperties resolve;
	VkPhysicalDeviceMemoryProperties memory;
	VulkanExtensions extensions;
	u32 instance_version;

	VkDevice device;
	bool keep_device;                   /* The frontend destroys it. */
	VkPhysicalDeviceFeatures features;  /* that are on */
	bool provoking_last;                /* So is the one for that vertex. */
	VkFormat depth_format;
	bool depth_blit;                    /* from and to that format */
	bool fast;                          /* A very rough guess */
	VkQueue queue;
	u32 queue_family;
	VkQueueFlags queue_flags;

	/* Only the thread that records frames allocates and frees (the render thread hands readbacks to it, deletes are
	 * queued), so this takes no locks. */
	vk_heap_t heap;
	bool heap_ready;

	vulkan_presentation_t *presentation; /* NULL until there is one. There are no backbuffers without it. */

	int frame;
	int frames;                         /* in flight, of VULKAN_FRAMES */

	/* What is to be deleted, by any thread, and by frame once the one that recorded it has ended: that is done the next
	 * time it comes round. */
	mpsc_stack_t deletions;
	vulkan_deletion_t *of_frame[VULKAN_FRAMES];
	retro_atomic_ptr_t spare;           /* to use again */
};

typedef VkDevice (*vulkan_create_device_t)(VkPhysicalDevice gpu, void *user, const VkDeviceCreateInfo *info);

/* With the instance of the frontend, from zeros. VulkanLoadGlobalFunctions() comes before that. */
bool vulkan_init(VulkanContext *vulkan, VkInstance instance);
/* gpu may be VK_NULL_HANDLE, for the best one. extensions, features and create, which makes the device in place of
 * vkCreateDevice(), are the frontend's. Each can be left out. */
bool vulkan_create_device(VulkanContext *vulkan, VkPhysicalDevice gpu, const char *const *extensions, u32 extension_count,
	const VkPhysicalDeviceFeatures *features, vulkan_create_device_t create, void *user);
void vulkan_free(VulkanContext *vulkan);

/* Should almost never be used */
void vulkan_wait_idle(VulkanContext *vulkan);
void vulkan_lock_queue(VulkanContext *vulkan);
void vulkan_unlock_queue(VulkanContext *vulkan);

bool vulkan_memory_type(const VulkanContext *vulkan, u32 types, VkMemoryPropertyFlags wanted, u32 *index);
/* A program from the bank of those that were compiled ahead (BuiltinVulkanShaders.h). VK_NULL_HANDLE if it isn't there */
VkShaderModule vulkan_create_shader(VulkanContext *vulkan, VkShaderStageFlagBits stage, const char *source);

u32 vulkan_backbuffer_width(const VulkanContext *vulkan);
u32 vulkan_backbuffer_height(const VulkanContext *vulkan);

void vulkan_begin_frame(VulkanContext *vulkan);
void vulkan_end_frame(VulkanContext *vulkan);
/* Not while a frame is in progress */
void vulkan_set_frames(VulkanContext *vulkan, int frames);

/* ---- Deleting ---- */

/* Any thread. Each leaves VK_NULL_HANDLE, and does nothing if that was there. */
void vulkan_delete_desc_pool(VulkanContext *vulkan, VkDescriptorPool *pool);
void vulkan_delete_shader(VulkanContext *vulkan, VkShaderModule *shader);
void vulkan_delete_image_view(VulkanContext *vulkan, VkImageView *view);
void vulkan_delete_sampler(VulkanContext *vulkan, VkSampler *sampler);
void vulkan_delete_pipeline(VulkanContext *vulkan, VkPipeline *pipeline);
void vulkan_delete_pipeline_cache(VulkanContext *vulkan, VkPipelineCache *cache);
void vulkan_delete_render_pass(VulkanContext *vulkan, VkRenderPass *pass);
void vulkan_delete_framebuffer(VulkanContext *vulkan, VkFramebuffer *framebuffer);
void vulkan_delete_pipeline_layout(VulkanContext *vulkan, VkPipelineLayout *layout);
void vulkan_delete_desc_layout(VulkanContext *vulkan, VkDescriptorSetLayout *layout);
void vulkan_delete_buffer(VulkanContext *vulkan, VkBuffer *buffer, vk_heap_alloc_t *alloc);
void vulkan_delete_image(VulkanContext *vulkan, VkImage *image, vk_heap_alloc_t *alloc);
/* Calls that instead, before the others of the same time. It may delete more. */
void vulkan_delete_by(VulkanContext *vulkan, void (*func)(void *arg), void *arg);
/* All of it at once, when the GPU is idle */
void vulkan_delete_now(VulkanContext *vulkan);

/* ---- Names ---- */

const char *vulkan_format_name(VkFormat format);
/* ARM used to put a hash in place of the driver version. A simple heuristic */
bool vulkan_version_is_hash(const VkPhysicalDeviceProperties *props);

#ifdef __cplusplus
}
#endif
