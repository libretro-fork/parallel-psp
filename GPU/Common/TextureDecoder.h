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

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

/* These are the other way around than on a PC, where alpha comes before color and the ends before the
 * tile's indices. */

typedef struct DXT1Block {
	u8 lines[4];
	u16 color1;
	u16 color2;
} DXT1Block;

typedef struct DXT3Block {
	DXT1Block color;
	u16 alphaLines[4];
} DXT3Block;

typedef struct DXT5Block {
	DXT1Block color;
	u32 alphadata2;
	u16 alphadata1;
	u8 alpha1;
	u8 alpha2;
} DXT5Block;

/* By GETextureFormat, 0 for those that there aren't */
extern const u8 textureBitsPerPixel[16];

u32 StableQuickTexHash(const void *checkp, u32 size);

/* Texels in a pixel row, at least what the hardware reads */
u32 GetTextureBufw(int level, u32 texaddr, GETextureFormat format);

/* bxc by byc blocks of 16 bytes by 8 rows, the pitch in bytes and a multiple of 4 */
void DoUnswizzleTex16(const u8 *texptr, u32 *ydestp, int bxc, int byc, u32 pitch);

/* One texel of a block, of 8 bytes for DXT1 and otherwise 16. x and y are 0 to 3. */
u32 GetDXT1Texel(const void *block, int x, int y);
u32 GetDXT3Texel(const void *block, int x, int y);
u32 GetDXT5Texel(const void *block, int x, int y);

/* The first width by height texels of a block, the pitch in texels. For DXT1, whether they are all solid. */
bool DecodeDXT1Block(u32 *dst, const DXT1Block *src, int pitch, int width, int height);
void DecodeDXT3Block(u32 *dst, const DXT3Block *src, int pitch, int width, int height);
void DecodeDXT5Block(u32 *dst, const DXT5Block *src, int pitch, int width, int height);

/* mask keeps the bits that all of them have set, here and below. */
void CheckMask16(const u16 *src, int width, u32 *mask);
void CheckMask32(const u32 *src, int width, u32 *mask);
void CopyAndSumMask16(u16 *dst, const u16 *src, int width, u32 *mask);
void CopyAndSumMask32(u32 *dst, const u32 *src, int width, u32 *mask);

/* The colors of indices of 1, 2 or 4 bytes, by what gstate says of them */
void deindex_row16(u16 *dest, const void *indexed, int index_size, int length, const u16 *clut, u32 *mask);
void deindex_row32(u32 *dest, const void *indexed, int index_size, int length, const u32 *clut, u32 *mask);
/* The same for indices of 4 bits */
void deindex4_row16(u16 *dest, const u8 *indexed, int length, const u16 *clut, u32 *mask);
void deindex4_row32(u32 *dest, const u8 *indexed, int length, const u32 *clut, u32 *mask);
/* For one color, with the index for its alpha: in the high bits or the low ones. length is a multiple of 4. */
void deindex4_row_ramp(u16 *dest, const u8 *indexed, int length, u16 color, bool alpha_high);

#ifdef __cplusplus
}
#endif
