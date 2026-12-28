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


/* The console: a game's start, its run and its end. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Core/ConfigC.h"

/* The renderer, for g_CoreParameter.gpuCore */
enum
{
	GPUCORE_GLES,
	GPUCORE_SOFTWARE,
	GPUCORE_DIRECTX9,
	GPUCORE_DIRECTX11,
	GPUCORE_VULKAN,
	GPUCORE_DIRECTX12
};

/* What a game is started with, and the sizes of its picture. */
typedef struct CoreParameter
{
	int cpuCore;
	int gpuCore;
	/* The internal resolution, and how many times a PSP's it is */
	int renderScaleFactor;
	int renderWidth;
	int renderHeight;
	/* The frontend's picture */
	int pixelWidth;
	int pixelHeight;
	char fileToStart[2048];
} CoreParameter;

typedef enum BootState
{
	BOOT_OFF,
	BOOT_BOOTING,
	BOOT_COMPLETE,
	BOOT_FAILED
} BootState;

#ifdef __cplusplus
extern "C" {
#endif

extern CoreParameter g_CoreParameter;

BootState psp_boot_state(void);

/* Starts the game that g_CoreParameter has. It loads on a thread of its own: call psp_boot_update() until that no
 * longer says BOOT_BOOTING, from the thread that draws. False if one runs already. */
bool psp_boot_start(void);
BootState psp_boot_update(void);
/* The same, but waits for the thread. */
BootState psp_boot_wait(void);
/* Why it is BOOT_FAILED */
const char *psp_boot_error(void);
void psp_shutdown(void);

/* Runs it until the end of the frame. */
void psp_run_frame(void);

#ifdef __cplusplus
}
#endif
