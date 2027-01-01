/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The frontend's Direct3D 9 device, which the two take turns with */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include "Common/GPU/D3D9/D3D9StateCache.h"
#include <libretro_d3d9.h>

#include "Common/GPU/thin3d_create.h"
#include "Common/LogC.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "libretro/LibretroGraphicsContext.h"

/* One for each sync index */
#define SLOTS 32

typedef struct d3d9_slot
{
	IDirect3DTexture9 *texture;
	IDirect3DSurface9 *color;
	IDirect3DSurface9 *depth;
	unsigned width;
	unsigned height;
} d3d9_slot_t;

typedef struct lr_d3d9
{
	lr_video_t base;
	struct retro_hw_render_interface_d3d9 iface;
	d3d9_slot_t slots[SLOTS];
	struct gpu_common *lost;            /* told that its device is, until it is restored */
	int frameSlot;                      /* -1 outside of a frame */
	int boundSlot;
	int heldSlot;                       /* whose picture isn't done */
	bool live;
	bool scene;
} lr_d3d9_t;

#define SELF ((lr_d3d9_t *)v)

static void lock(lr_video_t *v)
{
	if (SELF->live && SELF->iface.lock_context(SELF->iface.handle) && v->draw)
	{
		draw_invalidate(v->draw);
		dxstate_restore();
	}
}

static void unlock(lr_video_t *v)
{
	if (SELF->live)
		SELF->iface.unlock_context(SELF->iface.handle);
}

static void free_slot(d3d9_slot_t *slot)
{
	if (slot->depth)
		IDirect3DSurface9_Release(slot->depth);
	if (slot->color)
		IDirect3DSurface9_Release(slot->color);
	if (slot->texture)
		IDirect3DTexture9_Release(slot->texture);
	memset(slot, 0, sizeof(*slot));
}

static bool make_slot(lr_video_t *v, d3d9_slot_t *slot, unsigned width, unsigned height)
{
	IDirect3DDevice9 *device = SELF->iface.device;

	if (slot->texture && slot->width == width && slot->height == height)
		return true;
	free_slot(slot);
	if (!width || !height
		|| FAILED(IDirect3DDevice9_CreateTexture(device, width, height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &slot->texture, NULL))
		|| FAILED(IDirect3DTexture9_GetSurfaceLevel(slot->texture, 0, &slot->color))
		|| FAILED(IDirect3DDevice9_CreateDepthStencilSurface(device, width, height, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, TRUE, &slot->depth, NULL)))
	{
		free_slot(slot);
		return false;
	}
	slot->width = width;
	slot->height = height;
	return true;
}

static void lose_backbuffer(lr_video_t *v)
{
	if (v->draw && SELF->boundSlot >= 0)
		draw_handle_event(v->draw, DRAW_EVENT_LOST_BACKBUFFER, -1, -1, NULL, NULL);
	SELF->boundSlot = -1;
	SELF->heldSlot = -1;
}

static void end_scene(lr_video_t *v)
{
	if (SELF->scene)
		IDirect3DDevice9_EndScene(SELF->iface.device);
	SELF->scene = false;
}

static void context_destroy(lr_video_t *v)
{
	int i;

	if (!SELF->live)
		return;
	/* This may come from within the frontend's video refresh, when the device was given back already. */
	if (SELF->frameSlot < 0)
		lock(v);
	end_scene(v);
	if (gpu && SELF->lost != gpu)
	{
		gpu_device_lost();
		SELF->lost = gpu;
	}
	lose_backbuffer(v);
	lr_video_drop_draw(v);
	for (i = 0; i < SLOTS; i++)
		free_slot(&SELF->slots[i]);
	dxstate_set_device(NULL);
	SELF->frameSlot = -1;
	unlock(v);
	SELF->live = false;
	memset(&SELF->iface, 0, sizeof(SELF->iface));
}

static void context_reset(lr_video_t *v)
{
	struct retro_hw_render_interface_d3d9 *incoming = NULL;

	if (!lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, &incoming) || !incoming
		|| incoming->interface_type != RETRO_HW_RENDER_INTERFACE_D3D9
		|| incoming->interface_version < RETRO_HW_RENDER_INTERFACE_D3D9_VERSION
		|| !incoming->device || !incoming->lock_context || !incoming->unlock_context
		|| !incoming->set_texture || !incoming->get_sync_index || !incoming->get_sync_index_mask
		|| !incoming->wait_sync_index)
	{
		ERROR_LOG(LOG_G3D, "Missing or invalid libretro D3D9 render interface");
		return;
	}
	context_destroy(v);
	SELF->iface = *incoming;
	SELF->live = true;
	lock(v);
	dxstate_set_device(SELF->iface.device);
	v->draw = T3DCreateDX9Context(SELF->iface.device);
	if (!v->draw || !draw_create_presets(v->draw))
	{
		ERROR_LOG(LOG_G3D, "Unable to create D3D9 drawing context");
		unlock(v);
		context_destroy(v);
		return;
	}
	if (gpu && SELF->lost == gpu)
		gpu_device_restore(v->draw);
	SELF->lost = NULL;
	unlock(v);
}

static void frame_begin(lr_video_t *v)
{
	lr_d3d9_t *self = SELF;
	const unsigned width = g_CoreParameter.pixelWidth;
	const unsigned height = g_CoreParameter.pixelHeight;
	d3d9_slot_t *slot;
	unsigned index;

	if (!self->live || !v->draw || self->frameSlot >= 0)
		return;
	index = self->iface.get_sync_index(self->iface.handle);
	if (index >= SLOTS || !(self->iface.get_sync_index_mask(self->iface.handle) & (1u << index)))
	{
		ERROR_LOG(LOG_G3D, "Invalid D3D9 sync index %u", index);
		return;
	}
	/* Before the lock: the frontend must be able to finish its queued frame meanwhile. */
	self->iface.wait_sync_index(self->iface.handle);
	lock(v);
	/* The frontend hasn't had the one that isn't done. */
	if (self->heldSlot >= 0)
		index = self->heldSlot;
	self->heldSlot = -1;
	self->frameSlot = (int)index;
	slot = &self->slots[index];
	if ((slot->width != width || slot->height != height) && self->boundSlot == (int)index)
		lose_backbuffer(v);
	if (!make_slot(v, slot, width, height))
	{
		ERROR_LOG(LOG_G3D, "Failed to allocate D3D9 frame texture");
		return;
	}
	if (self->boundSlot != (int)index)
	{
		draw_handle_event(v->draw, DRAW_EVENT_GOT_BACKBUFFER, width, height, slot->color, slot->depth);
		self->boundSlot = (int)index;
	}
	self->scene = SUCCEEDED(IDirect3DDevice9_BeginScene(self->iface.device));
}

static void swap(lr_video_t *v)
{
	bool done = false;

	if (SELF->frameSlot >= 0)
	{
		done = SELF->scene && SELF->boundSlot == SELF->frameSlot;
		end_scene(v);
		if (done)
		{
			SELF->iface.set_texture(SELF->iface.handle, SELF->slots[SELF->frameSlot].texture);
			draw_handle_event(v->draw, DRAW_EVENT_PRESENTED, 0, 0, NULL, NULL);
		}
		SELF->frameSlot = -1;
		unlock(v);
	}
	if (done)
		lr_video_show(v);
	else
		lr_video_repeat();
}

static void hold(lr_video_t *v)
{
	if (SELF->frameSlot < 0)
		return;
	end_scene(v);
	SELF->heldSlot = SELF->frameSlot;
	SELF->frameSlot = -1;
	unlock(v);
}

static void destroy(lr_video_t *v)
{
	context_destroy(v);
	free(v);
}

lr_video_t *lr_d3d9_create(void)
{
	static const lr_video_ops_t ops = { destroy, swap, context_reset, context_destroy, NULL, frame_begin, lock, unlock, hold };
	lr_video_t *v = (lr_video_t *)lr_video_alloc(sizeof(lr_d3d9_t), &ops, RETRO_HW_CONTEXT_D3D9, 9, 0, false);

	if (!v)
		return NULL;
	v->name = "DirectX 9";
	v->gpuCore = GPUCORE_DIRECTX9;
	SELF->frameSlot = -1;
	SELF->boundSlot = -1;
	SELF->heldSlot = -1;
	g_Config.iGPUBackend = GPU_BACKEND_DIRECT3D9;
	return v;
}
