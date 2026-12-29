/* Copyright (c) 2022- PPSSPP Project.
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

#include "Common/CommonTypes.h"

/* What of the software renderer's state has to be computed again */
typedef u32 SoftDirty;

#define SOFT_DIRTY_PIXEL_BASIC ((SoftDirty)1 << 0)
#define SOFT_DIRTY_PIXEL_STENCIL ((SoftDirty)1 << 1)
#define SOFT_DIRTY_PIXEL_ALPHA ((SoftDirty)1 << 2)
#define SOFT_DIRTY_PIXEL_DITHER ((SoftDirty)1 << 3)
#define SOFT_DIRTY_PIXEL_WRITEMASK ((SoftDirty)1 << 4)
#define SOFT_DIRTY_PIXEL_CACHED ((SoftDirty)1 << 5)
#define SOFT_DIRTY_PIXEL_ALL ((SoftDirty)0x3F << 0)

#define SOFT_DIRTY_SAMPLER_BASIC ((SoftDirty)1 << 6)
#define SOFT_DIRTY_SAMPLER_TEXLIST ((SoftDirty)1 << 7)
#define SOFT_DIRTY_SAMPLER_CLUT ((SoftDirty)1 << 8)
#define SOFT_DIRTY_SAMPLER_ALL ((SoftDirty)0x7 << 6)

#define SOFT_DIRTY_RAST_BASIC ((SoftDirty)1 << 9)
#define SOFT_DIRTY_RAST_TEX ((SoftDirty)1 << 10)
#define SOFT_DIRTY_RAST_OFFSET ((SoftDirty)1 << 11)
#define SOFT_DIRTY_RAST_ALL ((SoftDirty)0x7 << 9)

#define SOFT_DIRTY_LIGHT_BASIC ((SoftDirty)1 << 12)
#define SOFT_DIRTY_LIGHT_MATERIAL ((SoftDirty)1 << 13)
#define SOFT_DIRTY_LIGHT_0 ((SoftDirty)1 << 14)
#define SOFT_DIRTY_LIGHT_1 ((SoftDirty)1 << 15)
#define SOFT_DIRTY_LIGHT_2 ((SoftDirty)1 << 16)
#define SOFT_DIRTY_LIGHT_3 ((SoftDirty)1 << 17)
#define SOFT_DIRTY_LIGHT_ALL ((SoftDirty)0x3F << 12)

#define SOFT_DIRTY_TRANSFORM_BASIC ((SoftDirty)1 << 18)
#define SOFT_DIRTY_TRANSFORM_MATRIX ((SoftDirty)1 << 19)
#define SOFT_DIRTY_TRANSFORM_VIEWPORT ((SoftDirty)1 << 20)
#define SOFT_DIRTY_TRANSFORM_FOG ((SoftDirty)1 << 21)
#define SOFT_DIRTY_TRANSFORM_ALL ((SoftDirty)0xF << 18)

#define SOFT_DIRTY_BINNER_RANGE ((SoftDirty)1 << 22)
#define SOFT_DIRTY_BINNER_OVERLAP ((SoftDirty)1 << 23)

#define SOFT_DIRTY_EVERYTHING ((SoftDirty)-1)
