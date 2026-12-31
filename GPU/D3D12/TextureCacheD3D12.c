/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "GPU/D3D12/GPU_D3D12.h"
#include "GPU/GPUState.h"

/* DXGI_FORMAT */
enum
{
	FMT_RGBA8 = 28,
	FMT_R8 = 61,
	FMT_B5G6R5 = 85,
	FMT_B5G5R5A1 = 86,
	FMT_B4G4R4A4 = 115,
	/* D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(2, 1, 0, 3) */
	MAPPING_BGRA = 2 | (1 << 3) | (0 << 6) | (3 << 9) | (1 << 12)
};

static DataFormat from_dxgi(unsigned fmt)
{
	switch (fmt)
	{
	case FMT_B4G4R4A4:
		return DATA_FORMAT_A4R4G4B4_UNORM_PACK16;
	case FMT_B5G5R5A1:
		return DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
	case FMT_B5G6R5:
		return DATA_FORMAT_R5G6B5_UNORM_PACK16;
	case FMT_R8:
		return DATA_FORMAT_R8_UNORM;
	default:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	}
}

static unsigned to_dxgi(DataFormat fmt)
{
	switch (fmt)
	{
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
		return 71;
	case DATA_FORMAT_BC2_UNORM_BLOCK:
		return 74;
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		return 77;
	case DATA_FORMAT_BC4_UNORM_BLOCK:
		return 80;
	case DATA_FORMAT_BC5_UNORM_BLOCK:
		return 83;
	case DATA_FORMAT_BC7_UNORM_BLOCK:
		return 98;
	default:
		return FMT_RGBA8;
	}
}

static unsigned dest_format(GETextureFormat format, GEPaletteFormat clutFormat)
{
	if (!gstate_c_use(GPU_USE_16BIT_FORMATS))
		return FMT_RGBA8;
	switch (format)
	{
	case GE_TFMT_CLUT4:
	case GE_TFMT_CLUT8:
	case GE_TFMT_CLUT16:
	case GE_TFMT_CLUT32:
		switch (clutFormat)
		{
		case GE_CMODE_16BIT_ABGR4444:
			return FMT_B4G4R4A4;
		case GE_CMODE_16BIT_ABGR5551:
			return FMT_B5G5R5A1;
		case GE_CMODE_16BIT_BGR5650:
			return FMT_B5G6R5;
		default:
			return FMT_RGBA8;
		}
	case GE_TFMT_4444:
		return FMT_B4G4R4A4;
	case GE_TFMT_5551:
		return FMT_B5G5R5A1;
	case GE_TFMT_5650:
		return FMT_B5G6R5;
	default:
		return FMT_RGBA8;
	}
}

static void destroy(texture_cache_t *tc)
{
	texture_cache_clear(tc, true);
	key_map_free(&((d3d12_textures_t *)tc)->samplers);
	texture_cache_free(tc);
}

static void device_lost(texture_cache_t *tc)
{
	d3d12_textures_t *t = (d3d12_textures_t *)tc;

	key_map_clear(&t->samplers);
	t->texture = NULL;
	t->sampler = 0;
	t->device = NULL;
}

static void device_restore(texture_cache_t *tc)
{
	((d3d12_textures_t *)tc)->device = (pd3d12_t *)draw_native(tc->draw, DRAW_NATIVE_DEVICE_EX);
}

static void release(texture_cache_t *tc, TexCacheEntry *entry, bool reuse)
{
	d3d12_textures_t *t = (d3d12_textures_t *)tc;
	pd3d12_texture_t *texture = (pd3d12_texture_t *)entry->texture;

	if (!texture)
		return;
	if (t->texture == texture)
		t->texture = NULL;
	/* (bound again from here before the next draw that samples) */
	gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
	if (t->drawEngine)
		d3d12_draw_engine_dirty(t->drawEngine);
	if (t->device)
		pd3d12_texture_release(t->device, texture);
	entry->texture = NULL;
}

static void unbind(texture_cache_t *tc)
{
	d3d12_textures_t *t = (d3d12_textures_t *)tc;

	t->texture = NULL;
	t->sampler = 0;
}

static void bind(texture_cache_t *tc, TexCacheEntry *entry)
{
	d3d12_textures_t *t = (d3d12_textures_t *)tc;

	if (!entry)
	{
		unbind(tc);
		return;
	}
	d3d12_draw_engine_set_depal(t->drawEngine, NULL, false);
	t->texture = (pd3d12_texture_t *)entry->texture;
}

static void bound_framebuffer(texture_cache_t *tc)
{
	((d3d12_textures_t *)tc)->texture = (pd3d12_texture_t *)draw_native(tc->draw, DRAW_NATIVE_BOUND_TEXTURE0_IMAGEVIEW);
}

static void bind_clut(texture_cache_t *tc, DrawTexture *texture, bool smooth)
{
	d3d12_draw_engine_set_depal(((d3d12_textures_t *)tc)->drawEngine, (pd3d12_texture_t *)draw_native_of(tc->draw, DRAW_NATIVE_TEXTURE_VIEW, texture), smooth);
}

static void *native_view(texture_cache_t *tc, const TexCacheEntry *entry)
{
	return entry->texture;
}

static void apply_sampler(texture_cache_t *tc, const SamplerCacheKey *key)
{
	d3d12_textures_t *t = (d3d12_textures_t *)tc;
	pd3d12_sampler_desc_t samp;

	void **found = key_map_find(&t->samplers, key);
	if (found)
	{
		t->sampler = (unsigned)(uintptr_t)*found;
		return;
	}
	/* As GPU/Vulkan/TextureCacheVulkan.cpp's SamplerCache makes them. */
	memset(&samp, 0, sizeof(samp));
	if (key->flags & SAMPLER_ANISO)
	{
		samp.filter = 0x55; /* D3D12_FILTER_ANISOTROPIC */
		samp.aniso = (uint8_t)(1 << key->anisoLevel);
	}
	else
		samp.filter = (uint8_t)(((key->flags & SAMPLER_MIN_LINEAR) ? 0x10 : 0) | ((key->flags & SAMPLER_MAG_LINEAR) ? 0x4 : 0) | ((key->flags & SAMPLER_MIP_LINEAR) ? 0x1 : 0));
	/* D3D12_TEXTURE_ADDRESS_MODE: wrap 1, clamp 3. */
	samp.address[0] = (key->flags & SAMPLER_CLAMP_S) ? 3 : 1;
	samp.address[1] = (key->flags & SAMPLER_CLAMP_T) ? 3 : 1;
	samp.address[2] = (key->flags & SAMPLER_3D) ? 3 : samp.address[0];
	samp.max_lod = key->maxLevel == 9 * 256 ? 1000.0f : (float)(int32_t)key->maxLevel * (1.0f / 256.0f);
	samp.min_lod = (float)(int32_t)key->minLevel * (1.0f / 256.0f);
	samp.lod_bias = (float)(int32_t)key->lodBias * (1.0f / 256.0f);
	t->sampler = pd3d12_sampler(t->device, &samp);
	key_map_add(&t->samplers, key, (void *)(uintptr_t)t->sampler);
}

static void build(texture_cache_t *tc, TexCacheEntry *entry)
{
	d3d12_textures_t *t = (d3d12_textures_t *)tc;
	BuildTexturePlan plan;
	pd3d12_texture_desc_t desc;
	pd3d12_texture_t *texture;
	DataFormat texFmt;
	unsigned dstFmt;
	bool compressed;
	int tw, th, levels, i;

	memset(&plan, 0, sizeof(plan));
	if (!texture_cache_prepare_build(tc, &plan, entry))
		return;

	dstFmt = dest_format((GETextureFormat)entry->format, gstate_clut_palette_format());
	if (plan.doReplace)
		dstFmt = to_dxgi(texture_replaced_format(plan.replaced));
	else if (plan.scaleFactor > 1)
		dstFmt = FMT_RGBA8;
	else if (plan.decodeToClut8)
		dstFmt = FMT_R8;

	texture_plan_level_size(&plan, 0, &tw, &th);
	tw = MIN(tw, 16384);
	th = MIN(th, 16384);
	compressed = plan.doReplace && replaced_block_size(plan.replaced->format) != 0;
	if (compressed)
	{
		tw = (tw + 3) & ~3;
		th = (th + 3) & ~3;
	}
	levels = plan.depth == 1 ? MIN(plan.levelsToCreate, plan.levelsToLoad) : 1;

	memset(&desc, 0, sizeof(desc));
	desc.width = tw;
	desc.height = th;
	desc.depth = plan.depth;
	desc.mips = levels;
	desc.format = dstFmt;
	/* The resource of a texture the cache dropped does for the next of the same shape: a palette
	 * or texture that changes every frame makes none. */
	desc.flags = plan.depth > 1 ? PD3D12_TEX_3D : PD3D12_TEX_RECYCLE;
	/* The PSP's 16-bit texels have red in the low bits and Direct3D's blue: read swapped. */
	if (dstFmt == FMT_B4G4R4A4 || dstFmt == FMT_B5G5R5A1 || dstFmt == FMT_B5G6R5)
		desc.mapping = MAPPING_BGRA;
	texture = pd3d12_texture_create(t->device, &desc);
	if (!texture)
	{
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": no %dx%d texture", tw, th);
		return;
	}

	/* Decoded straight into the command list's upload memory. */
	texFmt = from_dxgi(dstFmt);
	if (plan.depth == 1)
	{
		for (i = 0; i < levels; i++)
		{
			unsigned rowPitch = 0;
			u8 *data;
			int mipWidth, mipHeight;

			texture_plan_level_size(&plan, i, &mipWidth, &mipHeight);
			if (compressed)
			{
				mipWidth = (mipWidth + 3) & ~3;
				mipHeight = (mipHeight + 3) & ~3;
			}
			data = (u8 *)pd3d12_texture_write(t->device, texture, i, 0, 0, 0, mipWidth, mipHeight, 1, &rowPitch, NULL);
			if (!data)
				break;
			texture_cache_load_level(tc, entry, data, rowPitch, &plan, i == 0 ? plan.baseLevelSrc : i, texFmt, 0);
		}
	}
	else
	{
		unsigned rowPitch = 0, slicePitch = 0;
		u8 *data = (u8 *)pd3d12_texture_write(t->device, texture, 0, 0, 0, 0, tw, th, plan.depth, &rowPitch, &slicePitch);

		for (i = 0; data && i < plan.depth; i++)
			texture_cache_load_level(tc, entry, data + (size_t)slicePitch * i, rowPitch, &plan, i, texFmt, 0);
	}

	entry->texture = texture;
	if (plan.depth > 1)
		entry->status |= TEX_STATUS_IS_3D;
	if (levels == 1)
		entry->status |= TEX_STATUS_NO_MIPS;
	else
		entry->status &= ~TEX_STATUS_NO_MIPS;
	if (plan.doReplace)
		tex_entry_set_solid(entry, plan.replaced->solid);
}

static const texture_cache_ops_t ops = {
	destroy, bind, unbind, build, release, apply_sampler, bind_clut, native_view,
	bound_framebuffer, NULL, NULL, NULL, device_lost, device_restore
};

void d3d12_textures_init(d3d12_textures_t *t, DrawContext *draw, draw2d_t *draw2D)
{
	t->base.ops = &ops;
	texture_cache_init(&t->base, draw, draw2D);
	key_map_init(&t->samplers, sizeof(SamplerCacheKey));
	device_restore(&t->base);
}
