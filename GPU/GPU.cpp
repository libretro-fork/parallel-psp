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

#include "ppsspp_config.h"
#include "Core/HW/VideoMemory.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/HW/MediaEngine.h"
#include "Common/GPU/GraphicsContext.h"
#include "Core/Core.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/System.h"

#include "GPU/GPU.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"

#if PPSSPP_API(ANY_GL)
#include "GPU/GLES/GPU_GLES.h"
#endif
#include "GPU/Vulkan/GPU_Vulkan.h"
#include "GPU/Software/SoftGpu.h"

#if PPSSPP_API(D3D9)
#include "GPU/Directx9/GPU_DX9.h"
#endif

#if (PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)) || defined(HAVE_DEKO3D)
#include "GPU/D3D12/GPU_D3D12.h"
#endif
#if PPSSPP_API(D3D11)
#include "GPU/D3D11/GPU_D3D11.h"
#endif

GPUStatistics gpuStats;
GPUCommon *gpu;
GraphicsContext *gpu_context;

static GPUCommon *CreateGPUCore(int gpuCore, GraphicsContext *ctx, Draw::DrawContext *draw) {
	switch (gpuCore) {
	case GPUCORE_GLES:
		// Disable GLES on ARM Windows (but leave it enabled on other ARM platforms).
#if PPSSPP_API(ANY_GL)
		return new GPU_GLES(ctx, draw);
#else
		return nullptr;
#endif
	case GPUCORE_SOFTWARE:
		return new SoftGPU(ctx, draw);
	case GPUCORE_DIRECTX9:
#if PPSSPP_API(D3D9)
		return new GPU_DX9(ctx, draw);
#else
		return nullptr;
#endif
	case GPUCORE_DIRECTX11:
#if PPSSPP_API(D3D11)
		return new GPU_D3D11(ctx, draw);
#else
		return nullptr;
#endif
	case GPUCORE_DIRECTX12:
#if (PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)) || defined(HAVE_DEKO3D)
		return new GPU_D3D12(ctx, draw);
#else
		return nullptr;
#endif
#if !PPSSPP_PLATFORM(SWITCH) && !PPSSPP_PLATFORM(UWP)
	case GPUCORE_VULKAN:
		if (!ctx) {
			// Can this happen?
			ERROR_LOG(Log::G3D, "Unable to init Vulkan GPU backend, no context");
			return nullptr;
		}
		return new GPU_Vulkan(ctx, draw);
#endif
	default:
		return nullptr;
	}
}

bool gpu_start(int core) {
	GraphicsContext *ctx = gpu_context;
	Draw::DrawContext *draw = ctx ? ctx->GetDrawContext() : nullptr;
	u32 topaddr;
	int linesize, format;

	INFO_LOG(Log::G3D, "Starting graphics...");
	if (!draw && core != GPUCORE_SOFTWARE) {
		ERROR_LOG(Log::G3D, "Hardware drawing context is unavailable");
		return false;
	}
	gpu = CreateGPUCore(core, ctx, draw);
	if (!gpu)
		return false;

	// The display starts out on sceDisplay's framebuffer, as it is after a savestate load.
	__DisplayGetFramebuf(&topaddr, &linesize, &format);  // The current one, not the latched.
	gpu->SetDisplayFramebuffer(topaddr, linesize, (GEBufferFormat)format);
	gpu->FinishInitOnMainThread();
	return true;
}

void gpu_stop() {
	ResolveAllVideoMemory();
	tiled_video_clear();
	media_engines_release_gpu();
	delete gpu;
	gpu = nullptr;
}

const char *RasterChannelToString(RasterChannel channel) {
	return channel == RASTER_COLOR ? "COLOR" : "DEPTH";
}
