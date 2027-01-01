/* Copyright (c) 2016- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The frontend's Direct3D 11 device and context. From interface version 2 on the two take turns with the context, and
 * the frontend reads the pictures where they were drawn. */

#include <retro_posix_source.h>

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include "Common/GPU/D3D9/D3DCompilerLoader.h"
#include <d3d11.h>
#define HAVE_D3D11
#include <libretro_d3d.h>

#include "Common/GPU/thin3d_create.h"
#include "Common/LogC.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/GPUC.h"
#include "GPU/GPUCommon.h"
#include "libretro/LibretroGraphicsContext.h"

/* One for each sync index that the frontend can hand out */
#define SLOTS 32

typedef struct d3d11_slot
{
	ID3D11Texture2D *texture;
	ID3D11RenderTargetView *target;
	UINT width;
	UINT height;
} d3d11_slot_t;

typedef struct lr_d3d11
{
	lr_video_t base;
	struct retro_hw_render_interface_d3d11 iface;
	/* Version 1 has the first only, and leaves this view of it at the pixel shader's slot 0 for the frontend. */
	d3d11_slot_t slots[SLOTS];
	ID3D11ShaderResourceView *view;
	struct gpu_common *lost;            /* told that its device is, until it is restored */
	int boundSlot;
	int frameSlot;                      /* -1 outside of a frame */
	int heldSlot;                       /* whose picture isn't done */
	bool turns;                         /* version 2 */
	bool live;
} lr_d3d11_t;

#define SELF ((lr_d3d11_t *)v)

/* Fetched at every reset: a frontend that rebuilt its driver may hand out another handle, context or version. */
static bool fetch_interface(struct retro_hw_render_interface_d3d11 *out)
{
	const struct retro_hw_render_interface_d3d11 *iface = NULL;

	if (!lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_INTERFACE, (void *)&iface) || !iface)
	{
		ERROR_LOG(LOG_G3D, "Failed to get HW rendering interface!");
		return false;
	}
	if (iface->interface_type != RETRO_HW_RENDER_INTERFACE_D3D11)
	{
		ERROR_LOG(LOG_G3D, "HW render interface is not D3D11!");
		return false;
	}
	memset(out, 0, sizeof(*out));
	if (iface->interface_version == RETRO_HW_RENDER_INTERFACE_D3D11_VERSION)
		/* A version 1 frontend's struct ends where version 2 begins. */
		memcpy(out, iface, offsetof(struct retro_hw_render_interface_d3d11, lock_context));
	else if (iface->interface_version == RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2)
		*out = *iface;
	else
	{
		ERROR_LOG(LOG_G3D, "HW render interface version %u not supported!", iface->interface_version);
		return false;
	}
	/* Direct3D 9 is for what is older. */
	if (out->featureLevel < D3D_FEATURE_LEVEL_10_0)
	{
		ERROR_LOG(LOG_G3D, "D3D11 featureLevel not high enough - rejecting!");
		return false;
	}
	return true;
}

static void lock(lr_video_t *v)
{
	if (!SELF->live || !SELF->turns)
		return;
	/* Outside of a frame nothing sets the cached states again. */
	if (SELF->iface.lock_context(SELF->iface.handle) && v->draw && SELF->frameSlot < 0)
	{
		ID3D11DeviceContext_ClearState(SELF->iface.context);
		draw_invalidate(v->draw);
	}
}

static void unlock(lr_video_t *v)
{
	if (SELF->live && SELF->turns)
		SELF->iface.unlock_context(SELF->iface.handle);
}

static void free_slot(d3d11_slot_t *slot)
{
	if (slot->target)
		ID3D11RenderTargetView_Release(slot->target);
	if (slot->texture)
		ID3D11Texture2D_Release(slot->texture);
	memset(slot, 0, sizeof(*slot));
}

static bool make_slot(lr_video_t *v, d3d11_slot_t *slot, UINT width, UINT height)
{
	D3D11_TEXTURE2D_DESC desc;

	if (slot->texture && slot->width == width && slot->height == height)
		return true;
	free_slot(slot);
	memset(&desc, 0, sizeof(desc));
	desc.Width = width;
	desc.Height = height;
	desc.MipLevels = 1;
	desc.ArraySize = 1;
	desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	desc.SampleDesc.Count = 1;
	desc.Usage = D3D11_USAGE_DEFAULT;
	desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
	if (FAILED(ID3D11Device_CreateTexture2D(SELF->iface.device, &desc, NULL, &slot->texture))
		|| FAILED(ID3D11Device_CreateRenderTargetView(SELF->iface.device, (ID3D11Resource *)slot->texture, NULL, &slot->target)))
	{
		ERROR_LOG(LOG_G3D, "Failed to create a %ux%u texture for the frontend", width, height);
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
	if (SELF->view)
		ID3D11ShaderResourceView_Release(SELF->view);
	SELF->view = NULL;
}

/* False if there is none */
static bool bind_slot(lr_video_t *v, int index)
{
	d3d11_slot_t *slot = &SELF->slots[index];
	const UINT width = g_CoreParameter.pixelWidth;
	const UINT height = g_CoreParameter.pixelHeight;

	if (index == SELF->boundSlot && (slot->width != width || slot->height != height))
		lose_backbuffer(v);
	if (!make_slot(v, slot, width, height))
		return false;
	if (index != SELF->boundSlot)
		draw_handle_event(v->draw, DRAW_EVENT_GOT_BACKBUFFER, width, height, slot->target, slot->texture);
	SELF->boundSlot = index;
	return true;
}

static void drop_draw(lr_video_t *v)
{
	int i;

	lose_backbuffer(v);
	for (i = 0; i < SLOTS; i++)
		free_slot(&SELF->slots[i]);
	lr_video_drop_draw(v);
}

static void lose_gpu(lr_video_t *v)
{
	if (!gpu || SELF->lost == gpu)
		return;
	gpu_device_lost();
	SELF->lost = gpu;
}

static void context_reset(lr_video_t *v)
{
	struct retro_hw_render_interface_d3d11 iface;

	INFO_LOG(LOG_G3D, "Context reset");
	if (!fetch_interface(&iface))
		return;
	if (iface.interface_version >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2 && iface.lock_context(iface.handle))
		ID3D11DeviceContext_ClearState(iface.context);
	lose_gpu(v);

	/* Nothing that was made for another device, context or version is kept. */
	if (v->draw && (iface.device != SELF->iface.device || iface.context != SELF->iface.context
		|| iface.interface_version != SELF->iface.interface_version))
		drop_draw(v);
	SELF->iface = iface;
	SELF->turns = iface.interface_version >= RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2;
	SELF->live = true;
	if (!v->draw)
	{
		ptr_D3DCompile = iface.D3DCompile;
		v->draw = T3DCreateD3D11Context(iface.device, iface.context, iface.featureLevel);
		if (v->draw)
			draw_create_presets(v->draw);
	}

	/* In version 2 they are bound frame by frame, once the frontend is done with the sync index's. */
	lose_backbuffer(v);
	if (v->draw && !SELF->turns && bind_slot(v, 0)
		&& FAILED(ID3D11Device_CreateShaderResourceView(iface.device, (ID3D11Resource *)SELF->slots[0].texture, NULL, &SELF->view)))
		SELF->view = NULL;
	if (v->draw && gpu && SELF->lost == gpu)
		gpu_device_restore(v->draw);
	SELF->lost = NULL;
	unlock(v);
}

static void context_destroy(lr_video_t *v)
{
	INFO_LOG(LOG_G3D, "Context destroy");
	if (!SELF->live)
		return;
	/* The frontend is done with the context: everything that was made on it goes now, while it can still be taken. */
	lock(v);
	lose_gpu(v);
	drop_draw(v);
	unlock(v);
	SELF->live = false;
}

static void frame_begin(lr_video_t *v)
{
	lr_d3d11_t *self = SELF;
	unsigned index;

	if (!self->live || !v->draw || self->frameSlot >= 0)
		return;
	/* The frontend draws on this context between frames, and leaves stages bound that nothing here ever sets (a geometry
	 * shader, say). The states that are needed are set again by what begins the frame. */
	if (!self->turns)
	{
		ID3D11DeviceContext_ClearState(self->iface.context);
		return;
	}
	index = self->iface.get_sync_index(self->iface.handle);
	if (index >= SLOTS)
		return;
	self->iface.wait_sync_index(self->iface.handle);
	if (self->iface.lock_context(self->iface.handle))
		ID3D11DeviceContext_ClearState(self->iface.context);
	/* The frontend hasn't had the one that isn't done. */
	if (self->heldSlot >= 0)
		index = self->heldSlot;
	self->heldSlot = -1;
	self->frameSlot = (int)index;
	bind_slot(v, (int)index);
}

static void swap(lr_video_t *v)
{
	lr_d3d11_t *self = SELF;
	ID3D11DeviceContext *context = self->iface.context;
	ID3D11ShaderResourceView *none = NULL;
	const int index = self->frameSlot;
	bool done;

	if (!self->live || !v->draw || (self->turns && index < 0))
	{
		lr_video_repeat();
		return;
	}
	ID3D11DeviceContext_OMSetRenderTargets(context, 0, NULL, NULL);
	if (self->turns)
	{
		done = self->boundSlot == index;
		self->frameSlot = -1;
		if (done)
		{
			self->iface.set_texture(self->iface.handle, self->slots[index].texture);
			draw_handle_event(v->draw, DRAW_EVENT_PRESENTED, 0, 0, NULL, NULL);
		}
		unlock(v);
		if (done)
			lr_video_show(v);
		else
			lr_video_repeat();
		return;
	}
	ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &self->view);
	lr_video_show(v);
	ID3D11DeviceContext_PSSetShaderResources(context, 0, 1, &none);
	if (v->draw)
		draw_handle_event(v->draw, DRAW_EVENT_PRESENTED, 0, 0, NULL, NULL);
}

static void hold(lr_video_t *v)
{
	if (!SELF->live)
		return;
	ID3D11DeviceContext_OMSetRenderTargets(SELF->iface.context, 0, NULL, NULL);
	if (SELF->frameSlot < 0)
		return;
	SELF->heldSlot = SELF->frameSlot;
	SELF->frameSlot = -1;
	unlock(v);
}

static void destroy(lr_video_t *v)
{
	lock(v);
	drop_draw(v);
	unlock(v);
	free(v);
}

lr_video_t *lr_d3d11_create(void)
{
	static const lr_video_ops_t ops = { destroy, swap, context_reset, context_destroy, NULL, frame_begin, lock, unlock, hold };
	/* Alive until retro_deinit, as the frontend keeps the pointer */
	static const struct retro_hw_render_context_negotiation_interface_d3d11 negotiation =
	{
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11,
		RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11_VERSION,
		RETRO_HW_RENDER_INTERFACE_D3D11_VERSION_2
	};
	struct retro_hw_render_context_negotiation_interface probe;
	lr_video_t *v = (lr_video_t *)lr_video_alloc(sizeof(lr_d3d11_t), &ops, RETRO_HW_CONTEXT_D3D11, 11, 0, true);

	if (!v)
		return NULL;
	v->name = "DirectX 11";
	v->gpuCore = GPUCORE_DIRECTX11;
	SELF->boundSlot = -1;
	SELF->frameSlot = -1;
	SELF->heldSlot = -1;
	/* A frontend that doesn't know the type answers 0, and hands out version 1. */
	probe.interface_type = RETRO_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_D3D11;
	probe.interface_version = 0;
	if (lr_environ(RETRO_ENVIRONMENT_GET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE_SUPPORT, &probe) && probe.interface_version >= 1)
		lr_environ(RETRO_ENVIRONMENT_SET_HW_RENDER_CONTEXT_NEGOTIATION_INTERFACE, (void *)&negotiation);
	g_Config.iGPUBackend = GPU_BACKEND_DIRECT3D11;
	return v;
}
