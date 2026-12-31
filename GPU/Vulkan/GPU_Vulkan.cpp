
// Copyright (c) 2015- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include "Common/Log.h"
#include "Common/File/HostFile.h"
#include "Common/StringUtils.h"

#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/HW/VideoMemory.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/HW/MediaEngine.h"
#include "Common/LogOnce.h"
#include "Core/System.h"
#include "Core/PSPLoaders.h"

#include "GPU/GPUState.h"
#include "GPU/Common/FramebufferManagerCommon.h"
#include "GPU/Vulkan/ShaderManagerVulkan.h"
#include "GPU/Vulkan/GPU_Vulkan.h"
#include "GPU/Vulkan/DrawEngineVulkan.h"
#include "GPU/Vulkan/TextureCacheVulkan.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Common/GPU/Vulkan/VulkanQueueRunner.h"

GPU_Vulkan::GPU_Vulkan(DrawContext *draw)
	: GPUClass(GPUOps<GPU_Vulkan>::Table(), draw), drawEngine_(draw) {

	gstate_c_set_use_flags(CheckGPUFeatures());

	VulkanContext *vulkan = (VulkanContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);

	shaderManagerVulkan_ = new ShaderManagerVulkan(draw);
	pipelineManager_ = new PipelineManagerVulkan(vulkan);
	framebuffers = &framebufferManager;
	fbm_init(framebuffers, draw);
	drawEngine = &drawEngine_;
	textureCacheVulkan_ = new TextureCacheVulkan(draw, &framebuffers->draw2D, vulkan);
	textureCache = textureCacheVulkan_;
	shaderManager_ = shaderManagerVulkan_;

	drawEngine_.SetTextureCache(textureCacheVulkan_);
	drawEngine_.SetFramebufferManager(framebuffers);
	drawEngine_.SetShaderManager(shaderManagerVulkan_);
	drawEngine_.SetPipelineManager(pipelineManager_);
	draw_engine_config_changed(&drawEngine_);
	framebuffers->textureCache = textureCacheVulkan_;
	framebuffers->drawEngine = &drawEngine_;
	textureCacheVulkan_->framebuffers = framebuffers;
	textureCacheVulkan_->SetDrawEngine(&drawEngine_);

	// Sanity check gstate
	if ((int *)&gstate.transferstart - (int *)&gstate != 0xEA) {
		ERROR_LOG(Log::G3D, "gstate has drifted out of sync!");
	}

	texture_cache_config_changed(textureCache);

	drawEngine_.InitDeviceObjects();  // Creates important things like the pipeline layout. Required for loading the disk cache.

	// Load shader cache.
	char path[4096];
	if (gpu_hw_shader_cache_path(path, sizeof(path), "vkshadercache"))
		shaderCachePath_ = path;
	if (!shaderCachePath_.empty())
		LoadCache(shaderCachePath_, true);

	InitDeviceObjects();
}

void GPU_Vulkan::FinishInit() {
	// This can end up stopping/starting the vulkan render manager.
	fbm_start(framebuffers, msaaLevel);
	// This is the load: what was asked of the compile thread so far is there before a frame draws.
	((VulkanRenderManager *)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER))->WaitForPipelines();
}

void GPU_Vulkan::LoadCache(const std::string &filename, bool waitForPipelines) {
	_dbg_assert_(draw);
	// Actually precompiled by IsReady() since we're single-threaded.
	FILE *f = fopen(filename.c_str(), "rb");
	if (!f)
		return;

	// First compile shaders to SPIR-V, then load the pipeline cache and recreate the pipelines.
	// It's when recreating the pipelines that the pipeline cache is useful - in the ideal case,
	// it can just memcpy the finished shader binaries out of the pipeline cache file.
	bool result = ShaderManagerVulkan::LoadCacheFlags(f, &drawEngine_);
	if (!result) {
		WARN_LOG(Log::G3D, "ShaderManagerVulkan failed to load cache header.");
	}
	if (result) {
		// Reload use flags in case LoadCacheFlags() changed them.
		gstate_c_set_use_flags(CheckGPUFeatures());
		result = shaderManagerVulkan_->LoadCache(f);
		if (!result) {
			WARN_LOG(Log::G3D, "ShaderManagerVulkan failed to load cache.");
		}
	}
	if (result) {
		// WARNING: See comment in LoadPipelineCache if you are tempted to flip the second parameter to true.
		result = pipelineManager_->LoadPipelineCache(f, false, shaderManagerVulkan_, draw, drawEngine_.GetPipelineLayout(), msaaLevel);
	}
	fclose(f);

	if (waitForPipelines) {
		// Now, since we're on the loader thread, we can just block here until all pipelines are actually created.
		// This makes it so that the on-screen spinner keeps spinning until we are done.
		VulkanRenderManager *rm = (VulkanRenderManager *)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
		int maxTasksSeen = rm->WaitForPipelines();
	}

	if (!result) {
		WARN_LOG(Log::G3D, "Incompatible Vulkan pipeline cache - rebuilding.");
		// Bad cache file for this GPU/Driver/etc. Delete it.
		host_delete_file(filename.c_str());
	} else {
		INFO_LOG(Log::G3D, "Loaded Vulkan pipeline cache.");
	}
}

void GPU_Vulkan::SaveCache(const std::string &filename) {
	if (filename.empty())
		return;
	if (!draw) {
		// Already got the lost message, we're in shutdown.
		WARN_LOG(Log::G3D, "Not saving shaders - shutting down from in-game.");
		return;
	}

	FILE *f = fopen(filename.c_str(), "wb");
	if (!f)
		return;
	shaderManagerVulkan_->SaveCache(f, &drawEngine_);
	// WARNING: See comment in LoadCache if you are tempted to flip the second parameter to true.
	pipelineManager_->SavePipelineCache(f, false, shaderManagerVulkan_, draw);
	INFO_LOG(Log::G3D, "Saved Vulkan pipeline cache");
	fclose(f);
}

GPU_Vulkan::~GPU_Vulkan() {
	if (draw) {
		VulkanRenderManager *rm = (VulkanRenderManager *)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
		// This now also does a hard sync with the render thread, so that we can safely delete our pipeline layout below.
		rm->StopThreads();
		rm->CheckNothingPending();
	}

	SaveCache(shaderCachePath_);

	// StopThreads should have ensured that no pipelines are queued to compile at this point. So we can tear it down.
	delete pipelineManager_;
	pipelineManager_ = nullptr;

	// Note: We save the cache in DeviceLost
	DestroyDeviceObjects();
	drawEngine_.DeviceLost();
	shaderManager_->ClearShaders();

	// other managers are deleted in ~GPUClass.
	if (draw) {
		VulkanRenderManager *rm = (VulkanRenderManager *)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
		rm->StartThreads();
	}
}

u32 GPU_Vulkan::CheckGPUFeatures() const {
	uint32_t features = gpu_hw_features(draw);

	VulkanContext *vulkan = (VulkanContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);

	if (g_Config.bSkipBufferEffects) {
		features |= GPU_USE_PRE_ROTATION;
	}

	if (!(draw->bugs & GPU_BUG_PVR_BAD_16BIT_TEXFORMATS)) {
		// These are VULKAN_4444_FORMAT and friends.
		// Note that we are now using the correct set of formats - the only cases where some may be missing
		// are non-conformant implementations like MoltenVK.
		uint32_t fmt4444 = draw_format_support(draw, DATA_FORMAT_B4G4R4A4_UNORM_PACK16);
		uint32_t fmt1555 = draw_format_support(draw, DATA_FORMAT_A1R5G5B5_UNORM_PACK16);
		uint32_t fmt565 = draw_format_support(draw, DATA_FORMAT_R5G6B5_UNORM_PACK16);
		if ((fmt4444 & FMT_TEXTURE) && (fmt565 & FMT_TEXTURE) && (fmt1555 & FMT_TEXTURE)) {
			features |= GPU_USE_16BIT_FORMATS;
		} else {
			INFO_LOG(Log::G3D, "Deficient texture format support: 4444: %d  1555: %d  565: %d", fmt4444, fmt1555, fmt565);
		}
	}

	// Attempt to workaround #17386
	if ((draw->bugs & GPU_BUG_UNIFORM_INDEXING_BROKEN)) {
		features &= ~GPU_USE_LIGHT_UBERSHADER;
	}

	features |= GPU_USE_FRAMEBUFFER_ARRAYS;
	return gpu_hw_features_late(draw, features);
}

void GPU_Vulkan::BeginHostFrame() {
	const bool resized = renderResized;
	gpu_hw_begin_frame(this);
	if (resized) {
		pipelineManager_->InvalidateMSAAPipelines();
		fbm_release_pipelines(framebuffers);
		fbm_make_pipelines(framebuffers);
	}

	drawEngine_.BeginFrame();
	texture_cache_start_frame(textureCache);

	VulkanContext *vulkan = (VulkanContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);
	int curFrame = vulkan->GetCurFrame();

	fbm_begin_frame(framebuffers);

	gstate_c_dirty(DIRTY_ALL);

	if (gstate_c.useFlagsChanged) {
		// TODO: It'd be better to recompile them in the background, probably?
		// This most likely means that saw equal depth changed.
		WARN_LOG(Log::G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		// TODO: Not all shaders need to be recompiled. In fact, quite few? Of course, depends on
		// the use flag change.. This is a major frame rate hitch in the start of a race in Outrun.
		// Pipelines first: their deletion callbacks block on in-flight compiles, which use the shader modules
		// that the shaders' own (later) deletion callbacks free.
		pipelineManager_->Clear();
		shaderManager_->ClearShaders();
		fbm_clear_all_depth(framebuffers);
		gstate_c.useFlagsChanged = false;
	}
}

void GPU_Vulkan::EndHostFrame() {
	VulkanContext *vulkan = (VulkanContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);

	drawEngine_.EndFrame();

	GPUClass::EndHostFrame();
}

// Needs to be called on GPU thread, not reporting thread.

void GPU_Vulkan::FinishDeferred() {
	drawEngine_.FinishDeferred();
}

void GPU_Vulkan::InitDeviceObjects() {
	INFO_LOG(Log::G3D, "GPU_Vulkan::InitDeviceObjects");

	uint32_t hacks = 0;
	if (psp_compat_flags()->MGS2AcidHack)
		hacks |= QUEUE_HACK_MGS2_ACID;
	if (psp_compat_flags()->SonicRivalsHack)
		hacks |= QUEUE_HACK_SONIC;

	// Always on.
	hacks |= QUEUE_HACK_RENDERPASS_MERGE;

	if (hacks) {
		VulkanRenderManager *rm = (VulkanRenderManager *)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
		rm->GetQueueRunner()->EnableHacks(hacks);
	}
}

void GPU_Vulkan::DestroyDeviceObjects() {
	INFO_LOG(Log::G3D, "GPU_Vulkan::DestroyDeviceObjects");
	// Need to turn off hacks when shutting down the GPU. Don't want them running in the menu.
	if (draw) {
		VulkanRenderManager *rm = (VulkanRenderManager *)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
		if (rm)
			rm->GetQueueRunner()->EnableHacks(0);
	}
}

void GPU_Vulkan::DeviceLost() {
	ResolveAllVideoMemory();
	tiled_video_clear();
	media_engines_release_gpu();
	// draw is normally actually still valid here in Vulkan. But we null it out in GPUClass::DeviceLost so we don't try to use it again.
	// So, we have to save it here to be able to call ReleaseCompileQueue().
	DrawContext *device = draw;
	if (device) {
		VulkanRenderManager *rm = (VulkanRenderManager *)draw_native(device, DRAW_NATIVE_RENDER_MANAGER);
		rm->StopThreads();
	}

	if (!shaderCachePath_.empty()) {
		SaveCache(shaderCachePath_);
	}
	DestroyDeviceObjects();
	pipelineManager_->DeviceLost();

	GPUClass::DeviceLost();

	if (device) {
		VulkanRenderManager *rm = (VulkanRenderManager *)draw_native(device, DRAW_NATIVE_RENDER_MANAGER);
		rm->StartThreads();
	}
}

void GPU_Vulkan::DeviceRestore(DrawContext *draw) {
	GPUClass::DeviceRestore(draw);  // this updates draw.

	VulkanContext *vulkan = (VulkanContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);
	pipelineManager_->DeviceRestore(vulkan);

	InitDeviceObjects();

	// DeviceLost saved the cache and then threw everything away. Load it again, or the next save would
	// overwrite the file with only what gets drawn from now on.
	if (!shaderCachePath_.empty()) {
		LoadCache(shaderCachePath_, false);
	}
}

gpu_common_t *gpu_vulkan_create(DrawContext *draw) {
	return new GPU_Vulkan(draw);
}
