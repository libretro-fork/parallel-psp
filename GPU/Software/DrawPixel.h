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

/* Draws one pixel: tests, blending and what else there is until it's in the framebuffer */

#include <boolean.h>

#include "Common/CodeSpace.h"
#include "GPU/Software/FuncId.h"
#include "GPU/Software/SoftJit.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Where to draw */
typedef union soft_buffer_t
{
	u8 *data;
	u16 *as16;
	u32 *as32;
} soft_buffer_t;

extern soft_buffer_t fb;
extern soft_buffer_t depthbuf;

/* color_in is red, green, blue and alpha, not clamped yet. */
typedef void (SOFTRAST_CALL *pixel_func_t)(int x, int y, int z, int fog, v4s color_in, const PixelFuncID *id);

bool pixel_jit_init(void);
void pixel_jit_free(void);
/* Compiles what was missing. With no pixels being drawn, on the GPU thread, as with a binner below. */
void pixel_jit_flush(void);
/* Changes when functions there were are gone. */
int pixel_jit_clear_generation(void);

/* The function for the ID. Without a binner (the BinManager, which is flushed) it isn't compiled yet if that's missing. */
pixel_func_t pixel_func(const PixelFuncID *id, void *binner);
/* The one that isn't compiled */
pixel_func_t pixel_func_generic(const PixelFuncID *id);

bool depth_test_passed(GEComparison func, int x, int y, int stride, u16 z);

/* What the recompiler needs to know about blending */
typedef struct PixelBlendState {
	bool usesFactors;
	bool usesDstAlpha;
	bool dstFactorIsInverse;
	bool srcColorAsFactor;
	bool dstColorAsFactor;
	bool readsDstPixel;
} PixelBlendState;

void compute_pixel_blend_state(PixelBlendState *state, const PixelFuncID *id);

/* The recompiler: DrawPixelX86.c. NULL if it can't */
const u8 *pixel_compile(code_space_t *space, const PixelFuncID *id);
/* When the space is cleared */
void pixel_compile_reset(void);

#ifdef __cplusplus
}
#endif
