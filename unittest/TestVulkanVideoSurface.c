/* Copyright (c) 2012- PPSSPP Project.
 * SPDX-License-Identifier: GPL-2.0-or-later */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

#include "ppsspp_config.h"
#include "unittest/UnitTest.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Core/Config.h"
#include "Core/HW/VideoMemory.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/HLE/sceVideocodec.h"
#include "Core/HLE/sceMpegbase.h"
#include "Core/HLE/MpegCscRow.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/FramebufferManagerCommon.h"

#include "Common/CommonFuncs.h"
#include "Common/Thread/Workers.h"

#include <array/rbuf.h>
#include <formats/image.h>

#ifdef _WIN32
#include "Common/CommonWindows.h"
#else
#include <dlfcn.h>
#endif

#define WIDTH 34
#define HEIGHT 18
#define STRIDE 40

#define START(s, type) do { memset(&(s), 0, sizeof(s)); (s).sType = VK_STRUCTURE_TYPE_##type; } while (0)

static PFN_vkGetInstanceProcAddr load_vulkan(void)
{
#ifdef _WIN32
	HMODULE library = LoadLibraryA("vulkan-1.dll");

	return library ? (PFN_vkGetInstanceProcAddr)GetProcAddress(library, "vkGetInstanceProcAddr") : NULL;
#else
	static const char *const names[] = { "libvulkan.so.1", "libvulkan.so", "libvulkan.dylib", "libMoltenVK.dylib" };
	PFN_vkGetInstanceProcAddr get = NULL;
	int i;

	for (i = 0; i < ARRAY_SIZE(names) && !get; i++)
	{
		void *library = dlopen(names[i], RTLD_NOW | RTLD_LOCAL);
		if (library)
			*(void **)&get = dlsym(library, "vkGetInstanceProcAddr");
	}
	return get;
#endif
}

static VkInstance create_instance(void)
{
	static const char *const extension = VK_KHR_SURFACE_EXTENSION_NAME;  /* for the swapchain extension of the device */
	uint32_t version = VK_API_VERSION_1_0;
	VkApplicationInfo app;
	VkInstanceCreateInfo info;
	VkInstance instance = VK_NULL_HANDLE;
	if (vkEnumerateInstanceVersion)
		vkEnumerateInstanceVersion(&version);
	START(app, APPLICATION_INFO);
	app.pApplicationName = "VideoSurfaceTest";
	app.apiVersion = MIN(version, (uint32_t)VK_API_VERSION_1_4);
	START(info, INSTANCE_CREATE_INFO);
	info.pApplicationInfo = &app;
	info.enabledExtensionCount = 1;
	info.ppEnabledExtensionNames = &extension;
	return vkCreateInstance(&info, NULL, &instance) == VK_SUCCESS ? instance : VK_NULL_HANDLE;
}

/* Stands in for the frontend: a few images that frames are rendered into and left
 * in. Acquiring and presenting only signal and wait on the frame's semaphores, with empty submits, so
 * the rest of the frame synchronization works as with the frontend. */
typedef struct offscreen
{
	vulkan_presentation_t base;  /* first */
	vk_heap_alloc_t memory[2];
	u32 next;
} offscreen_t;

static void destroy_images(vulkan_presentation_t *p, VulkanContext *vulkan)
{
	u32 i;

	for (i = 0; i < p->count; i++)
		vk_heap_destroy_image(&vulkan->heap, p->images[i], &((offscreen_t *)p)->memory[i]);
	p->count = 0;
}

static bool never_stale(vulkan_presentation_t *p)
{
	(void)p;
	return false;
}

static bool recreate(vulkan_presentation_t *p, VulkanContext *vulkan)
{
	(void)p;
	(void)vulkan;
	return true;
}

static VkResult acquire(vulkan_presentation_t *p, VulkanContext *vulkan, VkSemaphore signal, u32 *index)
{
	VkSubmitInfo submit;
	/* The queue runs in order, so an image is free again by the time later work reaches it. */
	*index = ((offscreen_t *)p)->next++ % p->count;
	START(submit, SUBMIT_INFO);
	submit.signalSemaphoreCount = 1;
	submit.pSignalSemaphores = &signal;
	return vkQueueSubmit(vulkan->queue, 1, &submit, VK_NULL_HANDLE);
}

/* Nothing to show it on, so just consume the semaphore. */
static VkResult present(vulkan_presentation_t *p, VulkanContext *vulkan, u32 index, VkSemaphore wait)
{
	static const VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	VkSubmitInfo submit;
	(void)p;
	(void)index;
	START(submit, SUBMIT_INFO);
	submit.waitSemaphoreCount = 1;
	submit.pWaitSemaphores = &wait;
	submit.pWaitDstStageMask = &stage;
	return vkQueueSubmit(vulkan->queue, 1, &submit, VK_NULL_HANDLE);
}

static const vulkan_presentation_ops_t offscreen_ops = { destroy_images, never_stale, recreate, acquire, present, NULL, NULL, NULL, NULL };

static bool create_offscreen(offscreen_t *p, VulkanContext *vulkan, u32 width, u32 height)
{
	VkImageCreateInfo info;
	int i;

	p->base.ops = &offscreen_ops;
	p->base.format = VK_FORMAT_B8G8R8A8_UNORM;
	p->base.extent.width = width;
	p->base.extent.height = height;
	p->base.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	p->base.semaphores = true;
	START(info, IMAGE_CREATE_INFO);
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = p->base.format;
	info.extent.width = width;
	info.extent.height = height;
	info.extent.depth = 1;
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	for (i = 0; i < 2; i++)
	{
		if (vk_heap_create_image(&vulkan->heap, &info, VK_HEAP_DEVICE, &p->base.images[i], &p->memory[i]) != VK_SUCCESS)
			return false;
		p->base.count++;
	}
	vulkan->presentation = &p->base;
	return true;
}

static VkDevice create_device(VkPhysicalDevice gpu, void *user, const VkDeviceCreateInfo *info)
{
	VkPhysicalDeviceTimelineSemaphoreFeatures timeline;
	VkDeviceCreateInfo requested = *info;
	VkDevice device = VK_NULL_HANDLE;
	(void)user;
	START(timeline, PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES);
	timeline.timelineSemaphore = VK_TRUE;
	timeline.pNext = (void *)info->pNext;
	requested.pNext = &timeline;
	return vkCreateDevice(gpu, &requested, NULL, &device) == VK_SUCCESS ? device : VK_NULL_HANDLE;
}

static void abandon(void *owner, uint64_t handle, uint64_t value)
{
	VulkanContext *vulkan = (VulkanContext *)owner;
	const PFN_vkSignalSemaphoreKHR signal = (PFN_vkSignalSemaphoreKHR)vkGetDeviceProcAddr(vulkan->device, "vkSignalSemaphoreKHR");
	VkSemaphoreSignalInfo info;
	START(info, SEMAPHORE_SIGNAL_INFO);
	memcpy(&info.semaphore, &handle, sizeof(VkSemaphore));
	info.value = value;
	signal(vulkan->device, &info);
}

typedef struct context
{
	VkInstance instance;
	VulkanContext vulkan;
	offscreen_t presentation;
	DrawContext *draw;
	VkSemaphore ready, done;
	VulkanTexture y, uv;
	DrawTexture *converted;
	bool device, frame;
} context_t;

static DrawContext *test_draw;
static DrawContext *frontend_draw(void) { return test_draw; }

static vk_render_manager_t *render_manager(const context_t *c) { return (vk_render_manager_t *)(uintptr_t)draw_native(c->draw, DRAW_NATIVE_RENDER_MANAGER); }

static void begin_frame(context_t *c)
{
	draw_begin_frame(c->draw);
	c->frame = true;
}

static void end_frame(context_t *c)
{
	gpu_end_host_frame();
	draw_end_frame(c->draw);
	draw_present(c->draw);
	c->frame = false;
}

/* Also of one that is only partly there */
static void free_context(context_t *c)
{
	if (c->frame)
	{
		ResolveAllVideoMemory();
		if (gpu)
			gpu_end_host_frame();
		draw_end_frame(c->draw);
		draw_present(c->draw);
		vkr_stop_thread(render_manager(c));
	}
	if (gpu)
		gpu_stop();
	if (c->draw)
		draw_handle_event(c->draw, DRAW_EVENT_LOST_BACKBUFFER, 64, 32, NULL, NULL);
	draw_drop(c->converted);
	vulkan_texture_free(&c->y);
	vulkan_texture_free(&c->uv);
	draw_destroy(c->draw);
	if (c->device)
	{
		vulkan_wait_idle(&c->vulkan);
		vkDestroySemaphore(c->vulkan.device, c->ready, NULL);
		vkDestroySemaphore(c->vulkan.device, c->done, NULL);
		destroy_images(&c->presentation.base, &c->vulkan);
		c->vulkan.presentation = NULL;
	}
	vulkan_free(&c->vulkan);
	if (c->instance)
		vkDestroyInstance(c->instance, NULL);
	if (mem_map_active())
		mem_map_shutdown();
}

static bool upload(context_t *c, VulkanTexture *texture, int width, int height, VkFormat format, const u8 *pixels, int size)
{
	const VkCommandBuffer command = vkr_init_cmd(render_manager(c));
	vk_texture_desc_t desc;
	vk_copy_batch_t copies;
	VkBuffer buffer;
	u32 offset;
	memset(&desc, 0, sizeof(desc));
	desc.width = width;
	desc.height = height;
	desc.depth = desc.levels = 1;
	desc.format = format;
	desc.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	EXPECT_TRUE(vulkan_texture_create(texture, &c->vulkan, &desc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, command, "Video test"));
	offset = vk_push((vk_push_pool_t *)(uintptr_t)draw_native(c->draw, DRAW_NATIVE_PUSH_POOL), pixels, size, 4, &buffer);
	EXPECT_TRUE(buffer != VK_NULL_HANDLE);
	memset(&copies, 0, sizeof(copies));
	vk_copy_add(&copies, command, texture, 0, width, height, 0, buffer, offset, width);
	vk_copy_finish(&copies, command, texture);
	vulkan_texture_finish(texture, command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	return true;
}

static u8 clamp_u8(int v) { return (u8)(v < 0 ? 0 : v > 255 ? 255 : v); }

static VirtualFramebuffer *framebuffer_at(u32 address)
{
	VirtualFramebuffer **vfbs = gpu->framebuffers->vfbs;
	size_t i;

	for (i = 0; i < RBUF_LEN(vfbs); i++)
		if (vfbs[i]->fb_address == address)
			return vfbs[i];
	return NULL;
}

static bool rows_are(u32 address, const u8 *expected)
{
	int row;

	for (row = 0; row < HEIGHT; ++row)
		EXPECT_TRUE(!memcmp(GetPointerUnchecked(address + row * STRIDE * 4), expected + row * WIDTH * 4, WIDTH * 4));
	return true;
}

static void next_frame(context_t *c)
{
	gpu_end_host_frame();
	end_frame(c);
	begin_frame(c);
	gpu_begin_host_frame();
}

/* What a game copies out of a framebuffer is there when it looks, and only that waits. */
static bool framebuffer_goes_to_memory(context_t *c, u32 vram, const u8 *expected)
{
	const u32 size = STRIDE * HEIGHT * 4;
	const u32 ram = 0x08A00000;
	framebuffer_manager_t *m = gpu->framebuffers;
	VirtualFramebuffer *vfb = framebuffer_at(vram);
	int put_off = 0;
	int i;

	EXPECT_TRUE(vfb && vfb->fbo);
	vfb->memoryUpdated = false;
	memset(&gpuStats.perFrame, 0, sizeof(gpuStats.perFrame));
	EXPECT_TRUE(fbm_memory_copy(m, vram, ram, size, 0, 0));
	EXPECT_TRUE(HasVideoMemory(vram, size) && HasVideoMemory(ram, size) && !fbm_has_video(vram, size));
	EXPECT_EQ_INT(gpuStats.perFrame.numBlockingReadbacks, 0);
	/* It is of before what is drawn next. */
	draw_bind_target(c->draw, vfb->fbo, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, DRAW_LOAD_CLEAR, "After the copy");
	EXPECT_TRUE(rows_are(ram, expected) && rows_are(vram, expected));
	EXPECT_EQ_INT(gpuStats.perFrame.numBlockingReadbacks, 1);
	EXPECT_TRUE(!HasVideoMemory(vram, size) && !HasVideoMemory(ram, size));

	/* A write goes on top of it. */
	memset(GetPointerWriteUnchecked(vram), 0xA5, size);
	vfb->memoryUpdated = false;
	EXPECT_TRUE(fbm_memory_copy(m, vram, ram, size, 0, 0));
	WriteUnchecked_U32(0x12345678, vram + 4);
	EXPECT_EQ_HEX(ReadUnchecked_U32(vram), 0);
	EXPECT_EQ_HEX(ReadUnchecked_U32(vram + 4), 0x12345678);
	EXPECT_EQ_HEX(ReadUnchecked_U32(ram + 4), 0);

	/* Looked at right away every time, it is no longer put off, until it is tried again. */
	for (i = 0; i < 200; i++)
	{
		vfb->memoryUpdated = false;
		if (fbm_memory_copy(m, vram, ram, size, 0, 0))
			put_off++;
		EXPECT_EQ_HEX(ReadUnchecked_U32(vram), 0);
	}
	EXPECT_TRUE(put_off >= 4 && put_off <= 8);
	memset(m->eager, 0, sizeof(m->eager));

	/* A frame of each that nothing looks at: the newest replaces the others, and none waits. */
	memset(GetPointerWriteUnchecked(vram), 0xA5, size);
	memset(&gpuStats.perFrame, 0, sizeof(gpuStats.perFrame));
	for (i = 0; i < 40; i++)
	{
		vfb->memoryUpdated = false;
		EXPECT_TRUE(fbm_memory_copy(m, vram, ram, size, 0, 0));
		next_frame(c);
		vfb = framebuffer_at(vram);
		EXPECT_TRUE(vfb);
	}
	for (i = 0; i < 8 && HasVideoMemory(vram, size); i++)
		next_frame(c);
	EXPECT_TRUE(!HasVideoMemory(vram, size) && !HasVideoMemory(ram, size));
	EXPECT_EQ_INT(gpuStats.perFrame.numBlockingReadbacks, 0);
	EXPECT_EQ_HEX(ReadUnchecked_U32(vram), 0);
	EXPECT_EQ_HEX(ReadUnchecked_U32(ram), 0);
	memset(&gpuStats.perFrame, 0, sizeof(gpuStats.perFrame));
	return true;
}

static bool test_surfaces(context_t *c)
{
	static const char *const timeline = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
	static u8 y[WIDTH * HEIGHT], uv[WIDTH * HEIGHT / 2], output[WIDTH * HEIGHT * 4], expected[WIDTH * HEIGHT * 4];
	const PFN_vkGetInstanceProcAddr get = load_vulkan();
	int i, row;
	VkMemoryBarrier inputBarrier;
	VkSemaphoreTypeCreateInfo type;
	VkSemaphoreCreateInfo semaphore;
	video_hw_frame_t frame;
	VkImage image;
	VkImageView yview, uvview;
	PFN_vkGetSemaphoreCounterValueKHR counter;
	uint64_t done;

	EXPECT_TRUE(get && VulkanLoadGlobalFunctions(get));
	c->instance = create_instance();
	EXPECT_TRUE(c->instance != VK_NULL_HANDLE);
	EXPECT_TRUE(vulkan_init(&c->vulkan, c->instance));
	EXPECT_TRUE(vulkan_create_device(&c->vulkan, VK_NULL_HANDLE, &timeline, 1, NULL, create_device, NULL));
	c->device = true;
	g_Config.iGPUBackend = GPU_BACKEND_VULKAN;
	g_Config.iInflightFrames = 2;
	g_CoreParameter.gpuCore = GPUCORE_VULKAN;
	EXPECT_TRUE(create_offscreen(&c->presentation, &c->vulkan, 64, 32));
	c->draw = T3DCreateVulkanContext(&c->vulkan, true);
	EXPECT_TRUE(c->draw && draw_create_presets(c->draw));
	draw_handle_event(c->draw, DRAW_EVENT_GOT_BACKBUFFER, 64, 32, NULL, NULL);
	begin_frame(c);
	for (i = 0; i < (int)sizeof(y); ++i)
		y[i] = (u8)(i * 13);
	for (i = 0; i < (int)sizeof(uv); ++i)
		uv[i] = (u8)(i * 31);
	EXPECT_TRUE(upload(c, &c->y, WIDTH, HEIGHT, VK_FORMAT_R8_UNORM, y, sizeof(y)));
	EXPECT_TRUE(upload(c, &c->uv, WIDTH / 2, HEIGHT / 2, VK_FORMAT_R8G8_UNORM, uv, sizeof(uv)));
	START(inputBarrier, MEMORY_BARRIER);
	inputBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	inputBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(vkr_init_cmd(render_manager(c)), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &inputBarrier, 0, NULL, 0, NULL);
	START(type, SEMAPHORE_TYPE_CREATE_INFO);
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	START(semaphore, SEMAPHORE_CREATE_INFO);
	semaphore.pNext = &type;
	EXPECT_TRUE(vkCreateSemaphore(c->vulkan.device, &semaphore, NULL, &c->ready) == VK_SUCCESS);
	EXPECT_TRUE(vkCreateSemaphore(c->vulkan.device, &semaphore, NULL, &c->done) == VK_SUCCESS);
	memset(&frame, 0, sizeof(frame));
	image = c->y.image;
	yview = c->y.view;
	uvview = c->uv.view;
	memcpy(&frame.image, &image, sizeof(image));
	memcpy(&frame.plane_views[0], &yview, sizeof(yview));
	memcpy(&frame.plane_views[1], &uvview, sizeof(uvview));
	memcpy(&frame.wait, &c->ready, sizeof(c->ready));
	memcpy(&frame.done, &c->done, sizeof(c->done));
	frame.width = WIDTH;
	frame.height = HEIGHT;
	frame.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	frame.api = VIDEO_HW_API_VULKAN;
	frame.pixfmt = IMAGE_PIXFMT_NV12;
	frame.done_value = 1;
	frame.abandon = abandon;
	frame.owner = &c->vulkan;
	c->converted = draw_video_import_frame(c->draw, &frame);
	EXPECT_TRUE(c->converted);
	EXPECT_TRUE(draw_video_read(c->draw, c->converted, output, WIDTH));
	for (row = 0; row < HEIGHT; ++row)
	{
		int x;

		for (x = 0; x < WIDTH; ++x)
		{
			const int yy = y[row * WIDTH + x] - 16;
			const int cb = uv[(row / 2) * WIDTH + (x / 2) * 2] - 128;
			const int cr = uv[(row / 2) * WIDTH + (x / 2) * 2 + 1] - 128;
			const int l = 298 * yy + 128;
			u8 *pixel = &expected[(row * WIDTH + x) * 4];
			pixel[0] = clamp_u8((l + 409 * cr) >> 8);
			pixel[1] = clamp_u8((l - 100 * cb - 208 * cr) >> 8);
			pixel[2] = clamp_u8((l + 516 * cb) >> 8);
		}
	}
	EXPECT_TRUE(!memcmp(output, expected, sizeof(expected)));
	EXPECT_TRUE(draw_video_read_planes(c->draw, c->converted, output, WIDTH));
	for (row = 0; row < HEIGHT; ++row)
	{
		int x;

		for (x = 0; x < WIDTH; ++x)
		{
			const u8 *pixel = &output[(row * WIDTH + x) * 4];
			EXPECT_EQ_HEX(pixel[0], y[row * WIDTH + x]);
			EXPECT_EQ_HEX(pixel[1], uv[(row / 2) * WIDTH + (x / 2) * 2]);
			EXPECT_EQ_HEX(pixel[2], uv[(row / 2) * WIDTH + (x / 2) * 2 + 1]);
		}
	}
	counter = (PFN_vkGetSemaphoreCounterValueKHR)vkGetDeviceProcAddr(c->vulkan.device, "vkGetSemaphoreCounterValueKHR");
	EXPECT_TRUE(counter && counter(c->vulkan.device, c->done, &done) == VK_SUCCESS && done == 1);

	g_MemorySize = RAM_NORMAL_SIZE;
	EXPECT_TRUE(mem_map_init(false));
	if (CanDeferVideoMemory())
	{
		u32 address, size, first, changed[STRIDE * HEIGHT], vram, raw, offsets[8], buffers[8], bytes;
		framebuffer_manager_t *framebuffers;
		VirtualFramebuffer *video;
		DrawTexture *tiled;
		int i, sizes[8];
		const u8 *src[8];
		u8 luma[32 * 16], cb[16 * 8], cr[16 * 8];

		g_Config.iInternalResolution = 1;
		g_Config.bSkipBufferEffects = false;
		g_CoreParameter.renderWidth = 480;
		g_CoreParameter.renderHeight = 272;
		g_CoreParameter.renderScaleFactor = 1;
		test_draw = c->draw;
		gpu_frontend_draw = frontend_draw;
		EXPECT_TRUE(gpu_start(GPUCORE_VULKAN));
		gpu_begin_host_frame();
		EXPECT_TRUE(gpu->framebuffers->useBufferedRendering);
		address = 0x08810080;
		size = STRIDE * HEIGHT * 4;
		memset(GetPointerWriteUnchecked(address), 0xA5, size);
		memset(&gpuStats.perFrame, 0, sizeof(gpuStats.perFrame));
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)c->converted, address, STRIDE, WIDTH, HEIGHT));
		EXPECT_TRUE(HasVideoMemory(address, size));
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)c->converted, address, STRIDE, WIDTH, HEIGHT));
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 0);
		first = ReadUnchecked_U32(address | 0x40000000);
		EXPECT_TRUE(!memcmp(&first, expected, 4));
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 1);
		for (row = 0; row < HEIGHT; ++row)
		{
			int x;

			EXPECT_TRUE(!memcmp(GetPointerUnchecked(address + row * STRIDE * 4), expected + row * WIDTH * 4, WIDTH * 4));
			for (x = WIDTH; x < STRIDE; ++x)
				EXPECT_EQ_HEX(ReadUnchecked_U32(address + (row * STRIDE + x) * 4), 0xA5A5A5A5);
		}
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)c->converted, address, STRIDE, WIDTH, HEIGHT));
		WriteUnchecked_U32(0x00123456, address | 0xC0000000);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 2);
		framebuffers = gpu->framebuffers;
		video = NULL;
		for (i = 0; i < (int)RBUF_LEN(framebuffers->vfbs); i++)
		{
			if (framebuffers->vfbs[i]->fb_address == address)
				video = framebuffers->vfbs[i];
		}
		EXPECT_TRUE(video);
		fbm_update_video(framebuffers, video);
		EXPECT_TRUE(draw_read_framebuffer(c->draw, video->fbo, DRAW_ASPECT_COLOR, 0, 0, video->width, HEIGHT, DATA_FORMAT_R8G8B8A8_UNORM, changed, STRIDE, DRAW_READBACK_BLOCK, "Video CPU write test"));
		EXPECT_EQ_HEX(changed[0], 0x00123456);
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)c->converted, address, STRIDE, WIDTH, HEIGHT));
		EXPECT_TRUE(ResolveAllVideoMemory());
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 3);
		vram = 0x04010080;
		memset(GetPointerWriteUnchecked(vram), 0xA5, size);
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)c->converted, vram, STRIDE, WIDTH, HEIGHT));
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 3);
		/* A generated JIT load bypasses Memory helpers. Exercise the real fault path. */
		raw = *(const u32 *)(g_memBase + vram + 0x40400000);
		EXPECT_TRUE(!HasVideoMemory(vram, size));
		EXPECT_TRUE(!memcmp(&raw, expected, 4));
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 4);
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)c->converted, vram, STRIDE, WIDTH, HEIGHT));
		end_frame(c);
		/* Savestate serialization and CPU access can happen between frames. */
		EXPECT_TRUE(ResolveAllVideoMemory());
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 5);
		EXPECT_TRUE(!memcmp(GetPointerUnchecked(vram), expected, WIDTH * 4));
		begin_frame(c);
		gpu_begin_host_frame();
		EXPECT_TRUE(framebuffer_goes_to_memory(c, vram, expected));
		memset(&gpuStats.perFrame, 0, sizeof(gpuStats.perFrame));
		frame.width = 32;
		frame.height = 16;
		frame.done_value = 2;
		tiled = draw_video_import_frame(c->draw, &frame);
		EXPECT_TRUE(tiled);
		bytes = VideocodecFrameBufferLayout(32, 16, NULL, offsets);
		for (i = 0; i < 8; ++i)
			buffers[i] = 0x08900000 + offsets[i];
		memset(GetPointerWriteUnchecked(buffers[0]), 0xA5, bytes);
		EXPECT_TRUE(tiled_video_remember((gpu_video_t *)tiled, buffers, 32, 16, false));
		EXPECT_TRUE(tiled_video_remember((gpu_video_t *)tiled, buffers, 32, 16, false));
		EXPECT_TRUE(tiled_video_find(buffers, 32, 16) == (gpu_video_t *)tiled);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 0);
		/* One CPU component read must make all eight components coherent together. */
		EXPECT_TRUE(MpegBaseFrame(buffers, 32, 16, src, sizes));
		UntileYCbCr(luma, cb, cr, src, sizes, 32, 16);
		for (row = 0; row < 16; ++row)
			EXPECT_TRUE(!memcmp(luma + row * 32, y + row * WIDTH, 32));
		for (row = 0; row < 8; ++row)
		{
			int x;

			for (x = 0; x < 16; ++x)
			{
				EXPECT_EQ_HEX(cb[row * 16 + x], uv[row * WIDTH + x * 2]);
				EXPECT_EQ_HEX(cr[row * 16 + x], uv[row * WIDTH + x * 2 + 1]);
			}
		}
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 1);
		EXPECT_TRUE(!tiled_video_find(buffers, 32, 16));
		EXPECT_TRUE(tiled_video_remember((gpu_video_t *)tiled, buffers, 32, 16, false));
		WriteUnchecked_U8(0x69, buffers[7] | 0x40000000);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 2);
		EXPECT_EQ_HEX(ReadUnchecked_U8(buffers[7]), 0x69);
		EXPECT_EQ_HEX(ReadUnchecked_U8(buffers[0]), y[0]);
		tiled_video_clear();
		draw_release(tiled);
		printf("Video surfaces: GPU replacements avoid readback; RGB/YUV RAM aliases, CPU writes, padding and between-frame materialization pass\n");
		EXPECT_TRUE(gpu_video_supported());
		gpu_end_host_frame();
		gpu_stop();
	}
	/* The software renderer, on the same draw context, keeps video in RAM: it reads textures on its
	 * worker threads, where a page left to the GPU can't be filled. Taking frames to the GPU for it
	 * crashed games once their intro video played. */
	if (gpu)
	{
		gpu_end_host_frame();
		gpu_stop();
	}
	test_draw = c->draw;
	gpu_frontend_draw = frontend_draw;
	EXPECT_TRUE(gpu_start(GPUCORE_SOFTWARE));
	EXPECT_TRUE(!gpu_video_supported());
	EXPECT_TRUE(gpu->draw == c->draw);
	gpu_stop();
	return true;
}

bool TestVulkanVideoSurface(void)
{
	static context_t context;
	const bool own_threads = !workers_count();
	bool ok;
	EXPECT_TRUE(!gpu && !mem_map_active());
	if (own_threads)
		workers_start(2);
	memset(&context, 0, sizeof(context));
	ok = test_surfaces(&context);
	free_context(&context);
	if (own_threads)
		workers_stop();
	return ok;
}
