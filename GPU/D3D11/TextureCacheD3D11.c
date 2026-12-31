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

#include <float.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "GPU/D3D11/GPU_D3D11.h"

#include "Common/MemoryUtil.h"
#include "GPU/GPUState.h"

#define D3D11_INVALID_TEX ((ID3D11ShaderResourceView *)(intptr_t) - 1)

enum
{
	SCRATCH_RETAIN = 16 * 1024 * 1024,
	/* The PSP only supports 8 mip levels, but the texture replacer has more. D3D11 caps textures at 16384 pixels anyway. */
	MAX_LEVELS = 16
};

/* NOTE: In the D3D backends, we flip R and B in the shaders, so while these look wrong, they're OK. */

static DataFormat from_dxgi(DXGI_FORMAT fmt)
{
	switch (fmt)
	{
	case DXGI_FORMAT_B4G4R4A4_UNORM:
		return DATA_FORMAT_A4R4G4B4_UNORM_PACK16;
	case DXGI_FORMAT_B5G5R5A1_UNORM:
		return DATA_FORMAT_A1R5G5B5_UNORM_PACK16;
	case DXGI_FORMAT_B5G6R5_UNORM:
		return DATA_FORMAT_R5G6B5_UNORM_PACK16;
	case DXGI_FORMAT_R8_UNORM:
		return DATA_FORMAT_R8_UNORM;
	default:
		return DATA_FORMAT_R8G8B8A8_UNORM;
	}
}

static DXGI_FORMAT to_dxgi(DataFormat fmt)
{
	switch (fmt)
	{
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
		return DXGI_FORMAT_BC1_UNORM;
	case DATA_FORMAT_BC2_UNORM_BLOCK:
		return DXGI_FORMAT_BC2_UNORM;
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		return DXGI_FORMAT_BC3_UNORM;
	case DATA_FORMAT_BC4_UNORM_BLOCK:
		return DXGI_FORMAT_BC4_UNORM;
	case DATA_FORMAT_BC5_UNORM_BLOCK:
		return DXGI_FORMAT_BC5_UNORM;
	case DATA_FORMAT_BC7_UNORM_BLOCK:
		return DXGI_FORMAT_BC7_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM:
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	default:
		return DXGI_FORMAT_UNKNOWN;
	}
}

static DXGI_FORMAT clut_format(GEPaletteFormat format)
{
	switch (format)
	{
	case GE_CMODE_16BIT_ABGR4444:
		return DXGI_FORMAT_B4G4R4A4_UNORM;
	case GE_CMODE_16BIT_ABGR5551:
		return DXGI_FORMAT_B5G5R5A1_UNORM;
	case GE_CMODE_16BIT_BGR5650:
		return DXGI_FORMAT_B5G6R5_UNORM;
	default:
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	}
}

static DXGI_FORMAT dest_format(GETextureFormat format, GEPaletteFormat clutFormat)
{
	if (!gstate_c_use(GPU_USE_16BIT_FORMATS))
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	switch (format)
	{
	case GE_TFMT_CLUT4:
	case GE_TFMT_CLUT8:
	case GE_TFMT_CLUT16:
	case GE_TFMT_CLUT32:
		return clut_format(clutFormat);
	case GE_TFMT_4444:
		return DXGI_FORMAT_B4G4R4A4_UNORM;
	case GE_TFMT_5551:
		return DXGI_FORMAT_B5G5R5A1_UNORM;
	case GE_TFMT_5650:
		return DXGI_FORMAT_B5G6R5_UNORM;
	default:
		return DXGI_FORMAT_R8G8B8A8_UNORM;
	}
}

static void init_device_objects(d3d11_textures_t *t)
{
	D3D11_SAMPLER_DESC desc;
	int i;
	/* The restored context can be a new device, so don't keep the old pointers. */
	t->device = (ID3D11Device *)draw_native(t->base.draw, DRAW_NATIVE_DEVICE);
	t->context = (ID3D11DeviceContext *)draw_native(t->base.draw, DRAW_NATIVE_CONTEXT);
	t->lastBound = D3D11_INVALID_TEX;

	memset(&desc, 0, sizeof(desc));
	desc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
	desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
	for (i = 0; i < 4; i++)
		desc.BorderColor[i] = 1.0f;
	desc.MinLOD = -FLT_MAX;
	desc.MaxLOD = FLT_MAX;
	desc.MaxAnisotropy = 1;
	desc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	desc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	D3D11_CHECK(ID3D11Device_CreateSamplerState(t->device, &desc, &t->samplerPoint));
	desc.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
	D3D11_CHECK(ID3D11Device_CreateSamplerState(t->device, &desc, &t->samplerLinear));
}

static void destroy_device_objects(d3d11_textures_t *t)
{
	void *sampler;
	u32 i = 0;

	if (t->samplerPoint)
		ID3D11SamplerState_Release(t->samplerPoint);
	if (t->samplerLinear)
		ID3D11SamplerState_Release(t->samplerLinear);
	t->samplerPoint = NULL;
	t->samplerLinear = NULL;
	t->lastBound = D3D11_INVALID_TEX;
	while ((sampler = key_map_next(&t->samplers, &i)))
		ID3D11SamplerState_Release((ID3D11SamplerState *)sampler);
	key_map_clear(&t->samplers);
}

static void destroy(texture_cache_t *tc)
{
	d3d11_textures_t *t = (d3d11_textures_t *)tc;

	texture_cache_clear(tc, true);
	destroy_device_objects(t);
	key_map_free(&t->samplers);
	FreeAlignedMemory(t->scratch);
	texture_cache_free(tc);
}

static void device_lost(texture_cache_t *tc)
{
	d3d11_textures_t *t = (d3d11_textures_t *)tc;

	destroy_device_objects(t);
	t->device = NULL;
	t->context = NULL;
}

static void device_restore(texture_cache_t *tc)
{
	init_device_objects((d3d11_textures_t *)tc);
}

static void release(texture_cache_t *tc, TexCacheEntry *entry, bool reuse)
{
	if (entry->texture)
		ID3D11Resource_Release((ID3D11Resource *)entry->texture);
	if (entry->view)
		ID3D11ShaderResourceView_Release((ID3D11ShaderResourceView *)entry->view);
	entry->texture = NULL;
	entry->view = NULL;
}

static void forget_last(texture_cache_t *tc)
{
	d3d11_textures_t *t;
	static ID3D11ShaderResourceView *const none[4] = { NULL, NULL, NULL, NULL };
	t = (d3d11_textures_t *)tc;
	t->lastBound = D3D11_INVALID_TEX;
	ID3D11DeviceContext_PSSetShaderResources(t->context, 0, 4, none);
}

static void bind(texture_cache_t *tc, TexCacheEntry *entry)
{
	d3d11_textures_t *t = (d3d11_textures_t *)tc;
	ID3D11ShaderResourceView *view = entry ? (ID3D11ShaderResourceView *)entry->view : NULL;

	if (entry && view == t->lastBound)
		return;
	ID3D11DeviceContext_PSSetShaderResources(t->context, 0, 1, &view);
	t->lastBound = view;
}

static ID3D11SamplerState *sampler(d3d11_textures_t *t, const SamplerCacheKey *key)
{
	static const D3D11_FILTER filters[8] = {
		D3D11_FILTER_MIN_MAG_MIP_POINT,
		D3D11_FILTER_MIN_MAG_POINT_MIP_LINEAR,
		D3D11_FILTER_MIN_POINT_MAG_LINEAR_MIP_POINT,
		D3D11_FILTER_MIN_POINT_MAG_MIP_LINEAR,
		D3D11_FILTER_MIN_LINEAR_MAG_MIP_POINT,
		D3D11_FILTER_MIN_LINEAR_MAG_POINT_MIP_LINEAR,
		D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT,
		D3D11_FILTER_MIN_MAG_MIP_LINEAR
	};
	const u8 bothLinear = SAMPLER_ANISO | SAMPLER_MAG_LINEAR | SAMPLER_MIN_LINEAR;
	ID3D11SamplerState *state;
	D3D11_SAMPLER_DESC desc;
	int i;

	void **found = key_map_find(&t->samplers, key);
	state = NULL;
	if (found)
		return (ID3D11SamplerState *)*found;

	memset(&desc, 0, sizeof(desc));
	desc.AddressU = (key->flags & SAMPLER_CLAMP_S) ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
	desc.AddressV = (key->flags & SAMPLER_CLAMP_T) ? D3D11_TEXTURE_ADDRESS_CLAMP : D3D11_TEXTURE_ADDRESS_WRAP;
	desc.AddressW = desc.AddressU; /* Mali benefits from all clamps being the same, and this one is irrelevant. */
	desc.MaxAnisotropy = (key->flags & SAMPLER_ANISO) ? 1 << key->anisoLevel : 1;
	/* Only switch to aniso if linear min and mag are set. */
	if ((key->flags & bothLinear) == bothLinear)
		desc.Filter = D3D11_FILTER_ANISOTROPIC;
	else
		desc.Filter = filters[((key->flags & SAMPLER_MIN_LINEAR) ? 4 : 0) | ((key->flags & SAMPLER_MAG_LINEAR) ? 2 : 0) | ((key->flags & SAMPLER_MIP_LINEAR) ? 1 : 0)];
	/* Can't set MaxLOD on Feature Level <= 9_3. */
	if (ID3D11Device_GetFeatureLevel(t->device) <= D3D_FEATURE_LEVEL_9_3)
	{
		desc.MaxLOD = FLT_MAX;
		desc.MinLOD = -FLT_MAX;
	}
	else
	{
		desc.MaxLOD = key->maxLevel / 256.0f;
		desc.MinLOD = key->minLevel / 256.0f;
		desc.MipLODBias = key->lodBias / 256.0f;
	}
	desc.ComparisonFunc = D3D11_COMPARISON_NEVER;
	for (i = 0; i < 4; i++)
		desc.BorderColor[i] = 1.0f;

	D3D11_CHECK(ID3D11Device_CreateSamplerState(t->device, &desc, &state));
	key_map_add(&t->samplers, key, state);
	return state;
}

static void apply_sampler(texture_cache_t *tc, const SamplerCacheKey *key)
{
	d3d11_textures_t *t = (d3d11_textures_t *)tc;
	ID3D11SamplerState *state = sampler(t, key);

	ID3D11DeviceContext_PSSetSamplers(t->context, 0, 1, &state);
}

static void bind_clut(texture_cache_t *tc, DrawTexture *texture, bool smooth)
{
	d3d11_textures_t *t = (d3d11_textures_t *)tc;
	ID3D11ShaderResourceView *view = (ID3D11ShaderResourceView *)draw_native_of(tc->draw, DRAW_NATIVE_TEXTURE_VIEW, texture);

	ID3D11DeviceContext_PSSetShaderResources(t->context, TEX_SLOT_CLUT, 1, &view);
	ID3D11DeviceContext_PSSetSamplers(t->context, 3, 1, smooth ? &t->samplerLinear : &t->samplerPoint);
}

static void *native_view(texture_cache_t *tc, const TexCacheEntry *entry)
{
	return entry->view;
}

/* Where a level is in the scratch, and its row pitch. Returns its size. */
static size_t level_layout(const BuildTexturePlan *plan, DXGI_FORMAT format, int level, D3D11_SUBRESOURCE_DATA *data)
{
	int width, height, stride, blockSize = 0;
	texture_plan_level_size(plan, level, &width, &height);
	if (plan->doReplace)
	{
		const DataFormat replaced = texture_replaced_format(plan->replaced);

		if (DataFormatIsBlockCompressed(replaced, &blockSize))
		{
			data->SysMemPitch = ((width + 3) & ~3) * blockSize / 4; /* Number of blocks * 4 * Size of a block / 4 */
			return plan->replaced->levels[level].full_size;
		}
		stride = width * (int)DataFormatSizeInBytes(replaced);
	}
	else
		stride = width * (plan->scaleFactor > 1 || format == DXGI_FORMAT_R8G8B8A8_UNORM ? 4 : 2);
	stride = MAX(stride, 16);
	data->SysMemPitch = stride;
	return (size_t)stride * height;
}

static bool reserve_scratch(d3d11_textures_t *t, size_t size)
{
	if (size > t->scratchSize)
	{
		FreeAlignedMemory(t->scratch);
		t->scratch = (u8 *)AllocateAlignedMemory(size, 16);
		t->scratchSize = t->scratch ? size : 0;
	}
	return t->scratch != NULL;
}

static ID3D11Resource *create_texture(d3d11_textures_t *t, const BuildTexturePlan *plan, DXGI_FORMAT format, int width, int height, int levels, const D3D11_SUBRESOURCE_DATA *data)
{
	if (plan->depth == 1)
	{
		ID3D11Texture2D *texture = NULL;
		D3D11_TEXTURE2D_DESC desc;

		memset(&desc, 0, sizeof(desc));
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.ArraySize = 1;
		desc.SampleDesc.Count = 1;
		desc.Width = width;
		desc.Height = height;
		desc.Format = format;
		desc.MipLevels = levels;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_CHECK(ID3D11Device_CreateTexture2D(t->device, &desc, data, &texture));
		return (ID3D11Resource *)texture;
	}
	else
	{
		ID3D11Texture3D *texture = NULL;
		D3D11_TEXTURE3D_DESC desc;

		memset(&desc, 0, sizeof(desc));
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.Width = width;
		desc.Height = height;
		desc.Depth = plan->depth;
		desc.Format = format;
		desc.MipLevels = 1;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		D3D11_CHECK(ID3D11Device_CreateTexture3D(t->device, &desc, data, &texture));
		return (ID3D11Resource *)texture;
	}
}

static void build(texture_cache_t *tc, TexCacheEntry *entry)
{
	d3d11_textures_t *t = (d3d11_textures_t *)tc;
	D3D11_SUBRESOURCE_DATA data[MAX_LEVELS];
	size_t offsets[MAX_LEVELS];
	size_t size = 0;
	BuildTexturePlan plan;
	DXGI_FORMAT format;
	DataFormat texFmt;
	ID3D11Resource *texture;
	ID3D11ShaderResourceView *view = NULL;
	int width, height, levels, i;

	memset(&plan, 0, sizeof(plan));
	if (!texture_cache_prepare_build(tc, &plan, entry))
		return;

	format = dest_format((GETextureFormat)entry->format, gstate_clut_palette_format());
	if (plan.doReplace)
		format = to_dxgi(texture_replaced_format(plan.replaced));
	else if (plan.scaleFactor > 1)
		format = DXGI_FORMAT_R8G8B8A8_UNORM;
	else if (plan.decodeToClut8)
		format = DXGI_FORMAT_R8_UNORM;
	texFmt = from_dxgi(format);

	/* We don't yet have mip generation, so clamp the number of levels to the ones we can load directly. */
	levels = plan.depth == 1 ? MIN(plan.levelsToCreate, plan.levelsToLoad) : 1;
	levels = MIN(levels, MAX_LEVELS);

	/* Each level's row pitch and size, then one piece of scratch for them all: an allocation per
	 * level was a page-faulting mapping each for the larger ones. */
	memset(data, 0, sizeof(data));
	for (i = 0; i < levels; i++)
	{
		size_t bytes = level_layout(&plan, format, i, &data[i]);

		offsets[i] = size;
		if (plan.depth > 1)
		{
			/* The slices are one after another. */
			texture_plan_level_size(&plan, 0, &width, &height);
			data[0].SysMemSlicePitch = data[0].SysMemPitch * height;
			bytes = (size_t)data[0].SysMemSlicePitch * plan.depth;
		}
		size += (bytes + 15) & ~(size_t)15;
	}
	if (!reserve_scratch(t, size))
	{
		ERROR_LOG(LOG_G3D, "Ran out of RAM trying to allocate a temporary texture upload buffer (%d bytes)", (int)size);
		return;
	}

	for (i = 0; i < levels; i++)
	{
		data[i].pSysMem = t->scratch + offsets[i];
		if (plan.depth == 1)
			texture_cache_load_level(tc, entry, t->scratch + offsets[i], data[i].SysMemPitch, &plan, i == 0 ? plan.baseLevelSrc : i, texFmt, 0);
	}
	for (i = 0; plan.depth > 1 && i < plan.depth; i++)
		texture_cache_load_level(tc, entry, t->scratch + (size_t)data[0].SysMemSlicePitch * i, data[0].SysMemPitch, &plan, i == 0 ? plan.baseLevelSrc : i, texFmt, 0);

	texture_plan_level_size(&plan, 0, &width, &height);
	width = MIN(width, 16384);
	height = MIN(height, 16384);
	/* NOTE: For block-compressed textures, we'll force the size up to the closest 4x4. This is due to an
	 * unfortunate restriction in D3D11 (and early D3D12). We'll warn about it in the log to give texture pack
	 * authors notice to fix it. */
	if (plan.doReplace && replaced_block_size(plan.replaced->format) != 0)
	{
		width = (width + 3) & ~3;
		height = (height + 3) & ~3;
	}

	texture = create_texture(t, &plan, format, width, height, levels, data);
	if (texture)
		D3D11_CHECK(ID3D11Device_CreateShaderResourceView(t->device, texture, NULL, &view));
	entry->texture = texture;
	entry->view = view;

	if (t->scratchSize > SCRATCH_RETAIN)
	{
		FreeAlignedMemory(t->scratch);
		t->scratch = NULL;
		t->scratchSize = 0;
	}

	/* Signal that we support depth textures so use it as one. */
	if (plan.depth > 1)
		entry->status |= TEX_STATUS_IS_3D;
	if (plan.depth == 1 && levels == 1)
		entry->status |= TEX_STATUS_NO_MIPS;
	else
		entry->status &= ~TEX_STATUS_NO_MIPS;
	if (plan.doReplace)
		tex_entry_set_solid(entry, plan.replaced->solid);
}

static const texture_cache_ops_t ops = {
	destroy, bind, forget_last, build, release, apply_sampler, bind_clut, native_view,
	NULL, forget_last, NULL, NULL, device_lost, device_restore
};

void d3d11_textures_init(d3d11_textures_t *t, DrawContext *draw, draw2d_t *draw2D)
{
	t->base.ops = &ops;
	texture_cache_init(&t->base, draw, draw2D);
	key_map_init(&t->samplers, sizeof(SamplerCacheKey));
	init_device_objects(t);
}
