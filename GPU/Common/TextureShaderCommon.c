/* Copyright (c) 2014- PPSSPP Project.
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

#include "Common/Data/Convert/ColorConv.h"
#include "GPU/Common/TextureShaderCommon.h"
#include "GPU/GPU.h"
#include "GPU/GPUState.h"

/* Room for one more */
static bool grow(void **items, int count, int *capacity, size_t size)
{
	void *more;

	if (count < *capacity)
		return true;
	more = realloc(*items, (*capacity ? *capacity * 2 : 16) * size);
	if (!more)
		return false;
	*items = more;
	*capacity = *capacity ? *capacity * 2 : 16;
	return true;
}

static void find_ramps(ClutTexture *tex, const u8 *rgba, int entries)
{
	int ramp, i = 0, c;

	for (ramp = 0; ramp < CLUT_MAX_RAMPS && i < entries; ramp++)
	{
		tex->rampStarts[ramp] = i;
		for (i++; i < entries; i++)
		{
			for (c = 0; c < 4 && rgba[i * 4 + c] >= rgba[i * 4 + c - 4]; c++) { }
			if (c < 4)
				break;
		}
		tex->rampLengths[ramp] = i - tex->rampStarts[ramp];
	}
}

const ClutTexture *clut_cache_get(clut_cache_t *cache, GEPaletteFormat format, u32 hash, const u32 *clut)
{
	const u32 id = hash ^ (u32)format;
	const int entries = format == GE_CMODE_32BIT_ABGR8888 ? 256 : 512;
	u32 converted[512];
	const u8 *data = (const u8 *)converted;
	ClutTexture *tex;
	TextureDesc desc;
	int i;

	for (i = 0; i < cache->count; i++)
	{
		tex = &cache->textures[i];
		if (tex->id == id)
		{
			tex->lastFrame = gpuStats.totals.numFlips;
			return tex;
		}
	}
	if (!grow((void **)&cache->textures, cache->count, &cache->capacity, sizeof(ClutTexture)))
		return NULL;

	switch (format)
	{
	case GE_CMODE_16BIT_BGR5650:
		ConvertRGB565ToRGBA8888(converted, (const u16 *)clut, entries);
		break;
	case GE_CMODE_16BIT_ABGR5551:
		ConvertRGBA5551ToRGBA8888(converted, (const u16 *)clut, entries);
		break;
	case GE_CMODE_16BIT_ABGR4444:
		ConvertRGBA4444ToRGBA8888(converted, (const u16 *)clut, entries);
		break;
	default:
		memcpy(converted, clut, entries * 4);
		memset(converted + entries, 0, sizeof(converted) - entries * 4);
		break;
	}

	tex = &cache->textures[cache->count++];
	memset(tex, 0, sizeof(*tex));
	tex->id = id;
	tex->lastFrame = gpuStats.totals.numFlips;
	find_ramps(tex, data, entries);

	/* All are this wide, though most have 256 or fewer that are used. */
	memset(&desc, 0, sizeof(desc));
	desc.width = 512;
	desc.height = 1;
	desc.depth = 1;
	desc.mipLevels = 1;
	desc.tag = "clut";
	desc.type = DRAW_TEX_LINEAR2D;
	desc.format = DATA_FORMAT_R8G8B8A8_UNORM;
	desc.initData = &data;
	desc.numInitData = 1;
	tex->texture = draw_create_texture(cache->draw, &desc);
	return tex;
}

void clut_cache_decimate(clut_cache_t *cache)
{
	int i, kept = 0;

	for (i = 0; i < cache->count; i++)
	{
		ClutTexture *tex = &cache->textures[i];

		if (tex->lastFrame + DEPAL_TEXTURE_OLD_AGE < gpuStats.totals.numFlips)
			draw_drop(tex->texture);
		else
			cache->textures[kept++] = *tex;
	}
	cache->count = kept;
	gpuStats.perFrame.numClutTextures = kept;
}

void clut_cache_clear(clut_cache_t *cache)
{
	int i;

	for (i = 0; i < cache->count; i++)
		draw_drop(cache->textures[i].texture);
	free(cache->textures);
	cache->textures = NULL;
	cache->count = 0;
	cache->capacity = 0;
}

void clut_cache_set_device(clut_cache_t *cache, DrawContext *draw)
{
	if (!draw)
		clut_cache_clear(cache);
	cache->draw = draw;
}
