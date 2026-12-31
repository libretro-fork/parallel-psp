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
#pragma once

/* What framebuffers that are read as palette textures are drawn with: the palettes as textures, and the shaders */

#include "Common/GPU/thin3d.h"
#include "GPU/Common/Draw2D.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

#define CLUT_MAX_RAMPS 3

typedef struct ClutTexture {
	u32 id;
	int lastFrame;
	DrawTexture *texture;
	/* The parts at the start in which no channel gets smaller: only there does filtering make sense. */
	int rampStarts[CLUT_MAX_RAMPS];
	int rampLengths[CLUT_MAX_RAMPS];
} ClutTexture;

typedef struct clut_cache {
	DrawContext *draw;
	ClutTexture *textures;
	int count;
	int capacity;
} clut_cache_t;

/* What it gives is good until the next call. NULL if there is no memory */
const ClutTexture *clut_cache_get(clut_cache_t *cache, GEPaletteFormat format, u32 hash, const u32 *clut);
/* Frees those that weren't used for a while. */
void clut_cache_decimate(clut_cache_t *cache);
/* draw is NULL when the device is lost: everything goes. */
void clut_cache_set_device(clut_cache_t *cache, DrawContext *draw);
void clut_cache_clear(clut_cache_t *cache);

typedef struct depal_shader {
	u64 id;
	Draw2DPipeline *pipeline;
} depal_shader_t;

typedef struct depal_shaders {
	draw2d_t *draw2d;
	DrawSampler *nearest;
	DrawSampler *linear;
	depal_shader_t *shaders;
	int count;
	int capacity;
} depal_shaders_t;

/* NULL if it can't be made. The rest that it depends on is the CLUT mode of gstate, which clutMode is of. */
const Draw2DPipeline *depal_shaders_get(depal_shaders_t *cache, u32 clutMode, GETextureFormat textureFormat, GEBufferFormat bufferFormat, bool smoothed, u32 depthUpperBits);
DrawSampler *depal_shaders_sampler(depal_shaders_t *cache, bool linear);
void depal_shaders_clear(depal_shaders_t *cache);

#ifdef __cplusplus
}
#endif
