/* Copyright (c) 2012- PPSSPP Project.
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

#include "GPU/Directx9/GPU_DX9.h"

#include "Common/GPU/D3D9/D3D9StateCache.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "GPU/GPUState.h"

typedef struct d3d9_gpu
{
	gpu_common_t base;
	d3d9_draw_engine_t drawEngine;
	d3d9_textures_t textures;
	d3d9_shaders_t shaders;
} d3d9_gpu_t;

static void destroy(gpu_common_t *g)
{
	d3d9_gpu_t *gpu = (d3d9_gpu_t *)g;

	d3d9_draw_engine_free(&gpu->drawEngine);
	gpu_hw_free(g);
	d3d9_shaders_free(&gpu->shaders);
	gpu_common_free(g);
	FreeAlignedMemory(gpu);
}

static void reapply(gpu_common_t *g)
{
	dxstate_restore();
}

/* Accurate depth is required because the Direct3D API does not support inverse Z.
 * So we cannot incorrectly use the viewport transform as the depth range on Direct3D. */
static u32 features(gpu_common_t *g)
{
	return gpu_hw_features_late(g->draw, gpu_hw_features(g->draw) | GPU_USE_16BIT_FORMATS | GPU_USE_SAMPLER_LOD_CONTROL);
}

static void begin_frame(gpu_common_t *g)
{
	d3d9_gpu_t *gpu = (d3d9_gpu_t *)g;

	gpu_hw_begin_frame(g);

	texture_cache_start_frame(g->textureCache);
	d3d9_shaders_dirty(&gpu->shaders);
	fbm_begin_frame(g->framebuffers);

	if (gstate_c.useFlagsChanged)
	{
		/* This most likely means that saw equal depth changed. */
		WARN_LOG(LOG_G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		d3d9_shaders_clear(&gpu->shaders);
		fbm_clear_all_depth(g->framebuffers);
		gstate_c.useFlagsChanged = false;
	}
}

/* Decoding only the vertices isn't enough: the indices are still read from PSP memory at flush
 * time, and the game may change them once it regains control (#10095). */
static void finish_deferred(gpu_common_t *g)
{
	draw_engine_flush(g->drawEngine);
}

static void device_lost(gpu_common_t *g)
{
	gpu_hw_device_lost(g);
	d3d9_shaders_device_lost(&((d3d9_gpu_t *)g)->shaders);
}

static void device_restore(gpu_common_t *g, DrawContext *draw)
{
	d3d9_shaders_device_restore(&((d3d9_gpu_t *)g)->shaders, draw);
	gpu_hw_device_restore(g, draw);
}

static const gpu_ops_t ops = {
	destroy, reapply, device_lost, device_restore, features,
	begin_frame, gpu_hw_end_frame, gpu_hw_continue_frame,
	gpu_hw_execute, gpu_hw_run, finish_deferred, gpu_hw_sync, NULL, reapply, NULL, NULL,
	gpu_hw_set_display, gpu_hw_prepare_display, gpu_hw_show_display, gpu_hw_presented, gpu_hw_framebuffer_dirty,
	gpu_hw_invalidate, gpu_hw_memory_copy, gpu_hw_memory_set, gpu_hw_read_back, gpu_hw_write_color
};

gpu_common_t *gpu_d3d9_create(DrawContext *draw)
{
	d3d9_gpu_t *gpu = (d3d9_gpu_t *)AllocateAlignedMemory(sizeof(d3d9_gpu_t), 16);
	framebuffer_manager_t *framebuffers;
	gpu_common_t *g;

	if (!gpu)
		return NULL;
	memset(gpu, 0, sizeof(*gpu));
	if (!d3d9_shaders_init(&gpu->shaders, draw))
	{
		FreeAlignedMemory(gpu);
		return NULL;
	}
	g = &gpu->base;
	framebuffers = &g->framebufferManager;
	gpu_common_init(g, &ops, draw);
	gpu_hw_init(g);

	d3d9_draw_engine_init(&gpu->drawEngine, draw);
	g->drawEngine = &gpu->drawEngine.base;
	g->framebuffers = framebuffers;
	fbm_init(framebuffers, draw);
	d3d9_textures_init(&gpu->textures, draw, &framebuffers->draw2D);
	g->textureCache = &gpu->textures.base;

	gpu->drawEngine.shaders = &gpu->shaders;
	gpu->drawEngine.textures = &gpu->textures;
	gpu->drawEngine.framebuffers = framebuffers;
	draw_engine_config_changed(g->drawEngine);
	framebuffers->textureCache = g->textureCache;
	framebuffers->drawEngine = g->drawEngine;
	fbm_start(framebuffers, g->msaaLevel);
	gpu->textures.base.framebuffers = framebuffers;

	gpu_hw_update_commands();
	gstate_c_set_use_flags(features(g));
	texture_cache_config_changed(g->textureCache);
	return g;
}
