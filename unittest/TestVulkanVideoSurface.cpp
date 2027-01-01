// Copyright (c) 2012- PPSSPP Project.
// SPDX-License-Identifier: GPL-2.0-or-later

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License 2.0 for more details.
//
// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

#include "ppsspp_config.h"
#include "unittest/UnitTest.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Core/Config.h"
#include "Core/System.h"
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

#include "Common/Thread/Workers.h"
#include <formats/image.h>
#include <vector>

#ifdef _WIN32
#include "Common/CommonWindows.h"
#else
#include <dlfcn.h>
#endif

namespace {
PFN_vkGetInstanceProcAddr LoadVulkan() {
#ifdef _WIN32
	HMODULE library = LoadLibraryA("vulkan-1.dll");
	return library ? (PFN_vkGetInstanceProcAddr)GetProcAddress(library, "vkGetInstanceProcAddr") : nullptr;
#else
	for (const char *name : {"libvulkan.so.1", "libvulkan.so", "libvulkan.dylib", "libMoltenVK.dylib"}) {
		if (void *library = dlopen(name, RTLD_NOW | RTLD_LOCAL))
			return (PFN_vkGetInstanceProcAddr)dlsym(library, "vkGetInstanceProcAddr");
	}
	return nullptr;
#endif
}

VkInstance CreateInstance() {
	uint32_t version = VK_API_VERSION_1_0;
	if (vkEnumerateInstanceVersion)
		vkEnumerateInstanceVersion(&version);
	VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
	app.pApplicationName = "VideoSurfaceTest";
	app.apiVersion = std::min(version, (uint32_t)VK_API_VERSION_1_4);
	const char *extension = VK_KHR_SURFACE_EXTENSION_NAME;  // for the swapchain extension of the device
	VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
	info.pApplicationInfo = &app;
	info.enabledExtensionCount = 1;
	info.ppEnabledExtensionNames = &extension;
	VkInstance instance = VK_NULL_HANDLE;
	return vkCreateInstance(&info, nullptr, &instance) == VK_SUCCESS ? instance : VK_NULL_HANDLE;
}

// Stands in for the frontend: a few images that frames are rendered into and left
// in. Acquiring and presenting only signal and wait on the frame's semaphores, with empty submits, so
// the rest of the frame synchronization works as with the frontend.
struct OffscreenPresentation {
	vulkan_presentation_t base;  // first
	vk_heap_alloc_t memory[2];
	u32 next;
};

void DestroyImages(vulkan_presentation_t *p, VulkanContext *vulkan) {
	for (u32 i = 0; i < p->count; i++)
		vk_heap_destroy_image(&vulkan->heap, p->images[i], &((OffscreenPresentation *)p)->memory[i]);
	p->count = 0;
}

bool NeverStale(vulkan_presentation_t *) { return false; }
bool Recreate(vulkan_presentation_t *, VulkanContext *) { return true; }

VkResult Acquire(vulkan_presentation_t *p, VulkanContext *vulkan, VkSemaphore signal, u32 *index) {
	// The queue runs in order, so an image is free again by the time later work reaches it.
	*index = ((OffscreenPresentation *)p)->next++ % p->count;
	VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.signalSemaphoreCount = 1;
	submit.pSignalSemaphores = &signal;
	return vkQueueSubmit(vulkan->queue, 1, &submit, VK_NULL_HANDLE);
}

VkResult Present(vulkan_presentation_t *, VulkanContext *vulkan, u32, VkSemaphore wait) {
	// Nothing to show it on, so just consume the semaphore.
	VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
	VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
	submit.waitSemaphoreCount = 1;
	submit.pWaitSemaphores = &wait;
	submit.pWaitDstStageMask = &stage;
	return vkQueueSubmit(vulkan->queue, 1, &submit, VK_NULL_HANDLE);
}

const vulkan_presentation_ops_t offscreenOps = { DestroyImages, NeverStale, Recreate, Acquire, Present, nullptr, nullptr, nullptr, nullptr };

bool CreateOffscreenPresentation(OffscreenPresentation *p, VulkanContext *vulkan, u32 width, u32 height) {
	p->base.ops = &offscreenOps;
	p->base.format = VK_FORMAT_B8G8R8A8_UNORM;
	p->base.extent = { width, height };
	p->base.layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
	p->base.semaphores = true;
	VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
	info.imageType = VK_IMAGE_TYPE_2D;
	info.format = p->base.format;
	info.extent = { width, height, 1 };
	info.mipLevels = 1;
	info.arrayLayers = 1;
	info.samples = VK_SAMPLE_COUNT_1_BIT;
	info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	for (vk_heap_alloc_t &memory : p->memory) {
		if (vk_heap_create_image(&vulkan->heap, &info, VK_HEAP_DEVICE, &p->base.images[p->base.count], &memory) != VK_SUCCESS)
			return false;
		p->base.count++;
	}
	vulkan->presentation = &p->base;
	return true;
}

VkDevice CreateDevice(VkPhysicalDevice gpu, void *, const VkDeviceCreateInfo *info) {
	VkPhysicalDeviceTimelineSemaphoreFeatures timeline{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES};
	timeline.timelineSemaphore = VK_TRUE;
	timeline.pNext = const_cast<void *>(info->pNext);
	VkDeviceCreateInfo requested = *info;
	requested.pNext = &timeline;
	VkDevice device = VK_NULL_HANDLE;
	return vkCreateDevice(gpu, &requested, nullptr, &device) == VK_SUCCESS ? device : VK_NULL_HANDLE;
}
void Abandon(void *owner, uint64_t handle, uint64_t value) {
	auto *vulkan = (VulkanContext *)owner;
	auto signal = (PFN_vkSignalSemaphoreKHR)vkGetDeviceProcAddr(vulkan->device, "vkSignalSemaphoreKHR");
	VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
	memcpy(&info.semaphore, &handle, sizeof(VkSemaphore));
	info.value = value;
	signal(vulkan->device, &info);
}
DrawContext *test_draw;
DrawContext *frontend_draw() { return test_draw; }
struct Context {
	VkInstance instance = VK_NULL_HANDLE;
	VulkanContext vulkan{};
	OffscreenPresentation presentation{};
	DrawContext *draw = nullptr;
	VkSemaphore ready = VK_NULL_HANDLE, done = VK_NULL_HANDLE;
	VulkanTexture y{}, uv{};
	DrawTexture *converted = nullptr;
	bool device = false, frame = false, ownsThreads = false;
	vk_render_manager_t *Render() const { return (vk_render_manager_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER); }
	Context() {
		if (!workers_count()) { workers_start(2); ownsThreads = true; }
	}
	~Context() {
		if (frame) {
			ResolveAllVideoMemory();
			if (gpu) gpu_end_host_frame();
			draw_end_frame(draw);
			draw_present(draw);
			vkr_stop_thread(Render());
		}
		if (gpu) gpu_stop();
		if (draw) draw_handle_event(draw, DRAW_EVENT_LOST_BACKBUFFER, 64, 32, NULL, NULL);
		draw_drop(converted);
		vulkan_texture_free(&y);
		vulkan_texture_free(&uv);
		draw_destroy(draw);
		if (device) {
			vulkan_wait_idle(&vulkan);
			if (ready) vkDestroySemaphore(vulkan.device, ready, nullptr);
			if (done) vkDestroySemaphore(vulkan.device, done, nullptr);
			DestroyImages(&presentation.base, &vulkan);
			vulkan.presentation = nullptr;
		}
		vulkan_free(&vulkan);
		if (instance) vkDestroyInstance(instance, nullptr);
		if (mem_map_active()) mem_map_shutdown();
		if (ownsThreads) workers_stop();
	}
};

bool Upload(Context &context, VulkanTexture *texture, int width, int height, VkFormat format,
	const std::vector<u8> &pixels, int bytesPerPixel) {
	const VkCommandBuffer command = vkr_init_cmd(context.Render());
	const vk_texture_desc_t desc{ width, height, 1, 1, format, VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, nullptr };
	EXPECT_TRUE(vulkan_texture_create(texture, &context.vulkan, &desc, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, command, "Video test"));
	VkBuffer buffer;
	const u32 offset = vk_push((vk_push_pool_t *)(uintptr_t)draw_native(context.draw, DRAW_NATIVE_PUSH_POOL), pixels.data(), width * height * bytesPerPixel, 4, &buffer);
	EXPECT_TRUE(buffer != VK_NULL_HANDLE);
	vk_copy_batch_t copies{};
	vk_copy_add(&copies, command, texture, 0, width, height, 0, buffer, offset, width);
	vk_copy_finish(&copies, command, texture);
	vulkan_texture_finish(texture, command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	return true;
}
}

bool TestVulkanVideoSurface() {
	EXPECT_TRUE(!gpu && !mem_map_active());
	PFN_vkGetInstanceProcAddr getInstanceProcAddr = LoadVulkan();
	EXPECT_TRUE(getInstanceProcAddr && VulkanLoadGlobalFunctions(getInstanceProcAddr));
	Context context;
	context.instance = CreateInstance();
	EXPECT_TRUE(context.instance != VK_NULL_HANDLE);
	EXPECT_TRUE(vulkan_init(&context.vulkan, context.instance));
	const char *timeline = VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME;
	EXPECT_TRUE(vulkan_create_device(&context.vulkan, VK_NULL_HANDLE, &timeline, 1, nullptr, CreateDevice, nullptr));
	context.device = true;
	g_Config.iGPUBackend = GPU_BACKEND_VULKAN;
	g_Config.iInflightFrames = 2;
	g_CoreParameter.gpuCore = GPUCORE_VULKAN;
	EXPECT_TRUE(CreateOffscreenPresentation(&context.presentation, &context.vulkan, 64, 32));
	context.draw = T3DCreateVulkanContext(&context.vulkan, true);
	EXPECT_TRUE(context.draw && draw_create_presets(context.draw));
	draw_handle_event(context.draw, DRAW_EVENT_GOT_BACKBUFFER, 64, 32, NULL, NULL);
	draw_begin_frame(context.draw);
	context.frame = true;
	const int width = 34, height = 18, stride = 40;
	std::vector<u8> y(width * height), uv(width * height / 2);
	for (size_t i = 0; i < y.size(); ++i) y[i] = (u8)(i * 13);
	for (size_t i = 0; i < uv.size(); ++i) uv[i] = (u8)(i * 31);
	EXPECT_TRUE(Upload(context, &context.y, width, height, VK_FORMAT_R8_UNORM, y, 1));
	EXPECT_TRUE(Upload(context, &context.uv, width / 2, height / 2, VK_FORMAT_R8G8_UNORM, uv, 2));
	VkMemoryBarrier inputBarrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
	inputBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	inputBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(vkr_init_cmd(context.Render()), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &inputBarrier, 0, nullptr, 0, nullptr);
	VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
	semaphore.pNext = &type;
	EXPECT_TRUE(vkCreateSemaphore(context.vulkan.device, &semaphore, nullptr, &context.ready) == VK_SUCCESS);
	EXPECT_TRUE(vkCreateSemaphore(context.vulkan.device, &semaphore, nullptr, &context.done) == VK_SUCCESS);
	video_hw_frame_t frame{};
	const VkImage image = context.y.image;
	const VkImageView yview = context.y.view, uvview = context.uv.view;
	memcpy(&frame.image, &image, sizeof(image));
	memcpy(&frame.plane_views[0], &yview, sizeof(yview));
	memcpy(&frame.plane_views[1], &uvview, sizeof(uvview));
	memcpy(&frame.wait, &context.ready, sizeof(context.ready));
	memcpy(&frame.done, &context.done, sizeof(context.done));
	frame.width = width; frame.height = height;
	frame.layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
	frame.api = VIDEO_HW_API_VULKAN;
	frame.pixfmt = IMAGE_PIXFMT_NV12;
	frame.done_value = 1; frame.abandon = Abandon; frame.owner = &context.vulkan;
	context.converted = draw_video_import_frame(context.draw, &frame);
	EXPECT_TRUE(context.converted);
	std::vector<u8> output(width * height * 4), expected(output.size());
	EXPECT_TRUE(draw_video_read(context.draw, context.converted, output.data(), width));
	for (int row = 0; row < height; ++row) {
		for (int x = 0; x < width; ++x) {
			const int yy = y[row * width + x] - 16;
			const int cb = uv[(row / 2) * width + (x / 2) * 2] - 128;
			const int cr = uv[(row / 2) * width + (x / 2) * 2 + 1] - 128;
			const int c = 298 * yy + 128;
			u8 *pixel = &expected[(row * width + x) * 4];
			pixel[0] = (u8)std::clamp((c + 409 * cr) >> 8, 0, 255);
			pixel[1] = (u8)std::clamp((c - 100 * cb - 208 * cr) >> 8, 0, 255);
			pixel[2] = (u8)std::clamp((c + 516 * cb) >> 8, 0, 255);
		}
	}
	EXPECT_EQ_MEM(output.data(), expected.data(), expected.size());
	std::vector<u8> original(width * height * 4);
	EXPECT_TRUE(draw_video_read_planes(context.draw, context.converted, original.data(), width));
	for (int row = 0; row < height; ++row) for (int x = 0; x < width; ++x) {
		EXPECT_EQ_HEX(original[(row * width + x) * 4], y[row * width + x]);
		EXPECT_EQ_HEX(original[(row * width + x) * 4 + 1], uv[(row / 2) * width + (x / 2) * 2]);
		EXPECT_EQ_HEX(original[(row * width + x) * 4 + 2], uv[(row / 2) * width + (x / 2) * 2 + 1]);
	}
	auto counter = (PFN_vkGetSemaphoreCounterValueKHR)vkGetDeviceProcAddr(context.vulkan.device, "vkGetSemaphoreCounterValueKHR");
	uint64_t done;
	EXPECT_TRUE(counter && counter(context.vulkan.device, context.done, &done) == VK_SUCCESS && done == 1);

	g_MemorySize = RAM_NORMAL_SIZE;
	EXPECT_TRUE(mem_map_init(false));
	if (CanDeferVideoMemory()) {
		g_Config.iInternalResolution = 1;
		g_Config.bSkipBufferEffects = false;
		g_CoreParameter.renderWidth = 480;
		g_CoreParameter.renderHeight = 272;
		g_CoreParameter.renderScaleFactor = 1;
		test_draw = context.draw;
	gpu_frontend_draw = frontend_draw;
		EXPECT_TRUE(gpu_start(GPUCORE_VULKAN));
		gpu_begin_host_frame();
		EXPECT_TRUE(gpu->framebuffers->useBufferedRendering);
		const u32 address = 0x08810080, size = stride * height * 4;
		memset(GetPointerWriteUnchecked(address), 0xA5, size);
		gpuStats.perFrame = {};
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)context.converted, address, stride, width, height));
		EXPECT_TRUE(HasVideoMemory(address, size));
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)context.converted, address, stride, width, height));
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 0);
		const u32 first = ReadUnchecked_U32(address | 0x40000000);
		EXPECT_EQ_MEM((const char *)&first, expected.data(), 4);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 1);
		for (int row = 0; row < height; ++row) {
			EXPECT_EQ_MEM(GetPointerUnchecked(address + row * stride * 4), expected.data() + row * width * 4, width * 4);
			for (int x = width; x < stride; ++x)
				EXPECT_EQ_HEX(ReadUnchecked_U32(address + (row * stride + x) * 4), 0xA5A5A5A5);
		}
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)context.converted, address, stride, width, height));
		WriteUnchecked_U32(0x00123456, address | 0xC0000000);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 2);
		auto *framebuffers = gpu->framebuffers;
		const VirtualFramebuffer *video = nullptr;
		for (size_t i = 0; i < RBUF_LEN(framebuffers->vfbs); i++) if (framebuffers->vfbs[i]->fb_address == address) video = framebuffers->vfbs[i];
		EXPECT_TRUE(video);
		fbm_update_video(framebuffers, const_cast<VirtualFramebuffer *>(video));
		std::vector<u32> changed(stride * height);
		EXPECT_TRUE(draw_read_framebuffer(context.draw, video->fbo, DRAW_ASPECT_COLOR, 0, 0, video->width, height, DATA_FORMAT_R8G8B8A8_UNORM, changed.data(), stride, DRAW_READBACK_BLOCK, "Video CPU write test"));
		EXPECT_EQ_HEX(changed[0], 0x00123456);
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)context.converted, address, stride, width, height));
		EXPECT_TRUE(ResolveAllVideoMemory());
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 3);
		const u32 vram = 0x04010080;
		memset(GetPointerWriteUnchecked(vram), 0xA5, size);
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)context.converted, vram, stride, width, height));
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 3);
		// A generated JIT load bypasses Memory helpers. Exercise the real fault path.
		const u32 raw = *(const u32 *)(g_memBase + vram + 0x40400000);
		EXPECT_TRUE(!HasVideoMemory(vram, size));
		EXPECT_EQ_MEM((const char *)&raw, expected.data(), 4);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 4);
		EXPECT_TRUE(gpu_video_write((gpu_video_t *)context.converted, vram, stride, width, height));
		gpu_end_host_frame();
		draw_end_frame(context.draw);
		draw_present(context.draw);
		context.frame = false;
		// Savestate serialization and CPU access can happen between frames.
		EXPECT_TRUE(ResolveAllVideoMemory());
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 5);
		EXPECT_EQ_MEM(GetPointerUnchecked(vram), expected.data(), width * 4);
		draw_begin_frame(context.draw);
		context.frame = true;
		gpu_begin_host_frame();
		gpuStats.perFrame = {};
		frame.width = 32; frame.height = 16; frame.done_value = 2;
		DrawTexture *tiled = draw_video_import_frame(context.draw, &frame);
		EXPECT_TRUE(tiled);
		u32 offsets[8], buffers[8];
		const u32 bytes = VideocodecFrameBufferLayout(32, 16, nullptr, offsets);
		for (int i = 0; i < 8; ++i) buffers[i] = 0x08900000 + offsets[i];
		memset(GetPointerWriteUnchecked(buffers[0]), 0xA5, bytes);
		EXPECT_TRUE(tiled_video_remember((gpu_video_t *)tiled, buffers, 32, 16, false));
		EXPECT_TRUE(tiled_video_remember((gpu_video_t *)tiled, buffers, 32, 16, false));
		EXPECT_TRUE(tiled_video_find(buffers, 32, 16) == (gpu_video_t *)tiled);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 0);
		// One CPU component read must make all eight components coherent together.
		const u8 *src[8];
		int sizes[8];
		u8 luma[32 * 16], cb[16 * 8], cr[16 * 8];
		EXPECT_TRUE(MpegBaseFrame(buffers, 32, 16, src, sizes));
		UntileYCbCr(luma, cb, cr, src, sizes, 32, 16);
		for (int row = 0; row < 16; ++row) EXPECT_EQ_MEM(luma + row * 32, y.data() + row * width, 32);
		for (int row = 0; row < 8; ++row) for (int x = 0; x < 16; ++x) {
			EXPECT_EQ_HEX(cb[row * 16 + x], uv[row * width + x * 2]);
			EXPECT_EQ_HEX(cr[row * 16 + x], uv[row * width + x * 2 + 1]);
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
	// The software renderer, on the same draw context, keeps video in RAM: it reads textures on its
	// worker threads, where a page left to the GPU can't be filled. Taking frames to the GPU for it
	// crashed games once their intro video played.
	if (gpu) {
		gpu_end_host_frame();
		gpu_stop();
	}
	test_draw = context.draw;
	gpu_frontend_draw = frontend_draw;
	EXPECT_TRUE(gpu_start(GPUCORE_SOFTWARE));
	EXPECT_TRUE(!gpu_video_supported());
	EXPECT_TRUE(gpu->draw == context.draw);
	gpu_stop();
	return true;
}
