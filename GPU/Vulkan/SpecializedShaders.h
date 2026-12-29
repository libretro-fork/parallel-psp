/* Copyright (c) 2012- PPSSPP Project. */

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

#include "Common/GPU/ShaderWriter.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Only interface changes need separate SPIR-V modules. The remaining state is
 * encoded in uint specialization defaults, resolved when creating the pipeline. */
enum SoftwareVertexShaderFlag {
	SWVS_THROUGH = 1 << 0,
	SWVS_RANGE_CULL = 1 << 1,
	SWVS_ROUND_DEPTH = 1 << 2,
	SWVS_ROTATION = 1 << 3,
	SWVS_FLIP_Y = 1 << 4,
	SWVS_DEPTH_CLAMP = 1 << 5
};

void WriteSoftwareVulkanVertexShader(shader_writer_t *p,
	bool texture3, bool secondaryColor, bool flat, bool clipMinMax, uint32_t flags);
void WriteHardwareVulkanVertexShader(shader_writer_t *p,
	bool flat, bool clip, bool cull, bool stereo, uint32_t id, uint32_t features, uint32_t lights, uint32_t eyeOffset);
/* Texture kinds: 0 absent, 1 2D, 2 3D, 3 array. Depth: 0 unwritten,
 * 1 replacement depth, 2 depth_unchanged driver workaround. */
void WriteGameVulkanFragmentShader(shader_writer_t *p,
	int textureKind, bool palette, bool framebuffer, bool flat, bool stereo, bool dualSource, int depth,
	uint32_t idLow, uint32_t idHigh, uint32_t features);

#ifdef __cplusplus
}
#endif
