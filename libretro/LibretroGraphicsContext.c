/* Copyright (c) 2016- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include "libretro/LibretroGraphicsContext.h"

#include "Common/CommonTypes.h"
#include "Common/LogC.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "GPU/Software/SoftGpu.h"

retro_video_refresh_t lr_video_refresh;
retro_hw_get_proc_address_t libretro_get_proc_address;

void retro_set_video_refresh(retro_video_refresh_t cb)
{
	lr_video_refresh = cb;
}

void lr_video_repeat(void)
{
	lr_video_refresh(NULL, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight, 0);
}

void lr_video_show(lr_video_t *v)
{
	lr_video_refresh(RETRO_HW_FRAME_BUFFER_VALID, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight, 0);
}

void lr_video_drop_draw(lr_video_t *v)
{
	draw_destroy(v->draw);
	v->draw = NULL;
}

static void context_reset(void)
{
	lr_video->ops->context_reset(lr_video);
	if (lr_video->draw)
		lr_finish_boot_for_link();
}

static void context_destroy(void)
{
	lr_video->ops->context_destroy(lr_video);
}

void *lr_video_alloc(size_t size, const lr_video_ops_t *ops, enum retro_hw_context_type type, unsigned major, unsigned minor, bool cache)
{
	lr_video_t *v = (lr_video_t *)calloc(1, size);

	if (!v)
		return NULL;
	v->ops = ops;
	v->hw.context_type = type;
	v->hw.version_major = major;
	v->hw.version_minor = minor;
	v->hw.context_reset = context_reset;
	v->hw.context_destroy = context_destroy;
	v->hw.depth = true;
	v->hw.cache_context = cache;
	v->hw.bottom_left_origin = type == RETRO_HW_CONTEXT_OPENGL || type == RETRO_HW_CONTEXT_OPENGL_CORE || type == RETRO_HW_CONTEXT_OPENGLES2;
	if (!lr_environ(RETRO_ENVIRONMENT_SET_HW_RENDER, &v->hw))
	{
		free(v);
		return NULL;
	}
	libretro_get_proc_address = v->hw.get_proc_address;
	return v;
}

/* ---- The software renderer's ---- */

typedef struct lr_software
{
	lr_video_t base;
	u32 pixels[NATIVEWIDTH * NATIVEHEIGHT];   /* where the frontend lends nothing */
} lr_software_t;

static void software_destroy(lr_video_t *v)
{
	free(v);
}

static void software_swap(lr_video_t *v)
{
	const unsigned width = NATIVEWIDTH;
	/* 270 lines are all but the first and the last. */
	const unsigned skip = g_Config.bDisplayCropTo16x9 ? 1 : 0;
	const unsigned height = NATIVEHEIGHT - 2 * skip;
	struct retro_framebuffer fb;

	if (!gpu)
	{
		lr_video_refresh(NULL, width, NATIVEHEIGHT, width * sizeof(u32));
		return;
	}
	/* Into the frontend's own buffer, if it lends one */
	memset(&fb, 0, sizeof(fb));
	fb.width = width;
	fb.height = height;
	fb.access_flags = RETRO_MEMORY_ACCESS_WRITE;
	if (!lr_environ(RETRO_ENVIRONMENT_GET_CURRENT_SOFTWARE_FRAMEBUFFER, &fb) || !fb.data
		|| fb.format != RETRO_PIXEL_FORMAT_XRGB8888 || fb.width != width || fb.height != height
		|| fb.pitch < width * sizeof(u32) || fb.pitch % sizeof(u32) != 0)
	{
		fb.data = ((lr_software_t *)v)->pixels;
		fb.pitch = width * sizeof(u32);
	}
	gpu_soft_write_display(gpu, (u8 *)fb.data, fb.pitch, skip, height);
	lr_video_refresh(fb.data, width, height, fb.pitch);
}

static lr_video_t *software_create(void)
{
	static const lr_video_ops_t ops = { software_destroy, software_swap };
	lr_video_t *v = (lr_video_t *)calloc(1, sizeof(lr_software_t));

	if (!v)
		return NULL;
	v->ops = &ops;
	v->name = "Software";
	v->gpuCore = GPUCORE_SOFTWARE;
	return v;
}

lr_video_t *lr_video_create(void)
{
	enum retro_hw_context_type wanted = RETRO_HW_CONTEXT_DUMMY;
	lr_video_t *v = NULL;
	bool any;

	if (lr_backend != RETRO_HW_CONTEXT_DUMMY)
		wanted = lr_backend;
	else if (!lr_environ(RETRO_ENVIRONMENT_GET_PREFERRED_HW_RENDER, &wanted))
		wanted = RETRO_HW_CONTEXT_DUMMY;
	any = wanted == RETRO_HW_CONTEXT_DUMMY;

#ifndef __SWITCH__
#ifndef USING_GLES2
	if (any || wanted == RETRO_HW_CONTEXT_OPENGL_CORE)
		v = lr_gl_create(true);
#endif
	if (!v && (any || wanted == RETRO_HW_CONTEXT_OPENGL || wanted == RETRO_HW_CONTEXT_OPENGLES3))
		v = lr_gl_create(false);
	if (!v && (any || wanted == RETRO_HW_CONTEXT_VULKAN))
		v = lr_vulkan_create();
#endif
#ifdef HAVE_DEKO3D
	if (!v && (any || wanted == RETRO_HW_CONTEXT_DEKO3D))
		v = lr_d3d12_create();
#endif
#ifdef _WIN32
	if (!v && wanted == RETRO_HW_CONTEXT_D3D9)
		v = lr_d3d9_create();
	if (!v && wanted == RETRO_HW_CONTEXT_D3D12)
		v = lr_d3d12_create();
	if (!v && (any || wanted == RETRO_HW_CONTEXT_D3D11))
		v = lr_d3d11_create();
#endif
	return v ? v : software_create();
}
