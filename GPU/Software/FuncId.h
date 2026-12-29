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

/* What kind of pixels and texels are drawn, and with that which function draws them */

#include <stddef.h>

#include "Common/CommonTypes.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 0 to 10 are those of GEBlendSrcFactor and GEBlendDstFactor. */
typedef enum PixelBlendFactor {
	PIXEL_BLEND_OTHERCOLOR,
	PIXEL_BLEND_INVOTHERCOLOR,
	PIXEL_BLEND_SRCALPHA,
	PIXEL_BLEND_INVSRCALPHA,
	PIXEL_BLEND_DSTALPHA,
	PIXEL_BLEND_INVDSTALPHA,
	PIXEL_BLEND_DOUBLESRCALPHA,
	PIXEL_BLEND_DOUBLEINVSRCALPHA,
	PIXEL_BLEND_DOUBLEDSTALPHA,
	PIXEL_BLEND_DOUBLEINVDSTALPHA,
	PIXEL_BLEND_FIX,
	/* These are invented, but common FIX values. */
	PIXEL_BLEND_ZERO,
	PIXEL_BLEND_ONE
} PixelBlendFactor;

typedef struct PixelFuncID {
	/* Not part of what makes two the same: values for the functions, only some of which are set if they are needed */
	struct
	{
		u32 colorWriteMask;
		s8 ditherMatrix[16];
		u32 fogColor;
		int minz;
		int maxz;
		u16 framebufStride;
		u16 depthbufStride;
		u8 logicOp;
		u8 colorTestFunc;
		u8 stencilRef;
		u8 stencilTestMask;
		u8 alphaTestMask;
		u32 colorTestMask;
		u32 colorTestRef;
		u32 alphaBlendSrc;
		u32 alphaBlendDst;
	} cached;

	GE_UNNAMED union
	{
		u64 fullKey;
		GE_UNNAMED struct
		{
			unsigned int clearMode : 1;
			unsigned int colorTest : 1;                  /* In clear mode: whether color is written */
			unsigned int stencilTest : 1;                /* In clear mode: whether stencil is written */
			unsigned int depthWrite : 1;                 /* In clear mode as well */
			unsigned int applyDepthRange : 1;
			unsigned int alphaTestFunc : 3;              /* GE_COMP_ALWAYS if alpha testing is disabled */
			unsigned int depthTestFunc : 3;              /* GE_COMP_ALWAYS if depth testing is disabled */
			unsigned int stencilTestFunc : 3;
			unsigned int fbFormat : 2;
			unsigned int alphaTestRef : 8;
			unsigned int stencilTestRef : 8;
			/* The second 32 bits, of which 3 are free */
			unsigned int alphaBlend : 1;
			unsigned int alphaBlendEq : 3;
			unsigned int alphaBlendSrc : 4;              /* PixelBlendFactor */
			unsigned int alphaBlendDst : 4;
			unsigned int hasAlphaTestMask : 1;           /* alphaTestMask != 0xFF */
			unsigned int hasStencilTestMask : 1;         /* stencilTestMask != 0xFF */
			unsigned int dithering : 1;
			unsigned int applyLogicOp : 1;
			unsigned int applyFog : 1;
			unsigned int useStandardStride : 1;          /* fb_stride == 512 && z_stride == 512 */
			unsigned int applyColorWriteMask : 1;        /* maskRGB != 0 || maskA != 0 */
			unsigned int sFail : 3;
			unsigned int zFail : 3;
			unsigned int zPass : 3;
			unsigned int earlyZChecks : 1;
		};
	};
} PixelFuncID;

typedef struct SamplerID {
	struct
	{
		struct
		{
			u16 w;
			u16 h;
		} sizes[8];
		u32 texBlendColor;
		u32 clutFormat;
		/* 32 bits a color or 16, as clutfmt says */
		const u8 *clut;
	} cached;

	GE_UNNAMED union
	{
		u32 fullKey;
		GE_UNNAMED struct
		{
			unsigned int texfmt : 4;
			unsigned int clutfmt : 2;
			unsigned int clampS : 1;
			unsigned int clampT : 1;
			unsigned int swizzle : 1;
			unsigned int useSharedClut : 1;
			unsigned int hasClutMask : 1;
			unsigned int hasClutShift : 1;
			unsigned int hasClutOffset : 1;
			unsigned int hasInvalidPtr : 1;
			unsigned int overReadSafe : 1;
			unsigned int useStandardBufw : 1;
			unsigned int width0Shift : 4;
			unsigned int height0Shift : 4;
			unsigned int texFunc : 3;
			unsigned int useTextureAlpha : 1;
			unsigned int useColorDoubling : 1;
			unsigned int hasAnyMips : 1;
			unsigned int linear : 1;
			unsigned int fetch : 1;
		};
	};
} SamplerID;

void compute_pixel_func_id(PixelFuncID *id);
void compute_sampler_id(SamplerID *id);

/* In words. It starts with INVALID if there is no such state. */
#define SOFT_DESC_SIZE 256
void describe_pixel_func_id(const PixelFuncID *id, char *desc, size_t size);
void describe_sampler_id(const SamplerID *id, char *desc, size_t size);

#ifdef __cplusplus
}
#endif
