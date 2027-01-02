/* Copyright (c) 2016- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <stdlib.h>

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/LogC.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "libretro/LibretroGraphicsContext.h"

#ifdef USING_GLES2
#define ANY_CONTEXT RETRO_HW_CONTEXT_OPENGLES2
#else
#define ANY_CONTEXT RETRO_HW_CONTEXT_OPENGL
#endif

typedef struct lr_gl
{
	lr_video_t base;
	gl_render_manager_t *render;
	bool core;                          /* a core profile, else whatever the frontend has */
} lr_gl_t;

#define RENDER (((lr_gl_t *)v)->render)

static void drop_draw(lr_video_t *v)
{
	lr_video_drop_draw(v);
	RENDER = NULL;
}

static void gl_destroy(lr_video_t *v)
{
	drop_draw(v);
	free(v);
}

static bool create_draw(lr_video_t *v)
{
#ifndef USING_GLES2
	/* Every entry point from the frontend's own loader, whatever window system it is on */
	GLResolveSymbols(libretro_get_proc_address);
#endif
	/* Apple's core driver doesn't list ARB_framebuffer_object and ARB_vertex_array_object as extensions: they are
	 * taken as there if this is known. */
	if (((lr_gl_t *)v)->core)
		SetGLCoreContext(true);
	CheckGLExtensions();

	v->draw = T3DCreateGLContext();
	if (!v->draw)
		return false;
	RENDER = (gl_render_manager_t *)(uintptr_t)draw_native(v->draw, DRAW_NATIVE_RENDER_MANAGER);
	glr_set_inflight_frames(RENDER, g_Config.iInflightFrames);
	draw_create_presets(v->draw);
	return true;
}

static void gl_context_reset(lr_video_t *v)
{
	INFO_LOG(LOG_G3D, "Context reset");
	if (gpu)
	{
		lr_emu_pause();
		gpu_device_lost();
	}
	if (v->draw)
		draw_handle_event(v->draw, DRAW_EVENT_LOST_BACKBUFFER, -1, -1, NULL, NULL);
	else if (!create_draw(v))
		return;
	draw_handle_event(v->draw, DRAW_EVENT_GOT_BACKBUFFER, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight, NULL, NULL);
	if (gpu)
	{
		gpu_device_restore(v->draw);
		lr_emu_start();
	}
}

static void gl_context_destroy(lr_video_t *v)
{
	INFO_LOG(LOG_G3D, "Context destroy");
	lr_emu_stop();
	if (gpu)
		gpu_device_lost();
	if (v->draw)
		drop_draw(v);
}

static void gl_notify_paused(lr_video_t *v)
{
	glr_notify_paused(RENDER);
}

static void gl_notify_exit(lr_video_t *v)
{
	glr_notify_exit(RENDER);
}

static void gl_thread_start(lr_video_t *v)
{
	glr_thread_start(RENDER);
}

static void gl_thread_end(lr_video_t *v)
{
	glr_thread_end(RENDER);
}

static bool gl_thread_held(lr_video_t *v)
{
	return glr_thread_held(RENDER);
}

static bool gl_thread_frame(lr_video_t *v, bool may_hold)
{
	g_defaultFBO = v->hw.get_current_framebuffer();
	return glr_thread_frame(RENDER, may_hold);
}

static bool gl_thread_run_until_paused(lr_video_t *v)
{
	g_defaultFBO = v->hw.get_current_framebuffer();
	return glr_thread_run_until_paused(RENDER);
}

lr_video_t *lr_gl_create(bool core)
{
	static const lr_video_ops_t ops =
	{
		gl_destroy,
		lr_video_show,
		gl_context_reset,
		gl_context_destroy,
		NULL,
		NULL,
		NULL,
		NULL,
		NULL,
		gl_notify_paused,
		gl_notify_exit,
		gl_thread_start,
		gl_thread_end,
		gl_thread_frame,
		gl_thread_held,
		gl_thread_run_until_paused
	};
	lr_gl_t *gl = (lr_gl_t *)lr_video_alloc(sizeof(*gl), &ops, core ? RETRO_HW_CONTEXT_OPENGL_CORE : ANY_CONTEXT, core ? 3 : 0, core ? 1 : 0, false);

	if (!gl)
		return NULL;
	gl->base.name = core ? "OpenGL Core" : "OpenGL";
	gl->base.gpuCore = GPUCORE_GLES;
	gl->core = core;
	g_Config.iGPUBackend = GPU_BACKEND_OPENGL;
	return &gl->base;
}
