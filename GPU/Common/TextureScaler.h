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


/* Scales textures by whole factors on the CPU. */

#pragma once

#include <stddef.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

/* iTexScalingType */
enum {
	TEXTURE_SCALER_XBRZ = 0,
	TEXTURE_SCALER_HYBRID,
	TEXTURE_SCALER_BICUBIC,
	TEXTURE_SCALER_HYBRID_BICUBIC
};

/* All zeros to begin with */
typedef struct texture_scaler {
	u32 *scratch;  /* stays for the next texture */
	size_t size;   /* in pixels */
} texture_scaler_t;

void texture_scaler_free(texture_scaler_t *scaler);

/* The way that is set, from 32-bit pixels without gaps to out, pitch bytes to a line. factor is 2 to 5. What is what
 * in a pixel matters little, so red and blue may be the other way around. out is only ever written, as that may be
 * memory that is slow to read. */
void texture_scaler_scale(texture_scaler_t *scaler, u8 *out, size_t pitch, const u32 *src, int width, int height, int factor);

#ifdef __cplusplus
}
#endif
