/* Copyright (c) 2026- PPSSPP Project.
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

#include "Core/HLE/MediaEngineC.h"
#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

void __VideocodecInit(void);
void __VideocodecShutdown(void);
void __VideocodecDoState(PointerWrap *p);

void Register_sceVideocodec(void);

/* The Media Engine's address space. Separate from Allegrex's memory. */
bool MEIsValidRange(u32 addr, u32 size);
u8 *MEGetPointerRange(u32 addr, u32 size);

/* How the eight buffers a frame is delivered in are sized and laid out, in the order the
 * descriptor lists them: four luma (left/right half of a 32-pixel band, even/odd rows) then four
 * chroma. Everything that writes, reads or allocates them has to agree, so it lives in one place.
 * offsets is each buffer's start within a single allocation, 64-byte aligned; either array may
 * be NULL. Returns the size of that allocation. */
u32 VideocodecFrameBufferLayout(int width, int height, int sizes[8], u32 offsets[8]);

#ifdef __cplusplus
}
#endif
