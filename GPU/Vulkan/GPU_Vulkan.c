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

#include <string.h>

#include "GPU/Vulkan/GPU_Vulkan.h"

#include "Common/MemoryUtil.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/HW/MediaEngine.h"
#include "Core/HW/TiledVideoSurface.h"
#include "Core/HW/VideoMemory.h"
#include "GPU/GPUState.h"

typedef struct vk_gpu
{
	gpu_common_t base;
	vk_draw_engine_t engine;
	vk_textures_t textures;
	vk_shaders_t shaders;
	vk_pipelines_t pipelines;
	char cache[4096]; /* empty without one */
} vk_gpu_t;

static vk_render_manager_t *render_manager(DrawContext *draw)
{
	return draw ? (vk_render_manager_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER) : NULL;
}

/* They are for the game, and not for what the frontend draws without one. */
static void set_hacks(vk_render_manager_t *render, bool on)
{
	u32 hacks = on ? VKR_HACK_MERGE : 0;

	if (on && psp_compat_flags()->MGS2AcidHack)
		hacks |= VKR_HACK_MGS2_ACID;
	if (on && psp_compat_flags()->SonicRivalsHack)
		hacks |= VKR_HACK_SONIC;
	render->runner.hacks = hacks;
}

static void save_cache(const vk_gpu_t *gpu)
{
	if (gpu->cache[0])
		vk_cache_save(&gpu->pipelines, &gpu->shaders, gpu->cache);
}

static void destroy(gpu_common_t *g)
{
	vk_gpu_t *gpu = (vk_gpu_t *)g;
	vk_render_manager_t *render = render_manager(g->draw);

	/* After that, the layout can go, and no pipeline is still to be made. If the device was lost, all of this is done. */
	if (render)
	{
		vkr_stop_thread(render);
		save_cache(gpu);
		set_hacks(render, false);
	}
	vk_pipelines_free(&gpu->pipelines);
	vk_draw_engine_free(&gpu->engine);
	vk_shaders_clear(&gpu->shaders);
	if (render)
		vkr_start_thread(render);
	gpu_hw_free(g);
	vk_shaders_free(&gpu->shaders);
	gpu_common_free(g);
	FreeAlignedMemory(gpu);
}

/* This can end up stopping and starting the render thread. It is still the load: all pipelines so far are there before a frame
 * draws. */
static void finish_init(gpu_common_t *g)
{
	fbm_start(g->framebuffers, g->msaaLevel);
	vkr_wait_for_pipelines(render_manager(g->draw));
}

static u32 features(gpu_common_t *g)
{
	DrawContext *draw = g->draw;
	u32 flags = gpu_hw_features(draw) | GPU_USE_FRAMEBUFFER_ARRAYS;

	if (g_Config.bSkipBufferEffects)
		flags |= GPU_USE_PRE_ROTATION;
	/* Only non-conformant implementations like MoltenVK don't have all of these. */
	if (!(draw->bugs & GPU_BUG_PVR_BAD_16BIT_TEXFORMATS))
	{
		const u32 support = draw_format_support(draw, DATA_FORMAT_B4G4R4A4_UNORM_PACK16) & draw_format_support(draw, DATA_FORMAT_A1R5G5B5_UNORM_PACK16) & draw_format_support(draw, DATA_FORMAT_R5G6B5_UNORM_PACK16);

		if (support & FMT_TEXTURE)
			flags |= GPU_USE_16BIT_FORMATS;
	}
	/* Attempt to workaround #17386 */
	if (draw->bugs & GPU_BUG_UNIFORM_INDEXING_BROKEN)
		flags &= ~GPU_USE_LIGHT_UBERSHADER;
	return gpu_hw_features_late(draw, flags);
}

static void begin_frame(gpu_common_t *g)
{
	vk_gpu_t *gpu = (vk_gpu_t *)g;
	const bool resized = g->renderResized;

	gpu_hw_begin_frame(g);
	if (resized)
	{
		vk_pipelines_drop_multisampled(&gpu->pipelines);
		fbm_release_pipelines(g->framebuffers);
		fbm_make_pipelines(g->framebuffers);
	}
	vk_draw_engine_begin_frame(&gpu->engine);
	texture_cache_start_frame(g->textureCache);
	fbm_begin_frame(g->framebuffers);
	gstate_c_dirty(DIRTY_ALL);

	if (gstate_c.useFlagsChanged)
	{
		/* TODO: It'd be better to recompile them in the background, probably? And not all shaders need to be, quite few in fact?
		 * This most likely means that saw equal depth changed. It is a major hitch in the start of a race in Outrun. */
		WARN_LOG(LOG_G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		vk_pipelines_clear(&gpu->pipelines);
		vk_shaders_clear(&gpu->shaders);
		fbm_clear_all_depth(g->framebuffers);
		gpu->engine.pipeline = NULL;
		gstate_c.useFlagsChanged = false;
	}
}

static void finish_deferred(gpu_common_t *g)
{
	draw_engine_flush(g->drawEngine);
}

static void device_lost(gpu_common_t *g)
{
	vk_gpu_t *gpu = (vk_gpu_t *)g;
	vk_render_manager_t *render = render_manager(g->draw);

	ResolveAllVideoMemory();
	tiled_video_clear();
	media_engines_release_gpu();
	if (render)
	{
		vkr_stop_thread(render);
		save_cache(gpu);
		set_hacks(render, false);
	}
	vk_pipelines_device_lost(&gpu->pipelines);
	gpu_hw_device_lost(g);
	vk_shaders_device_lost(&gpu->shaders);
	if (render)
		vkr_start_thread(render);
}

static bool load_cache(vk_gpu_t *gpu)
{
	return gpu->cache[0] && vk_cache_load(&gpu->pipelines, &gpu->shaders, gpu->engine.layout, gpu->base.msaaLevel, gpu->cache);
}

static void device_restore(gpu_common_t *g, DrawContext *draw)
{
	vk_gpu_t *gpu = (vk_gpu_t *)g;

	vk_shaders_device_restore(&gpu->shaders, draw);
	gpu_hw_device_restore(g, draw);
	vk_pipelines_init(&gpu->pipelines, draw);
	set_hacks(render_manager(draw), true);
	/* The cache was saved when all was thrown away. Load it again, or the next save would overwrite the file with only what gets
	 * drawn from now on. */
	load_cache(gpu);
}

static const gpu_ops_t ops = {
	destroy, finish_init, device_lost, device_restore, features,
	begin_frame, gpu_hw_end_frame, gpu_hw_continue_frame,
	gpu_hw_execute, gpu_hw_run, finish_deferred, gpu_hw_sync, NULL, NULL, NULL, NULL,
	gpu_hw_set_display, gpu_hw_prepare_display, gpu_hw_show_display, gpu_hw_presented, gpu_hw_framebuffer_dirty,
	gpu_hw_invalidate, gpu_hw_memory_copy, gpu_hw_memory_set, gpu_hw_read_back, gpu_hw_write_color
};

gpu_common_t *gpu_vulkan_create(DrawContext *draw)
{
	vk_gpu_t *gpu = (vk_gpu_t *)AllocateAlignedMemory(sizeof(vk_gpu_t), 16);
	framebuffer_manager_t *framebuffers;
	gpu_common_t *g;

	if (!gpu)
		return NULL;
	memset(gpu, 0, sizeof(*gpu));
	if (!vk_shaders_init(&gpu->shaders, draw))
	{
		vk_shaders_free(&gpu->shaders);
		FreeAlignedMemory(gpu);
		return NULL;
	}

	g = &gpu->base;
	framebuffers = &g->framebufferManager;
	gpu_common_init(g, &ops, draw);
	gpu_hw_init(g);
	gstate_c_set_use_flags(features(g));
	g->framebuffers = framebuffers;
	fbm_init(framebuffers, draw);

	vk_pipelines_init(&gpu->pipelines, draw);
	vk_draw_engine_init(&gpu->engine, draw);
	g->drawEngine = &gpu->engine.base;
	vk_textures_init(&gpu->textures, draw, &framebuffers->draw2D);
	g->textureCache = &gpu->textures.base;

	gpu->engine.shaders = &gpu->shaders;
	gpu->engine.pipelines = &gpu->pipelines;
	gpu->engine.textures = &gpu->textures;
	gpu->engine.framebuffers = framebuffers;
	gpu->textures.engine = &gpu->engine;
	gpu->textures.base.framebuffers = framebuffers;
	framebuffers->textureCache = g->textureCache;
	framebuffers->drawEngine = g->drawEngine;
	draw_engine_config_changed(g->drawEngine);
	gpu_hw_update_commands();
	texture_cache_config_changed(g->textureCache);
	set_hacks(gpu->engine.render, true);

	if (!gpu_hw_shader_cache_path(gpu->cache, sizeof(gpu->cache), "vkshadercache"))
		gpu->cache[0] = '\0';
	/* This is on a thread of its own, so it can just wait for what there was to make. */
	if (load_cache(gpu))
		vkr_wait_for_pipelines(gpu->engine.render);
	return g;
}
