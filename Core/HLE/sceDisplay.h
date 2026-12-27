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

/* sceDisplay: which framebuffer is shown, and the waits for the vertical blank. Core/HW/Display.h has the
 * scanout. */

#pragma once

#include <boolean.h>

#include "Core/HLE/KernelC.h"

#define PSP_DISPLAY_SETBUF_IMMEDIATE 0
#define PSP_DISPLAY_SETBUF_NEXTFRAME 1

#ifdef __cplusplus
extern "C" {
#endif

/* The current one. format is a GEBufferFormat. */
void __DisplayGetFramebuf(u32 *topaddr, int *linesize, int *format);
void __DisplaySetFramebuf(u32 topaddr, int linesize, int pixelformat, int sync);
void __DisplayWaitForVblanks(const char *reason, int vblanks, bool callbacks);

#ifdef __cplusplus
}
#endif
