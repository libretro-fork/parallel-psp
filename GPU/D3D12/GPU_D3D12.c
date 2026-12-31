/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include "Common/File/HostFile.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Core/HW/MediaEngine.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/HW/VideoMemory.h"
#include "GPU/D3D12/GPU_D3D12.h"
#include "GPU/GPUState.h"

typedef struct d3d12_gpu
{
	gpu_common_t base;
	d3d12_draw_engine_t drawEngine;
	d3d12_textures_t textures;
	d3d12_shaders_t shaders;
	d3d12_pipelines_t pipelines;
	char cachePath[4096]; /* empty without one */
} d3d12_gpu_t;

/* The pipeline states an earlier run of the game drew with, made before this one draws. */
static void load_cache(d3d12_gpu_t *gpu)
{
	pd3d12_layout_t *layouts[2];
	FILE *f;
	int made;

	if (!gpu->base.draw || !gpu->cachePath[0])
		return;
	f = fopen(gpu->cachePath, "rb");
	if (!f)
		return;
	/* In the order of D3D12ShaderBank.h's layout names. */
	layouts[0] = (pd3d12_layout_t *)draw_native(gpu->base.draw, DRAW_NATIVE_THIN3D_PIPELINE_LAYOUT);
	layouts[1] = gpu->drawEngine.layout;
	made = pd3d12_game_cache_load(gpu->drawEngine.device, f, layouts, 2);
	fclose(f);
	if (made < 0)
	{
		WARN_LOG(LOG_G3D, PD3D12_NAME ": the pipeline cache is of another build: starting a new one");
		host_delete_file(gpu->cachePath);
	}
	else
		NOTICE_LOG(LOG_G3D, PD3D12_NAME ": %d pipeline states made from the cache", made);
}

static void save_cache(d3d12_gpu_t *gpu)
{
	FILE *f;

	if (!gpu->base.draw || !gpu->cachePath[0])
		return;
	f = fopen(gpu->cachePath, "wb");
	if (!f)
		return;
	if (!pd3d12_game_cache_save((pd3d12_t *)draw_native(gpu->base.draw, DRAW_NATIVE_DEVICE_EX), f))
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": the pipeline cache could not be written");
	fclose(f);
}

static void destroy(gpu_common_t *g)
{
	d3d12_gpu_t *gpu = (d3d12_gpu_t *)g;

	save_cache(gpu);
	d3d12_pipelines_free(&gpu->pipelines);
	/* The textures that go after it have no draw to change. */
	gpu->textures.drawEngine = NULL;
	d3d12_draw_engine_free(&gpu->drawEngine);
	gpu_hw_free(g);
	d3d12_shaders_free(&gpu->shaders);
	gpu_common_free(g);
	FreeAlignedMemory(gpu);
}

static u32 features(gpu_common_t *g)
{
	const DrawContext *draw = g->draw;
	u32 flags = gpu_hw_features(draw);
	const u32 fmt4444 = draw_format_support(g->draw, DATA_FORMAT_A4R4G4B4_UNORM_PACK16);
	const u32 fmt1555 = draw_format_support(g->draw, DATA_FORMAT_A1R5G5B5_UNORM_PACK16);
	const u32 fmt565 = draw_format_support(g->draw, DATA_FORMAT_R5G6B5_UNORM_PACK16);

	if (fmt4444 & fmt565 & fmt1555 & FMT_TEXTURE)
		flags |= GPU_USE_16BIT_FORMATS;
	return gpu_hw_features_late(draw, flags);
}

static void begin_frame(gpu_common_t *g)
{
	d3d12_gpu_t *gpu = (d3d12_gpu_t *)g;

	gpu_hw_begin_frame(g);

	d3d12_draw_engine_begin_frame(&gpu->drawEngine);
	texture_cache_start_frame(g->textureCache);
	fbm_begin_frame(g->framebuffers);

	gstate_c_dirty(DIRTY_ALL);

	if (gstate_c.useFlagsChanged)
	{
		WARN_LOG(LOG_G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		d3d12_pipelines_clear(&gpu->pipelines);
		d3d12_shaders_clear(&gpu->shaders);
		fbm_clear_all_depth(g->framebuffers);
		gpu->drawEngine.lastPipeline = NULL;
		gstate_c.useFlagsChanged = false;
	}
}

static void finish_deferred(gpu_common_t *g)
{
	draw_engine_flush(g->drawEngine);
}

static void device_lost(gpu_common_t *g)
{
	d3d12_gpu_t *gpu = (d3d12_gpu_t *)g;

	ResolveAllVideoMemory();
	tiled_video_clear();
	media_engines_release_gpu();
	save_cache(gpu);
	d3d12_pipelines_clear(&gpu->pipelines);
	gpu->pipelines.device = NULL;
	gpu_hw_device_lost(g);
	d3d12_shaders_device_lost(&gpu->shaders);
}

static void device_restore(gpu_common_t *g, DrawContext *draw)
{
	d3d12_gpu_t *gpu = (d3d12_gpu_t *)g;

	d3d12_shaders_device_restore(&gpu->shaders, draw);
	gpu_hw_device_restore(g, draw);
	gpu->pipelines.device = (pd3d12_t *)draw_native(draw, DRAW_NATIVE_DEVICE_EX);
	load_cache(gpu);
}

static const gpu_ops_t ops = {
	destroy, NULL, device_lost, device_restore, features,
	begin_frame, gpu_hw_end_frame, gpu_hw_continue_frame,
	gpu_hw_execute, gpu_hw_run, finish_deferred, gpu_hw_sync, NULL, NULL, NULL, NULL,
	gpu_hw_set_display, gpu_hw_prepare_display, gpu_hw_show_display, gpu_hw_presented, gpu_hw_framebuffer_dirty,
	gpu_hw_invalidate, gpu_hw_memory_copy, gpu_hw_memory_set, gpu_hw_read_back, gpu_hw_write_color
};

gpu_common_t *gpu_d3d12_create(DrawContext *draw)
{
	d3d12_gpu_t *gpu = (d3d12_gpu_t *)AllocateAlignedMemory(sizeof(d3d12_gpu_t), 16);
	framebuffer_manager_t *framebuffers;
	gpu_common_t *g;

	if (!gpu)
		return NULL;
	g = &gpu->base;
	framebuffers = &g->framebufferManager;
	memset(gpu, 0, sizeof(*gpu));
	if (!d3d12_shaders_init(&gpu->shaders, draw))
	{
		d3d12_shaders_free(&gpu->shaders);
		FreeAlignedMemory(gpu);
		return NULL;
	}
	gpu_common_init(g, &ops, draw);
	gpu_hw_init(g);
	gstate_c_set_use_flags(features(g));

	d3d12_pipelines_init(&gpu->pipelines, gpu->shaders.device);
	g->framebuffers = framebuffers;
	fbm_init(framebuffers, draw);
	/* The root signature of the draws is needed for the pipeline states of the cache. */
	d3d12_draw_engine_init(&gpu->drawEngine, draw);
	g->drawEngine = &gpu->drawEngine.base;
	d3d12_textures_init(&gpu->textures, draw, &framebuffers->draw2D);
	g->textureCache = &gpu->textures.base;

	gpu->drawEngine.textures = &gpu->textures;
	gpu->drawEngine.framebuffers = framebuffers;
	gpu->drawEngine.shaders = &gpu->shaders;
	gpu->drawEngine.pipelines = &gpu->pipelines;
	draw_engine_config_changed(g->drawEngine);
	framebuffers->textureCache = g->textureCache;
	framebuffers->drawEngine = g->drawEngine;
	fbm_start(framebuffers, g->msaaLevel);
	gpu->textures.base.framebuffers = framebuffers;
	gpu->textures.drawEngine = &gpu->drawEngine;

	gpu_hw_update_commands();
	texture_cache_config_changed(g->textureCache);

	/* (deko3d has no pipeline states to make again) */
#ifndef HAVE_DEKO3D
	if (!gpu_hw_shader_cache_path(gpu->cachePath, sizeof(gpu->cachePath), "d3d12cache"))
		gpu->cachePath[0] = '\0';
	load_cache(gpu);
#endif
	return g;
}
