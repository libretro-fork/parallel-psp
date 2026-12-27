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

#include "Core/HLE/KernelC.h"

#ifdef __cplusplus
extern "C" {
#endif

void __KernelInit(void);
void __KernelShutdown(void);
void __KernelDoState(PointerWrap *p);
bool __KernelIsRunning(void);

/* In tables of other files */
void sceKernelSetGPO(u32 ledBits);
u32 sceKernelGetGPI(void);
int sceKernelDcacheInvalidateRange(u32 addr, int size);
int sceKernelDcacheWritebackAll(void);
int sceKernelDcacheWritebackRange(u32 addr, int size);
int sceKernelDcacheWritebackInvalidateRange(u32 addr, int size);
int sceKernelDcacheWritebackInvalidateAll(void);
u32 sceKernelIcacheInvalidateAll(void);
u32 sceKernelIcacheClearAll(void);
int sceKernelIcacheInvalidateRange(u32 addr, int size);

void Register_ThreadManForUser(void);
void Register_ThreadManForKernel(void);
void Register_LoadExecForUser(void);
void Register_LoadExecForKernel(void);
void Register_UtilsForKernel(void);

/* NULL if it isn't known. */
const char *KernelErrorToString(u32 err);

#ifdef __cplusplus
}
#endif
