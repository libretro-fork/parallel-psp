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

#include "Common/LogC.h"
#include "Core/HLE/sceDisplay.h"
#include "Core/HW/MediaEngine.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/HW/VideoMemory.h"
#include "Core/System.h"
#include "GPU/GPUCommon.h"

GPUStatistics gpuStats;
DrawContext *(*gpu_frontend_draw)(void);

static gpu_common_t *create(int core, DrawContext *draw)
{
	switch (core)
	{
#if PPSSPP_API(ANY_GL)
	case GPUCORE_GLES:
		return gpu_gles_create(draw);
#endif
	case GPUCORE_SOFTWARE:
		return gpu_soft_create(draw);
#if PPSSPP_API(D3D9)
	case GPUCORE_DIRECTX9:
		return gpu_d3d9_create(draw);
#endif
#if PPSSPP_API(D3D11)
	case GPUCORE_DIRECTX11:
		return gpu_d3d11_create(draw);
#endif
#if (PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)) || defined(HAVE_DEKO3D)
	case GPUCORE_DIRECTX12:
		return gpu_d3d12_create(draw);
#endif
#if !PPSSPP_PLATFORM(SWITCH) && !PPSSPP_PLATFORM(UWP)
	case GPUCORE_VULKAN:
		return gpu_vulkan_create(draw);
#endif
	default:
		return NULL;
	}
}

bool gpu_start(int core)
{
	DrawContext *draw = gpu_frontend_draw ? gpu_frontend_draw() : NULL;
	u32 address;
	int stride;
	int format;

	INFO_LOG(LOG_G3D, "Starting graphics...");
	if (!draw && core != GPUCORE_SOFTWARE)
	{
		ERROR_LOG(LOG_G3D, "Hardware drawing context is unavailable");
		return false;
	}
	gpu = create(core, draw);
	if (!gpu)
		return false;

	/* The display starts out on sceDisplay's framebuffer, as it is after a savestate load:
	 * the current one, not the latched. */
	__DisplayGetFramebuf(&address, &stride, &format);
	gpu->ops->set_display(gpu, address, stride, (GEBufferFormat)format);
	if (gpu->ops->finish_init)
		gpu->ops->finish_init(gpu);
	return true;
}

void gpu_stop(void)
{
	ResolveAllVideoMemory();
	tiled_video_clear();
	media_engines_release_gpu();
	if (gpu)
		gpu->ops->destroy(gpu);
	gpu = NULL;
}

const char *RasterChannelToString(RasterChannel channel)
{
	return channel == RASTER_COLOR ? "COLOR" : "DEPTH";
}
