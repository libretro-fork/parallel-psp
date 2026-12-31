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

#include "GPU/GLES/GPU_GLES.h"

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/MemoryUtil.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "GPU/GPUState.h"

enum
{
	/* How often the shaders are saved, besides at the exit: about every 10 minutes at 60fps */
	SAVE_FRAMES_MASK = 32767
};

typedef struct gl_gpu
{
	gpu_common_t base;
	gl_draw_engine_t drawEngine;
	gl_textures_t textures;
	gl_shaders_t shaders;
	gl_tests_t tests;
	char shaderCache[2048 + 64]; /* empty without one */
} gl_gpu_t;

static void destroy(gpu_common_t *g)
{
	gl_gpu_t *gpu = (gl_gpu_t *)g;

	/* Everything is cleared already if the device was lost before. */
	if (g->draw && gpu->shaderCache[0])
		gl_shaders_save(&gpu->shaders, gpu->shaderCache);
	gl_tests_free(&gpu->tests);
	gl_draw_engine_free(&gpu->drawEngine);
	gpu_hw_free(g);
	gl_shaders_free(&gpu->shaders);
	gpu_common_free(g);
	FreeAlignedMemory(gpu);
}

/* Take the raw GL extension and versioning data and turn into feature flags.
 * TODO: This should use the caps more and more, and eventually this can be shared between all the backends. */
static u32 features(gpu_common_t *g)
{
	const DrawContext *draw = g->draw;
	const bool es2 = gl_extensions.IsGLES && !gl_extensions.GLES3;
	u32 flags = gpu_hw_features(draw) | GPU_USE_16BIT_FORMATS;

	if (!draw->shaderLanguageDesc.bitwiseOps)
		flags |= GPU_USE_FRAGMENT_TEST_CACHE;
	/* Can't use switch-case in older glsl. */
	if (es2 || (!gl_extensions.IsGLES && !gl_version_at_least(1, 3)))
		flags &= ~GPU_USE_LIGHT_UBERSHADER;

	flags = gpu_hw_features_late(draw, flags);

	if ((draw->bugs & GPU_BUG_ADRENO_RESOURCE_DEADLOCK) && psp_compat_flags()->OldAdrenoPixelDepthRoundingGL)
		flags |= GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT;
	/* This is a bit ugly, but lets us reuse most of the depth logic in GPUCommon. */
	if ((flags & GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT) && es2)
	{
		flags &= ~GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT;
		flags |= GPU_ROUND_DEPTH_TO_16BIT;
	}
	if (g_Config.bSkipBufferEffects)
		flags |= GPU_USE_NONBUFFERED_FLIP;
	return flags;
}

static void begin_frame(gpu_common_t *g)
{
	gl_gpu_t *gpu = (gl_gpu_t *)g;

	gpu_hw_begin_frame(g);
	gl_draw_engine_begin_frame(&gpu->drawEngine);
	texture_cache_start_frame(g->textureCache);

	if (gpu->shaderCache[0] && !(gpuStats.totals.numFlips & SAVE_FRAMES_MASK) && CORE_STATE() == CORE_RUNNING_CPU)
		gl_shaders_save(&gpu->shaders, gpu->shaderCache);

	gstate_c_dirty(DIRTY_ALL_UNIFORMS | DIRTY_FRAGMENTSHADER_STATE | DIRTY_VERTEXSHADER_STATE);
	fbm_begin_frame(g->framebuffers);
	gl_tests_begin_frame(&gpu->tests);
	if (gstate_c.useFlagsChanged)
	{
		/* TODO: It'd be better to recompile them in the background, probably?
		 * This most likely means that saw equal depth changed. */
		WARN_LOG(LOG_G3D, "Shader use flags changed, clearing all shaders and depth buffers");
		gl_shaders_clear(&gpu->shaders);
		fbm_clear_all_depth(g->framebuffers);
		gstate_c.useFlagsChanged = false;
	}
}

/* What there is to draw is uploaded and run once the frame is handed over. */
static void end_frame(gpu_common_t *g)
{
}

/* This finishes reading any vertex data that is pending. */
static void finish_deferred(gpu_common_t *g)
{
	draw_engine_flush(g->drawEngine);
}

/* Simply drops all caches and textures. */
static void device_lost(gpu_common_t *g)
{
	gl_gpu_t *gpu = (gl_gpu_t *)g;

	gl_tests_clear(&gpu->tests);
	gpu->tests.render = NULL;
	gpu_hw_device_lost(g);
	gl_shaders_device_lost(&gpu->shaders);
}

static void device_restore(gpu_common_t *g, DrawContext *draw)
{
	gl_gpu_t *gpu = (gl_gpu_t *)g;

	gl_shaders_device_restore(&gpu->shaders, draw);
	gpu_hw_device_restore(g, draw);
	gl_tests_init(&gpu->tests, draw);
}

static const gpu_ops_t ops = {
	destroy, NULL, device_lost, device_restore, features,
	begin_frame, end_frame, gpu_hw_continue_frame,
	gpu_hw_execute, gpu_hw_run, finish_deferred, gpu_hw_sync, NULL, NULL, NULL, NULL,
	gpu_hw_set_display, gpu_hw_prepare_display, gpu_hw_show_display, gpu_hw_presented, gpu_hw_framebuffer_dirty,
	gpu_hw_invalidate, gpu_hw_memory_copy, gpu_hw_memory_set, gpu_hw_read_back, gpu_hw_write_color
};

gpu_common_t *gpu_gles_create(DrawContext *draw)
{
	gl_gpu_t *gpu = (gl_gpu_t *)AllocateAlignedMemory(sizeof(gl_gpu_t), 16);
	framebuffer_manager_t *framebuffers;
	gpu_common_t *g;

	if (!gpu)
		return NULL;
	memset(gpu, 0, sizeof(*gpu));
	if (!gl_shaders_init(&gpu->shaders, draw))
	{
		gl_shaders_free(&gpu->shaders);
		FreeAlignedMemory(gpu);
		return NULL;
	}
	g = &gpu->base;
	framebuffers = &g->framebufferManager;
	gpu_common_init(g, &ops, draw);
	gpu_hw_init(g);
	gl_draw_engine_init(&gpu->drawEngine, draw);
	g->drawEngine = &gpu->drawEngine.base;
	gl_tests_init(&gpu->tests, draw);
	gstate_c_set_use_flags(features(g));

	g->framebuffers = framebuffers;
	fbm_init(framebuffers, draw);
	framebuffers->gl = true;
	gl_textures_init(&gpu->textures, draw, &framebuffers->draw2D);
	g->textureCache = &gpu->textures.base;
	gpu->drawEngine.shaders = &gpu->shaders;
	gpu->drawEngine.textures = &gpu->textures;
	gpu->drawEngine.tests = &gpu->tests;
	gpu->drawEngine.framebuffers = framebuffers;
	draw_engine_config_changed(g->drawEngine);
	framebuffers->textureCache = g->textureCache;
	framebuffers->drawEngine = g->drawEngine;
	fbm_start(framebuffers, g->msaaLevel);
	gpu->textures.base.framebuffers = framebuffers;
	gpu_hw_update_commands();
	texture_cache_config_changed(g->textureCache);

	if (!gpu_hw_shader_cache_path(gpu->shaderCache, sizeof(gpu->shaderCache), "glshadercache"))
		gpu->shaderCache[0] = 0;
	/* The flags were only just set, and what is made here is made for them. */
	if (gpu->shaderCache[0] && gl_shaders_load(&gpu->shaders, gpu->shaderCache))
		gstate_c.useFlagsChanged = false;
	return g;
}
