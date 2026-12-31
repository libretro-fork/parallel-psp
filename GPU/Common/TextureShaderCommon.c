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
#include "GPU/Common/DepalettizeShaderCommon.h"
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

static void generate_depal(const void *user, shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	static const SamplerDef samplers[2] =
	{
		{ 0, "tex", true },
		{ 1, "pal", false }
	};
	const DepalConfig *config = (const DepalConfig *)user;

	GenerateDepalFs(writer, config);
	info->tag = "depal";
	info->readChannel = config->bufferFormat == GE_FORMAT_DEPTH16 ? RASTER_DEPTH : RASTER_COLOR;
	info->writeChannel = RASTER_COLOR;
	info->samplers = samplers;
	info->numSamplers = 2;
}

const Draw2DPipeline *depal_shaders_get(depal_shaders_t *cache, u32 clutMode, GETextureFormat textureFormat, GEBufferFormat bufferFormat, bool smoothed, u32 depthUpperBits)
{
	const u64 id = ((u64)smoothed << 63) | ((u64)depthUpperBits << 32) | (clutMode & 0xFFFFFF) | ((u32)textureFormat << 24) | ((u32)bufferFormat << 28);
	depal_shader_t *shader;
	DepalConfig config;
	int i;

	for (i = 0; i < cache->count; i++)
	{
		shader = &cache->shaders[i];
		if (shader->id == id)
			return shader->pipeline->pipeline ? shader->pipeline : NULL;
	}
	if (!grow((void **)&cache->shaders, cache->count, &cache->capacity, sizeof(depal_shader_t)))
		return NULL;
	shader = &cache->shaders[cache->count];
	shader->id = id;
	shader->pipeline = (Draw2DPipeline *)calloc(1, sizeof(Draw2DPipeline));
	if (!shader->pipeline)
		return NULL;
	cache->count++;

	config.clutFormat = gstate_clut_palette_format();
	config.startPos = gstate_clut_index_start_pos();
	config.shift = gstate_clut_index_shift();
	config.mask = gstate_clut_index_mask();
	config.bufferFormat = bufferFormat;
	config.textureFormat = textureFormat;
	config.smoothedDepal = smoothed;
	config.depthUpperBits = depthUpperBits;
	return draw2d_create_pipeline(cache->draw2d, shader->pipeline, generate_depal, &config) ? shader->pipeline : NULL;
}

DrawSampler *depal_shaders_sampler(depal_shaders_t *cache, bool linear)
{
	DrawSampler **sampler = linear ? &cache->linear : &cache->nearest;

	if (!*sampler)
		*sampler = draw_create_simple_sampler(cache->draw2d->draw, linear ? DRAW_FILTER_LINEAR : DRAW_FILTER_NEAREST);
	return *sampler;
}

void depal_shaders_clear(depal_shaders_t *cache)
{
	int i;

	for (i = 0; i < cache->count; i++)
	{
		draw_drop(cache->shaders[i].pipeline->pipeline);
		free(cache->shaders[i].pipeline);
	}
	free(cache->shaders);
	cache->shaders = NULL;
	cache->count = 0;
	cache->capacity = 0;
	draw_drop(cache->nearest);
	draw_drop(cache->linear);
}
