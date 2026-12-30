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
#include "Common/GPU/GraphicsContext.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/GPU/Vulkan/VulkanContext.h"
#include "Common/GPU/Vulkan/VulkanPresentation.h"
#include "Common/GPU/Vulkan/VulkanImage.h"
#include "Common/GPU/Vulkan/VulkanMemory.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Core/Config.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "Core/HW/VideoMemory.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/HLE/sceVideocodec.h"
#include "Core/HLE/sceMpegbase.h"
#include "Core/HLE/MpegCscRow.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/MIPS.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/FramebufferManagerCommon.h"

#include "Common/Thread/Workers.h"
#include <formats/image.h>
#include <memory>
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
class VulkanOffscreenPresentation : public VulkanPresentation {
public:
	VulkanOffscreenPresentation(VkFormat format, VkExtent2D extent) : format_(format), extent_(extent) {}

	bool Create(VulkanContext *vulkan) {
		VkDevice device = vulkan->GetDevice();
		for (Image &img : images_) {
			VkImageCreateInfo info{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };
			info.imageType = VK_IMAGE_TYPE_2D;
			info.format = format_;
			info.extent = { extent_.width, extent_.height, 1 };
			info.mipLevels = 1;
			info.arrayLayers = 1;
			info.samples = VK_SAMPLE_COUNT_1_BIT;
			info.tiling = VK_IMAGE_TILING_OPTIMAL;
			info.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
			info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
			if (vkCreateImage(device, &info, nullptr, &img.image) != VK_SUCCESS)
				return false;

			VkMemoryRequirements memreq;
			vkGetImageMemoryRequirements(device, img.image, &memreq);
			VkMemoryAllocateInfo alloc{ VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
			alloc.allocationSize = memreq.size;
			if (!vulkan->MemoryTypeFromProperties(memreq.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &alloc.memoryTypeIndex))
				return false;
			if (vkAllocateMemory(device, &alloc, nullptr, &img.memory) != VK_SUCCESS)
				return false;
			if (vkBindImageMemory(device, img.image, img.memory, 0) != VK_SUCCESS)
				return false;
		}
		return true;
	}

	void Destroy(VulkanContext *vulkan) override {
		VkDevice device = vulkan->GetDevice();
		for (Image &img : images_) {
			if (img.image)
				vkDestroyImage(device, img.image, nullptr);
			if (img.memory)
				vkFreeMemory(device, img.memory, nullptr);
			img = {};
		}
	}

	VkResult AcquireNextImage(VulkanContext *vulkan, VkSemaphore signalSemaphore, uint32_t *imageIndex) override {
		// The queue runs in order, so an image is free again by the time later work reaches it.
		*imageIndex = next_;
		next_ = (next_ + 1) % IMAGE_COUNT;
		VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
		submit.signalSemaphoreCount = 1;
		submit.pSignalSemaphores = &signalSemaphore;
		return vkQueueSubmit(vulkan->GetGraphicsQueue(), 1, &submit, VK_NULL_HANDLE);
	}

	VkResult QueuePresent(VulkanContext *vulkan, VkQueue queue, uint32_t imageIndex, VkSemaphore waitSemaphore) override {
		// Nothing to show it on, so just consume the semaphore.
		VkPipelineStageFlags stage = VK_PIPELINE_STAGE_ALL_COMMANDS_BIT;
		VkSubmitInfo submit{ VK_STRUCTURE_TYPE_SUBMIT_INFO };
		submit.waitSemaphoreCount = 1;
		submit.pWaitSemaphores = &waitSemaphore;
		submit.pWaitDstStageMask = &stage;
		return vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE);
	}

	uint32_t GetImageCount() const override { return IMAGE_COUNT; }
	VkImage GetImage(uint32_t index) const override { return images_[index].image; }
	VkExtent2D GetExtent() const override { return extent_; }
	VkFormat GetFormat() const override { return format_; }
	VkImageLayout GetPresentLayout() const override { return VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL; }

private:
	static constexpr int IMAGE_COUNT = 2;
	struct Image {
		VkImage image = VK_NULL_HANDLE;
		VkDeviceMemory memory = VK_NULL_HANDLE;
	};
	Image images_[IMAGE_COUNT];
	VkFormat format_;
	VkExtent2D extent_;
	uint32_t next_ = 0;
};

bool CreateOffscreenPresentation(VulkanContext *context, int width, int height) {
	auto presentation = std::make_unique<VulkanOffscreenPresentation>(VK_FORMAT_B8G8R8A8_UNORM,
		VkExtent2D{(uint32_t)width, (uint32_t)height});
	if (!presentation->Create(context)) {
		presentation->Destroy(context);
		return false;
	}
	context->SetPresentation(std::move(presentation));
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
	auto signal = (PFN_vkSignalSemaphoreKHR)vkGetDeviceProcAddr(vulkan->GetDevice(), "vkSignalSemaphoreKHR");
	VkSemaphoreSignalInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SIGNAL_INFO};
	memcpy(&info.semaphore, &handle, sizeof(VkSemaphore));
	info.value = value;
	signal(vulkan->GetDevice(), &info);
}
struct Context : GraphicsContext {
	VkInstance instance = VK_NULL_HANDLE;
	VulkanContext vulkan;
	Draw::DrawContext *draw = nullptr;
	VkSemaphore ready = VK_NULL_HANDLE, done = VK_NULL_HANDLE;
	std::unique_ptr<VulkanTexture> y, uv;
	Draw::Texture *converted = nullptr;
	bool device = false, frame = false, ownsThreads = false;
	Context() {
		if (!workers_count()) { workers_start(2); ownsThreads = true; }
	}
	void Resize() override {}
	void *GetAPIContext() override { return &vulkan; }
	Draw::DrawContext *GetDrawContext() override { return draw; }
	~Context() {
		if (frame) {
			ResolveAllVideoMemory();
			if (gpu) gpu->EndHostFrame();
			draw->EndFrame();
			draw->Present();
			auto *manager = (VulkanRenderManager *)draw->GetNativeObject(Draw::NativeObject::RENDER_MANAGER);
			manager->StopThreads();
		}
		if (gpu) gpu_stop();
		if (draw) draw->HandleEvent(Draw::Event::LOST_BACKBUFFER, 64, 32);
		if (converted) converted->Release();
		y.reset(); uv.reset();
		delete draw;
		if (device) {
			vulkan.WaitUntilQueueIdle();
			if (ready) vkDestroySemaphore(vulkan.GetDevice(), ready, nullptr);
			if (done) vkDestroySemaphore(vulkan.GetDevice(), done, nullptr);
			if (vulkan.GetPresentation()) { vulkan.GetPresentation()->Destroy(&vulkan); vulkan.SetPresentation(nullptr); }
			vulkan.DestroyDevice();
		}
		vulkan.DestroyInstance();
		if (instance) vkDestroyInstance(instance, nullptr);
		if (mem_map_active()) mem_map_shutdown();
		if (ownsThreads) workers_stop();
	}
};

bool Upload(Context &context, VulkanTexture *texture, int width, int height, VkFormat format,
	const std::vector<u8> &pixels, int bytesPerPixel) {
	auto *manager = (VulkanRenderManager *)context.draw->GetNativeObject(Draw::NativeObject::RENDER_MANAGER);
	auto *push = (VulkanPushPool *)context.draw->GetNativeObject(Draw::NativeObject::PUSH_POOL);
	EXPECT_TRUE(texture->CreateDirect(width, height, 1, 1, format, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
		VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, &manager->PostInitBarrier()));
	VkBuffer buffer;
	const u32 offset = (u32)push->Push(pixels.data(), (size_t)width * height * bytesPerPixel, 4, &buffer);
	const VkCommandBuffer command = manager->GetInitCmd();
	manager->PostInitBarrier().Flush(command);
	TextureCopyBatch copies;
	texture->CopyBufferToMipLevel(command, &copies, 0, width, height, 0, buffer, offset, width);
	texture->FinishCopyBatch(command, &copies);
	texture->EndCreate(command, false, VK_PIPELINE_STAGE_TRANSFER_BIT);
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
	EXPECT_TRUE(context.vulkan.CreateInstanceExternal(context.instance) == VK_SUCCESS);
	EXPECT_TRUE(context.vulkan.CreateDevice(context.vulkan.GetBestPhysicalDevice(),
		{VK_KHR_TIMELINE_SEMAPHORE_EXTENSION_NAME}, nullptr, CreateDevice) == VK_SUCCESS);
	context.device = true;
	EXPECT_TRUE(context.vulkan.ChooseGraphicsQueueWithoutSurface());
	g_Config.iGPUBackend = GPU_BACKEND_VULKAN;
	g_Config.iInflightFrames = 2;
	g_CoreParameter.gpuCore = GPUCORE_VULKAN;
	EXPECT_TRUE(CreateOffscreenPresentation(&context.vulkan, 64, 32));
	context.draw = Draw::T3DCreateVulkanContext(&context.vulkan, true);
	EXPECT_TRUE(context.draw && context.draw->CreatePresets());
	context.draw->HandleEvent(Draw::Event::GOT_BACKBUFFER, 64, 32);
	context.draw->BeginFrame(Draw::DebugFlags::NONE);
	context.frame = true;
	const int width = 34, height = 18, stride = 40;
	std::vector<u8> y(width * height), uv(width * height / 2);
	for (size_t i = 0; i < y.size(); ++i) y[i] = (u8)(i * 13);
	for (size_t i = 0; i < uv.size(); ++i) uv[i] = (u8)(i * 31);
	context.y.reset(new VulkanTexture(&context.vulkan, "Video luma test"));
	context.uv.reset(new VulkanTexture(&context.vulkan, "Video chroma test"));
	EXPECT_TRUE(Upload(context, context.y.get(), width, height, VK_FORMAT_R8_UNORM, y, 1));
	EXPECT_TRUE(Upload(context, context.uv.get(), width / 2, height / 2, VK_FORMAT_R8G8_UNORM, uv, 2));
	auto *manager = (VulkanRenderManager *)context.draw->GetNativeObject(Draw::NativeObject::RENDER_MANAGER);
	VkMemoryBarrier inputBarrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
	inputBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
	inputBarrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
	vkCmdPipelineBarrier(manager->GetInitCmd(), VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
		0, 1, &inputBarrier, 0, nullptr, 0, nullptr);
	VkSemaphoreTypeCreateInfo type{VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO};
	type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
	VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
	semaphore.pNext = &type;
	EXPECT_TRUE(vkCreateSemaphore(context.vulkan.GetDevice(), &semaphore, nullptr, &context.ready) == VK_SUCCESS);
	EXPECT_TRUE(vkCreateSemaphore(context.vulkan.GetDevice(), &semaphore, nullptr, &context.done) == VK_SUCCESS);
	video_hw_frame_t frame{};
	const VkImage image = context.y->GetImage();
	const VkImageView yview = context.y->GetImageView(), uvview = context.uv->GetImageView();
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
	context.converted = context.draw->ImportVideoFrame(frame);
	EXPECT_TRUE(context.converted);
	std::vector<u8> output(width * height * 4), expected(output.size());
	EXPECT_TRUE(context.draw->ReadVideoTexture(context.converted, output.data(), width));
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
	EXPECT_TRUE(context.draw->ReadVideoPlanes(context.converted, original.data(), width));
	for (int row = 0; row < height; ++row) for (int x = 0; x < width; ++x) {
		EXPECT_EQ_HEX(original[(row * width + x) * 4], y[row * width + x]);
		EXPECT_EQ_HEX(original[(row * width + x) * 4 + 1], uv[(row / 2) * width + (x / 2) * 2]);
		EXPECT_EQ_HEX(original[(row * width + x) * 4 + 2], uv[(row / 2) * width + (x / 2) * 2 + 1]);
	}
	auto counter = (PFN_vkGetSemaphoreCounterValueKHR)vkGetDeviceProcAddr(context.vulkan.GetDevice(), "vkGetSemaphoreCounterValueKHR");
	uint64_t done;
	EXPECT_TRUE(counter && counter(context.vulkan.GetDevice(), context.done, &done) == VK_SUCCESS && done == 1);

	g_MemorySize = RAM_NORMAL_SIZE;
	EXPECT_TRUE(mem_map_init(false));
	if (CanDeferVideoMemory()) {
		g_Config.iInternalResolution = 1;
		g_Config.bSkipBufferEffects = false;
		g_CoreParameter.renderWidth = 480;
		g_CoreParameter.renderHeight = 272;
		g_CoreParameter.renderScaleFactor = 1;
		gpu_context = &context;
		EXPECT_TRUE(gpu_start(GPUCORE_VULKAN));
		gpu->BeginHostFrame();
		EXPECT_TRUE(gpu->GetFramebufferManagerCommon()->UseBufferedRendering());
		const u32 address = 0x08810080, size = stride * height * 4;
		memset(GetPointerWriteUnchecked(address), 0xA5, size);
		gpuStats.perFrame = {};
		EXPECT_TRUE(gpu->WriteVideoTexture(address, stride, width, height, context.converted));
		EXPECT_TRUE(HasVideoMemory(address, size));
		EXPECT_TRUE(gpu->WriteVideoTexture(address, stride, width, height, context.converted));
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 0);
		const u32 first = ReadUnchecked_U32(address | 0x40000000);
		EXPECT_EQ_MEM((const char *)&first, expected.data(), 4);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 1);
		for (int row = 0; row < height; ++row) {
			EXPECT_EQ_MEM(GetPointerUnchecked(address + row * stride * 4), expected.data() + row * width * 4, width * 4);
			for (int x = width; x < stride; ++x)
				EXPECT_EQ_HEX(ReadUnchecked_U32(address + (row * stride + x) * 4), 0xA5A5A5A5);
		}
		EXPECT_TRUE(gpu->WriteVideoTexture(address, stride, width, height, context.converted));
		WriteUnchecked_U32(0x00123456, address | 0xC0000000);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 2);
		auto *framebuffers = gpu->GetFramebufferManagerCommon();
		const VirtualFramebuffer *video = nullptr;
		for (auto *vfb : framebuffers->GetFramebufferList()) if (vfb->fb_address == address) video = vfb;
		EXPECT_TRUE(video);
		framebuffers->EnsureVideoCpuCurrent(const_cast<VirtualFramebuffer *>(video));
		std::vector<u32> changed(stride * height);
		EXPECT_TRUE(context.draw->CopyFramebufferToMemory(video->fbo, Draw::Aspect::COLOR_BIT, 0, 0, video->width, height,
			DATA_FORMAT_R8G8B8A8_UNORM, changed.data(), stride, Draw::ReadbackMode::BLOCK, "Video CPU write test"));
		EXPECT_EQ_HEX(changed[0], 0x00123456);
		EXPECT_TRUE(gpu->WriteVideoTexture(address, stride, width, height, context.converted));
		EXPECT_TRUE(ResolveAllVideoMemory());
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 3);
		const u32 vram = 0x04010080;
		memset(GetPointerWriteUnchecked(vram), 0xA5, size);
		EXPECT_TRUE(gpu->WriteVideoTexture(vram, stride, width, height, context.converted));
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 3);
		// A generated JIT load bypasses Memory helpers. Exercise the real fault path.
		const u32 raw = *(const u32 *)(g_memBase + vram + 0x40400000);
		EXPECT_TRUE(!HasVideoMemory(vram, size));
		EXPECT_EQ_MEM((const char *)&raw, expected.data(), 4);
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 4);
		EXPECT_TRUE(gpu->WriteVideoTexture(vram, stride, width, height, context.converted));
		gpu->EndHostFrame();
		context.draw->EndFrame();
		context.draw->Present();
		context.frame = false;
		// Savestate serialization and CPU access can happen between frames.
		EXPECT_TRUE(ResolveAllVideoMemory());
		EXPECT_EQ_INT(gpuStats.perFrame.numVideoReadbacks, 5);
		EXPECT_EQ_MEM(GetPointerUnchecked(vram), expected.data(), width * 4);
		context.draw->BeginFrame(Draw::DebugFlags::NONE);
		context.frame = true;
		gpu->BeginHostFrame();
		gpuStats.perFrame = {};
		frame.width = 32; frame.height = 16; frame.done_value = 2;
		Draw::Texture *tiled = context.draw->ImportVideoFrame(frame);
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
		tiled->Release();
		printf("Video surfaces: GPU replacements avoid readback; RGB/YUV RAM aliases, CPU writes, padding and between-frame materialization pass\n");
		EXPECT_TRUE(gpu->GetVideoDrawContext() == context.draw);
		gpu->EndHostFrame();
		gpu_stop();
	}
	// The software renderer, on the same draw context, keeps video in RAM: it reads textures on its
	// worker threads, where a page left to the GPU can't be filled. Taking frames to the GPU for it
	// crashed games once their intro video played.
	if (gpu) {
		gpu->EndHostFrame();
		gpu_stop();
	}
	gpu_context = &context;
	EXPECT_TRUE(gpu_start(GPUCORE_SOFTWARE));
	EXPECT_TRUE(!gpu->GetVideoDrawContext());
	EXPECT_TRUE(gpu->GetDrawContext() == context.draw);
	gpu_stop();
	return true;
}
