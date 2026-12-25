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

#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

void Register_sceMpegbase(void);

/* Called per boot, from __KernelInit. */
void __MpegBaseInit(void);
void __MpegBaseDoState(PointerWrap *p);

/* The eight buffers the Media Engine lays a decoded frame out in, in sceVideocodec's order: four luma,
 * then four chroma. NULL for the empty ones. False if one isn't readable. */
bool MpegBaseFrame(const u32 buffers[8], int width, int height, const u8 *src[8], int sizes[8]);

/* Un-tiles them into three planes; cb and cr come out at half width and half height, as YUV420 does.
 * A NULL in src leaves that buffer's share of the output alone. */
void UntileYCbCr(u8 *luma, u8 *cb, u8 *cr, const u8 *const src[8], const int sizes[8], int width, int height);

/* Converts a rectangle of a YCbCr420 frame to RGB, the way the DMACPLUS does on the way to the screen.
 * dest is stride pixels wide in the format pixel_mode names (GE_CMODE_*), and the range lands at its origin.
 * The planes are as a decoder hands them out. */
void MpegCscPlanes(u8 *dest, int stride, int pixel_mode, const u8 *luma, int luma_stride,
	const u8 *cb, const u8 *cr, int chroma_stride, int x, int y, int width, int height);
/* From the Media Engine's buffers. The frame is of whole macroblocks. */
void MpegCscTiled(u8 *dest, int stride, int pixel_mode, const u8 *const src[8], int frame_width,
	int frame_height, int x, int y, int width, int height);

#ifdef __cplusplus
}
#endif
