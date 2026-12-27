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

/* Programs and libraries of the game and the firmware in the guest's memory, and the modules
 * ModuleMgrForUser, ModuleMgrForKernel and SystemCtrlForKernel. More of it is in KernelC.h. */

#pragma once

#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelObject.h"

#ifdef __cplusplus
extern "C" {
#endif

void __KernelModuleDoState(PointerWrap *p);
void __KernelModuleShutdown(void);

/* The same as kernel_load_exec() for a program that is in memory. param is the guest's
 * SceKernelLoadExecParam, or 0. */
bool kernel_load_exec_from(const u8 *data, size_t size, u32 param, char *error, size_t error_size);

typedef struct
{
	const char *library;    /* good until the module that imports it is unloaded */
	const char *importer;
	u32 nid;
} kernel_import_t;
/* What the call at that address was to go to, if a module imports it there. */
bool kernel_find_import(u32 stub_address, kernel_import_t *import);

/* In tables of other files */
int sceKernelLoadExec(const char *filename, u32 paramPtr);
u32 sceKernelFindModuleByUID(u32 uid);
u32 sceKernelFindModuleByName(const char *name);
int __KernelGPUReplay(void);
void __KernelReturnFromModuleFunc(void);

void Register_ModuleMgrForUser(void);
void Register_ModuleMgrForKernel(void);
void Register_SystemCtrlForKernel(void);

#ifdef __cplusplus
}
#endif
