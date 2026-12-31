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

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "GPU/Directx9/GPU_DX9.h"

#include "Common/Data/Convert/ColorConv.h"
#include "Common/GPU/D3D9/D3D9StateCache.h"
#include "Common/LogC.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"

#define D3D9_INVALID_TEX ((IDirect3DBaseTexture9 *)(intptr_t) - 1)

/* PSP texture data is decoded into CPU memory, then converted to the native D3D9 layout on upload. */

static DataFormat from_d3d(D3DFORMAT fmt)
{
	switch (fmt)
	{
	case D3DFMT_A4R4G4B4:
		return DATA_FORMAT_B4G4R4A4_UNORM_PACK16;
	case D3DFMT_A1R5G5B5:
		return DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
	case D3DFMT_R5G6B5:
		return DATA_FORMAT_R5G6B5_UNORM_PACK16;
	case D3DFMT_A8:
		return DATA_FORMAT_R8_UNORM;
	case D3DFMT_DXT1:
		return DATA_FORMAT_BC1_RGBA_UNORM_BLOCK;
	case D3DFMT_DXT3:
		return DATA_FORMAT_BC2_UNORM_BLOCK;
	case D3DFMT_DXT5:
		return DATA_FORMAT_BC3_UNORM_BLOCK;
	default:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	}
}

static D3DFORMAT to_d3d(DataFormat fmt)
{
	switch (fmt)
	{
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
		return D3DFMT_DXT1;
	case DATA_FORMAT_BC2_UNORM_BLOCK:
		return D3DFMT_DXT3;
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		return D3DFMT_DXT5;
	default:
		return D3DFMT_A8R8G8B8;
	}
}

static D3DFORMAT dest_format(GETextureFormat format, GEPaletteFormat clutFormat)
{
	switch (format)
	{
	case GE_TFMT_CLUT4:
	case GE_TFMT_CLUT8:
	case GE_TFMT_CLUT16:
	case GE_TFMT_CLUT32:
		switch (clutFormat)
		{
		case GE_CMODE_16BIT_ABGR4444:
			return D3DFMT_A4R4G4B4;
		case GE_CMODE_16BIT_ABGR5551:
			return D3DFMT_A1R5G5B5;
		case GE_CMODE_16BIT_BGR5650:
			return D3DFMT_R5G6B5;
		default:
			return D3DFMT_A8R8G8B8;
		}
	case GE_TFMT_4444:
		return D3DFMT_A4R4G4B4;
	case GE_TFMT_5551:
		return D3DFMT_A1R5G5B5;
	case GE_TFMT_5650:
		return D3DFMT_R5G6B5;
	default:
		return D3DFMT_A8R8G8B8;
	}
}

static void take_device(d3d9_textures_t *t)
{
	D3DCAPS9 caps;

	memset(&caps, 0, sizeof(caps));
	t->device = (IDirect3DDevice9 *)draw_native(t->base.draw, DRAW_NATIVE_DEVICE);
	t->lastBound = D3D9_INVALID_TEX;
	if (FAILED(IDirect3DDevice9_GetDeviceCaps(t->device, &caps)))
	{
		WARN_LOG(LOG_G3D, "Failed to get the device caps!");
		caps.MaxAnisotropy = 16;
	}
	t->maxAnisotropy = (int)caps.MaxAnisotropy;
}

static void destroy(texture_cache_t *tc)
{
	texture_cache_clear(tc, true);
	free(((d3d9_textures_t *)tc)->upload);
	texture_cache_free(tc);
}

static void device_lost(texture_cache_t *tc)
{
	((d3d9_textures_t *)tc)->device = NULL;
}

static void device_restore(texture_cache_t *tc)
{
	take_device((d3d9_textures_t *)tc);
}

static void release(texture_cache_t *tc, TexCacheEntry *entry, bool reuse)
{
	if (entry->texture)
		IDirect3DBaseTexture9_Release((IDirect3DBaseTexture9 *)entry->texture);
	entry->texture = NULL;
}

void d3d9_textures_forget_last(d3d9_textures_t *t)
{
	t->lastBound = D3D9_INVALID_TEX;
}

static void forget_last(texture_cache_t *tc)
{
	d3d9_textures_forget_last((d3d9_textures_t *)tc);
}

static void apply_sampler(texture_cache_t *tc, const SamplerCacheKey *key)
{
	d3d9_textures_t *t = (d3d9_textures_t *)tc;
	const D3DTEXTUREFILTERTYPE linear = (key->flags & SAMPLER_ANISO) ? D3DTEXF_ANISOTROPIC : D3DTEXF_LINEAR;
	const bool clamp = tc->draw->caps.repeatNeedsPowerOfTwo && gstate_c.textureIsFramebuffer && gstate_c.needShaderTexClamp; /* the shader repeats it */
	const int aniso = MIN(t->maxAnisotropy, 1 << key->anisoLevel);

	IDirect3DDevice9_SetSamplerState(t->device, 0, D3DSAMP_MAXANISOTROPY, MAX(1, aniso));
	dxstate_sampler(D3DSAMP_MINFILTER, (key->flags & SAMPLER_MIN_LINEAR) ? linear : D3DTEXF_POINT);
	dxstate_sampler(D3DSAMP_MIPFILTER, (key->flags & SAMPLER_MIP_LINEAR) ? D3DTEXF_LINEAR : D3DTEXF_POINT);
	dxstate_sampler(D3DSAMP_MAGFILTER, (key->flags & SAMPLER_MAG_LINEAR) ? D3DTEXF_LINEAR : D3DTEXF_POINT);

	/* DX9 mip levels are .. odd. The "max level" sets the LARGEST mip to use.
	 * We can enforce only the top mip level by setting a massive negative lod bias. */
	if (key->flags & SAMPLER_MIP_ENABLE)
	{
		dxstate_mip_bias((float)key->lodBias / 256.0f);
		dxstate_sampler(D3DSAMP_MAXMIPLEVEL, key->minLevel / 256);
	}
	else
	{
		dxstate_sampler(D3DSAMP_MAXMIPLEVEL, 0);
		dxstate_mip_bias(-100.0f);
	}

	dxstate_sampler(D3DSAMP_ADDRESSU, (key->flags & SAMPLER_CLAMP_S) || clamp ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP);
	dxstate_sampler(D3DSAMP_ADDRESSV, (key->flags & SAMPLER_CLAMP_T) || clamp ? D3DTADDRESS_CLAMP : D3DTADDRESS_WRAP);
}

static void start_frame(texture_cache_t *tc)
{
	d3d9_textures_t *t = (d3d9_textures_t *)tc;
	/* Just take the opportunity to set the global aniso level here, once per frame. */
	if (gstate_c_use(GPU_USE_ANISOTROPY))
		IDirect3DDevice9_SetSamplerState(t->device, 0, D3DSAMP_MAXANISOTROPY, MIN(t->maxAnisotropy, 1 << g_Config.iAnisotropyLevel));
}

static void bind(texture_cache_t *tc, TexCacheEntry *entry)
{
	d3d9_textures_t *t = (d3d9_textures_t *)tc;
	IDirect3DBaseTexture9 *texture = entry ? (IDirect3DBaseTexture9 *)entry->texture : NULL;

	if (entry && texture == t->lastBound)
		return;
	IDirect3DDevice9_SetTexture(t->device, 0, texture);
	t->lastBound = texture;
}

static void unbind(texture_cache_t *tc)
{
	IDirect3DDevice9_SetTexture(((d3d9_textures_t *)tc)->device, 0, NULL);
	forget_last(tc);
}

static void bind_clut(texture_cache_t *tc, DrawTexture *texture, bool smooth)
{
	IDirect3DDevice9 *device = ((d3d9_textures_t *)tc)->device;
	const DWORD filter = smooth ? D3DTEXF_LINEAR : D3DTEXF_POINT;

	IDirect3DDevice9_SetTexture(device, 1, (IDirect3DBaseTexture9 *)draw_native_of(tc->draw, DRAW_NATIVE_TEXTURE_VIEW, texture));
	IDirect3DDevice9_SetSamplerState(device, 1, D3DSAMP_MINFILTER, filter);
	IDirect3DDevice9_SetSamplerState(device, 1, D3DSAMP_MAGFILTER, filter);
	IDirect3DDevice9_SetSamplerState(device, 1, D3DSAMP_MIPFILTER, D3DTEXF_NONE);
}

static void *native_view(texture_cache_t *tc, const TexCacheEntry *entry)
{
	return entry->texture;
}

static void swap_4444(u16 *out, const u16 *src, int count)
{
	int i;

	for (i = 0; i < count; i++)
		out[i] = (u16)((src[i] & 0xF0F0) | ((src[i] & 0xF) << 8) | ((src[i] >> 8) & 0xF));
}

static void swap_5551(u16 *out, const u16 *src, int count)
{
	int i;

	for (i = 0; i < count; i++)
		out[i] = (u16)((src[i] & 0x83E0) | ((src[i] & 0x1F) << 10) | ((src[i] >> 10) & 0x1F));
}

static void swap_565(u16 *out, const u16 *src, int count)
{
	int i;

	for (i = 0; i < count; i++)
		out[i] = (u16)((src[i] & 0x7E0) | ((src[i] & 0x1F) << 11) | ((src[i] >> 11) & 0x1F));
}

static void upload_level(d3d9_textures_t *t, TexCacheEntry *entry, u8 *dest, int pitch, const BuildTexturePlan *plan, int level, D3DFORMAT format)
{
	const bool compressed = format == D3DFMT_DXT1 || format == D3DFMT_DXT3 || format == D3DFMT_DXT5;
	const int source = level == 0 ? plan->baseLevelSrc : level;
	const DataFormat texFmt = from_d3d(format);
	size_t size;
	int width, height, y;

	/* These are as they come, so they go right into the texture. */
	if (compressed || format == D3DFMT_A8)
	{
		texture_cache_load_level(&t->base, entry, dest, pitch, plan, source, texFmt, 0);
		return;
	}
	texture_plan_level_size(plan, plan->depth > 1 ? 0 : level, &width, &height);
	size = (size_t)pitch * height;
	if (size > t->uploadSize)
	{
		free(t->upload);
		t->upload = (u8 *)malloc(size);
		t->uploadSize = t->upload ? size : 0;
	}
	if (!t->upload)
		return;
	texture_cache_load_level(&t->base, entry, t->upload, pitch, plan, source, texFmt, 0);
	for (y = 0; y < height; y++)
	{
		const u8 *src = t->upload + (size_t)y * pitch;
		u8 *out = dest + (size_t)y * pitch;

		if (format == D3DFMT_A8R8G8B8)
			ConvertRGBA8888ToBGRA8888((u32 *)out, (const u32 *)src, width);
		else if (format == D3DFMT_A4R4G4B4)
			swap_4444((u16 *)out, (const u16 *)src, width);
		else if (format == D3DFMT_A1R5G5B5)
			swap_5551((u16 *)out, (const u16 *)src, width);
		else
			swap_565((u16 *)out, (const u16 *)src, width);
	}
}

static bool build_2d(d3d9_textures_t *t, TexCacheEntry *entry, const BuildTexturePlan *plan, D3DFORMAT format, int levels)
{
	IDirect3DTexture9 *texture = NULL;
	int width, height, i;

	texture_plan_level_size(plan, 0, &width, &height);
	if (FAILED(IDirect3DDevice9_CreateTexture(t->device, width, height, levels, D3DUSAGE_DYNAMIC, format, D3DPOOL_DEFAULT, &texture, NULL)) || !texture)
	{
		INFO_LOG(LOG_G3D, "Failed to create D3D texture: %dx%d", width, height);
		return false;
	}
	entry->texture = texture;
	for (i = 0; i < levels; i++)
	{
		D3DLOCKED_RECT rect;
		/* Can only discard the top level */
		if (FAILED(IDirect3DTexture9_LockRect(texture, i, &rect, NULL, i == 0 ? D3DLOCK_DISCARD : 0)))
		{
			ERROR_LOG(LOG_G3D, "Failed to lock D3D 2D texture at level %d: %dx%d", i, plan->w, plan->h);
			return false;
		}
		upload_level(t, entry, (u8 *)rect.pBits, rect.Pitch, plan, i, format);
		IDirect3DTexture9_UnlockRect(texture, i);
	}
	return true;
}

static bool build_3d(d3d9_textures_t *t, TexCacheEntry *entry, const BuildTexturePlan *plan, D3DFORMAT format)
{
	IDirect3DVolumeTexture9 *texture = NULL;
	D3DLOCKED_BOX box;
	int width, height, i;

	texture_plan_level_size(plan, 0, &width, &height);
	if (FAILED(IDirect3DDevice9_CreateVolumeTexture(t->device, width, height, plan->depth, 1, D3DUSAGE_DYNAMIC, format, D3DPOOL_DEFAULT, &texture, NULL)) || !texture)
	{
		INFO_LOG(LOG_G3D, "Failed to create D3D texture: %dx%dx%d", width, height, plan->depth);
		return false;
	}
	entry->texture = texture;
	if (FAILED(IDirect3DVolumeTexture9_LockBox(texture, 0, &box, NULL, D3DLOCK_DISCARD)))
	{
		ERROR_LOG(LOG_G3D, "Failed to lock D3D 3D texture: %dx%dx%d", plan->w, plan->h, plan->depth);
		return false;
	}
	for (i = 0; i < plan->depth; i++)
		upload_level(t, entry, (u8 *)box.pBits + (size_t)box.SlicePitch * i, box.RowPitch, plan, i, format);
	IDirect3DVolumeTexture9_UnlockBox(texture, 0);
	return true;
}

static void build(texture_cache_t *tc, TexCacheEntry *entry)
{
	d3d9_textures_t *t = (d3d9_textures_t *)tc;
	BuildTexturePlan plan;
	D3DFORMAT format;
	/* We don't yet have mip generation, so clamp the number of levels to the ones we can load directly. */
	int levels = 1;

	memset(&plan, 0, sizeof(plan));
	if (!texture_cache_prepare_build(tc, &plan, entry))
		return;

	format = dest_format((GETextureFormat)entry->format, gstate_clut_palette_format());
	if (plan.doReplace)
		format = to_d3d(texture_replaced_format(plan.replaced));
	else if (plan.scaleFactor > 1)
		format = D3DFMT_A8R8G8B8;
	else if (plan.decodeToClut8)
		format = D3DFMT_A8;

	if (plan.depth == 1)
	{
		levels = MIN(plan.levelsToCreate, plan.levelsToLoad);
		if (!build_2d(t, entry, &plan, format, levels))
			return;
	}
	else
	{
		if (!build_3d(t, entry, &plan, format))
			return;
		/* Signal that we support depth textures so use it as one. */
		entry->status |= TEX_STATUS_IS_3D;
	}

	if (levels == 1)
		entry->status |= TEX_STATUS_NO_MIPS;
	else
		entry->status &= ~TEX_STATUS_NO_MIPS;
	if (plan.doReplace)
		tex_entry_set_solid(entry, plan.replaced->solid);
}

static const texture_cache_ops_t ops = {
	destroy, bind, unbind, build, release, apply_sampler, bind_clut, native_view,
	NULL, forget_last, start_frame, NULL, device_lost, device_restore
};

void d3d9_textures_init(d3d9_textures_t *t, DrawContext *draw, draw2d_t *draw2D)
{
	t->base.ops = &ops;
	texture_cache_init(&t->base, draw, draw2D);
	take_device(t);
}
