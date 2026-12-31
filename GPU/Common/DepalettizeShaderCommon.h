/* Copyright (c) 2014- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/GPU/ShaderWriter.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The shaders that look a framebuffer's pixels up in a palette. How the game takes the index out of a pixel is in
 * uniforms, so these are all there are, and they can be made before anything is drawn. */
typedef enum DepalShader {
	/* In whole numbers, one for each GEBufferFormat */
	DEPAL_565,
	DEPAL_5551,
	DEPAL_4444,
	DEPAL_8888,
	DEPAL_DEPTH16,
	DEPAL_CLUT8,
	DEPAL_DEPTH16_SWIZZLED,
	/* Depth as a color, without a palette */
	DEPAL_DEPTH_565,
	DEPAL_DEPTH_565_SWIZZLED,
	/* Between the palette's colors */
	DEPAL_SMOOTHED,
	/* Without whole numbers, for the old languages: a channel, some of its bits, and what SOCOM wants of 5551 */
	DEPAL_LINEAR,
	DEPAL_MODULO,
	DEPAL_UPPER_5551,
	DEPAL_SHADERS
} DepalShader;

typedef struct DepalConfig {
	u32 startPos;
	u8 mask;
	u8 shift;
	bool smoothedDepal;
	u8 depthUpperBits;
	GETextureFormat textureFormat;
	GEBufferFormat bufferFormat;
} DepalConfig;

/* The uniforms u_channel and u_values */
typedef struct DepalUniforms {
	float channel[4];   /* 1 for the one that is read */
	float values[4];
} DepalUniforms;

/* Whether the language has a use for it */
bool depal_shader_exists(ShaderLanguage language, DepalShader shader);
DepalShader depal_shader_choose(ShaderLanguage language, const DepalConfig *config, DepalUniforms *uniforms);
/* Vulkan's is one for all, with the shader as a constant that is set later. */
void GenerateDepalFs(shader_writer_t *writer, DepalShader shader);

#ifdef __cplusplus
}
#endif
