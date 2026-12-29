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

#pragma once

#include "Common/CommonTypes.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

/* By GETextureFormat */
extern const u8 textureBitsPerPixel[16];

u32 StableQuickTexHash(const void *checkp, u32 size);
/* mask keeps the bits that all of them have set. */

/* Texels in a pixel row, at least what the hardware reads */
u32 GetTextureBufw(int level, u32 texaddr, GETextureFormat format);

/* One texel of a block, of 8 bytes for DXT1 and otherwise 16. x and y are 0 to 3. */
u32 GetDXT1Texel(const void *block, int x, int y);
u32 GetDXT3Texel(const void *block, int x, int y);
u32 GetDXT5Texel(const void *block, int x, int y);

void CheckMask16(const u16 *src, int width, u32 *mask);
void CheckMask32(const u32 *src, int width, u32 *mask);

#ifdef __cplusplus
}
#endif
