/* Copyright (c) 2021- PPSSPP Project.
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

/* Reads texels, filters them and applies the texture function */

#include <boolean.h>

#include "Common/CodeSpace.h"
#include "GPU/Software/FuncId.h"
#include "GPU/Software/SoftJit.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One texel as it is */
typedef v4s (SOFTRAST_CALL *fetch_func_t)(int u, int v, const u8 *tptr, int bufw, int level, const SamplerID *id);
/* Of the level and, unless level_frac (in 1/16) is 0, the next, both of which tptr and bufw point to */
typedef v4s (SOFTRAST_CALL *sample_func_t)(float s, float t, v4s prim_color, const u8 *const *tptr, const u16 *bufw,
		int level, int level_frac, const SamplerID *id);

bool sampler_jit_init(void);
void sampler_jit_free(void);
/* As those for pixels (DrawPixel.h) */
void sampler_jit_flush(void);
int sampler_jit_clear_generation(void);

fetch_func_t sampler_fetch_func(const SamplerID *id, void *binner);
sample_func_t sampler_nearest_func(const SamplerID *id, void *binner);
sample_func_t sampler_linear_func(const SamplerID *id, void *binner);

/* The recompiler: SamplerX86.c. NULL if it can't */
const u8 *sampler_compile_fetch(code_space_t *space, const SamplerID *id);
const u8 *sampler_compile_nearest(code_space_t *space, const SamplerID *id);
const u8 *sampler_compile_linear(code_space_t *space, const SamplerID *id);
/* When the space is cleared */
void sampler_compile_reset(void);

#ifdef __cplusplus
}
#endif
