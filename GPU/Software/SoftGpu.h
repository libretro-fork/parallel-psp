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

/* The software renderer: gpu_soft_create() */

#pragma once

#include <stddef.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

struct gpu_common;

/* Settles drawing to the display and writes rows of its picture from firstRow on, 480 XRGB8888
 * pixels each, pitch bytes apart. Black without one. g is the software renderer. */
void gpu_soft_write_display(struct gpu_common *g, u8 *dst, size_t pitch, int firstRow, int rows);

/* The palette, for the sampler */
extern u8 clut[1024];

#ifdef __cplusplus
}
#endif
