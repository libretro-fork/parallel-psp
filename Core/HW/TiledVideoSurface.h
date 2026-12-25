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

/* Tiled YUV frames in separate ME memory or in eight protected guest RAM buffers. */

#pragma once

#include "Core/HW/AvcDecoder.h"
#include "GPU/GPUC.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The decoder's frame becomes what is in the buffers, in ME memory. */
bool tiled_video_defer(avc_decoder_t *decoder, const u32 buffers[8], int width, int height);
bool tiled_video_remember(gpu_video_t *video, const u32 buffers[8], int width, int height, bool me_memory);
gpu_video_t *tiled_video_find(const u32 buffers[8], int width, int height);
/* These put the pixels in memory. False if some could not be. */
bool tiled_video_resolve(u32 address, u32 size);
bool tiled_video_resolve_all(void);
/* Whole frames in ME memory that nobody wants anymore. */
void tiled_video_discard(u32 address, u32 size);
void tiled_video_clear(void);

#ifdef __cplusplus
}
#endif
