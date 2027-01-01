/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The frontend's Direct3D 12 device and queue (RETRO_HW_CONTEXT_D3D12), or on the Nintendo Switch its
 * deko3d device (RETRO_HW_CONTEXT_DEKO3D). The frames are drawn into textures that the device core
 * (Common/GPU/D3D12/psp_d3d12.h) keeps, one per sync index. */

#include <retro_posix_source.h>

#include <stdlib.h>

#include "Common/GPU/D3D12/psp_d3d12.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/LogC.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "GPU/Common/temporal_upscaler.h"
#include "libretro/LibretroGraphicsContext.h"

#ifdef HAVE_DEKO3D
#include "Common/GPU/Deko3D/psp_deko3d_library.h"
#define INTERFACE_TYPE RETRO_HW_RENDER_INTERFACE_DEKO3D
#define INTERFACE_VERSION RETRO_HW_RENDER_INTERFACE_DEKO3D_VERSION
#else
#include <libretro_d3d12.h>
#define INTERFACE_TYPE RETRO_HW_RENDER_INTERFACE_D3D12
#define INTERFACE_VERSION RETRO_HW_RENDER_INTERFACE_D3D12_VERSION
#endif

typedef struct lr_d3d12
{
	lr_video_t base;
	struct gpu_common *lost;            /* told that its device is, until it is restored */
	int width;
	int height;
	unsigned shown;                     /* frames that the device had handed over at the last swap */
} lr_d3d12_t;

#define SELF ((lr_d3d12_t *)v)

static void lose_gpu(lr_video_t *v)
{
	if (!gpu || SELF->lost == gpu)
		return;
	gpu_device_lost();
	SELF->lost = gpu;
}

/* The interface is fetched at every reset: a frontend that rebuilt its driver hands out another device, queue
 * or version. */
static void create_draw(lr_video_t *v)
{
	const PD3D12_INTERFACE *iface = NULL;

	if (!lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&iface) || !iface)
	{
		ERROR_LOG(LOG_G3D, "Failed to get HW rendering interface!");
		return;
	}
	if (iface->interface_type != INTERFACE_TYPE || iface->interface_version < INTERFACE_VERSION)
	{
		ERROR_LOG(LOG_G3D, "HW render interface is not " PD3D12_NAME " (type %d, version %u)!", (int)iface->interface_type, iface->interface_version);
		return;
	}
	v->draw = T3DCreateD3D12Context(iface);
	SELF->shown = 0;
}

static void context_reset(lr_video_t *v)
{
	const struct retro_hw_render_upscaler_interface *upscaler = NULL;

	INFO_LOG(LOG_G3D, "Context reset");
	lose_gpu(v);
	/* Nothing that was made on the device of before is kept. */
	lr_video_drop_draw(v);
	if (!lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler)
		|| !upscaler || upscaler->interface_version != RETRO_HW_RENDER_UPSCALER_INTERFACE_VERSION)
		upscaler = NULL;
	tu_set_interface(upscaler);
	create_draw(v);
	if (!v->draw || !draw_create_presets(v->draw))
	{
		ERROR_LOG(LOG_G3D, "The " PD3D12_NAME " draw context could not be made");
		lr_video_drop_draw(v);
		return;
	}
	SELF->width = g_CoreParameter.pixelWidth;
	SELF->height = g_CoreParameter.pixelHeight;
	draw_handle_event(v->draw, DRAW_EVENT_GOT_BACKBUFFER, SELF->width, SELF->height, NULL, NULL);
	if (gpu && SELF->lost == gpu)
		gpu_device_restore(v->draw);
	SELF->lost = NULL;
}

static void context_destroy(lr_video_t *v)
{
	INFO_LOG(LOG_G3D, "Context destroy");
	if (lr_runs_behind)
		INFO_LOG(LOG_G3D, PD3D12_NAME ": %lu runs began no frame, the queue being behind", lr_runs_behind);
	lr_runs_behind = 0;
	lose_gpu(v);
	/* The frontend is done with the device: everything that was made on it goes now, and the upscaler's interface
	 * with the context. */
	lr_video_drop_draw(v);
	tu_set_interface(NULL);
}

/* The frames change size in place: the textures of the old size are let go once the frontend is done with them,
 * and its driver stays as it is. */
static void output_size(lr_video_t *v, int width, int height)
{
	if (!v->draw || (width == SELF->width && height == SELF->height))
		return;
	SELF->width = width;
	SELF->height = height;
	draw_handle_event(v->draw, DRAW_EVENT_RESIZED, width, height, NULL, NULL);
}

static void frame_begin(lr_video_t *v)
{
	output_size(v, g_CoreParameter.pixelWidth, g_CoreParameter.pixelHeight);
}

static void swap(lr_video_t *v)
{
	unsigned frames = SELF->shown;

	if (v->draw)
		frames = pd3d12_stats((pd3d12_t *)(uintptr_t)draw_native(v->draw, DRAW_NATIVE_DEVICE_EX))->frames;
	if (frames == SELF->shown)
	{
		lr_video_repeat();
		return;
	}
	SELF->shown = frames;
	lr_video_show(v);
}

static void destroy(lr_video_t *v)
{
	lr_video_drop_draw(v);
	free(v);
}

lr_video_t *lr_d3d12_create(void)
{
	static const lr_video_ops_t ops = { destroy, swap, context_reset, context_destroy, output_size, frame_begin };
	lr_video_t *v;
#ifdef HAVE_DEKO3D
	/* The library is the frontend's: one built without it is not asked. */
	if (!pdk3d_library_there())
		return NULL;
	v = (lr_video_t *)lr_video_alloc(sizeof(lr_d3d12_t), &ops, RETRO_HW_CONTEXT_DEKO3D, 1, 0, false);
	if (!v)
		return NULL;
	v->name = "deko3d";
#else
	/* Alive until retro_deinit, as the frontend keeps the pointer */
	static const struct retro_hw_render_context_negotiation_interface_d3d12 negotiation =
	{
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12,
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12_VERSION,
		RETRO_HW_RENDER_INTERFACE_D3D12_VERSION_2
	};
	struct retro_hw_render_context_negotiation_interface probe;
	const struct retro_hw_render_upscaler_interface *upscaler = NULL;

	v = (lr_video_t *)lr_video_alloc(sizeof(lr_d3d12_t), &ops, RETRO_HW_CONTEXT_D3D12, 12, 0, false);
	if (!v)
		return NULL;
	v->name = "DirectX 12";
	/* Asked for beside SET_HW_RENDER: a frontend then knows that this core feeds its temporal upscaler; the interface
	 * itself is asked for once the context is up. */
	lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_UPSCALER_INTERFACE, (void *)&upscaler);
	/* For version 2, where the frame is handed over with its fence. A frontend that doesn't know the type answers 0,
	 * and hands out version 1. */
	probe.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D12;
	probe.interface_version = 0;
	if (lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe) && probe.interface_version >= 1)
		lr_environ(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void *)&negotiation);
#endif
	v->gpuCore = GPUCORE_DIRECTX12;
	g_Config.iGPUBackend = GPU_BACKEND_DIRECT3D12;
	return v;
}
