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

/* What modules have for each other, and those that are still C++ for the ones in C. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/Util/BlockAllocator.h"

#ifdef __cplusplus
extern "C" {
#endif

/* sceKernel, sceKernelModule */
void sceKernelExitGame(void);
u32 sceKernelLoadModule(const char *name, u32 flags, u32 optionAddr);
u32 sceKernelStartModule(u32 moduleId, u32 argsize, u32 argAddr, u32 returnValueAddr, u32 optionAddr);
int sceKernelLoadModuleBufferUsbWlan(u32 size, u32 bufPtr, u32 flags, u32 lmoptionPtr);
/* Loads the program and has it run. False, with an error, if it can't. */
bool kernel_load_exec(const char *path, char *error, size_t size);
void kernel_load_ge_dump(const char *path);
/* Whether a real module, not one of ours, calls itself this. */
bool kernel_module_is_loaded(const char *name);
/* Loads and starts one from a file. Its number, or an error, which is in the log. */
int kernel_run_module(const char *path);
/* Takes one out again that we brought in, which gives its memory back: a game that unloads its video
 * libraries before it loads a level counts on that. */
bool kernel_unload_module(int module);
/* Which loaded module and section the address falls in, as "EBOOT.BIN.text+1234". */
bool DescribeModuleAddress(u32 address, char *buffer, size_t bufferSize);

u32 __KernelGetModuleGP(int module);
bool KernelModuleIsKernelMode(int module);
extern u32 registeredExitCbId;

/* sceKernelMemory: the memory partitions. */
extern BlockAllocator userMemory;
extern BlockAllocator kernelMemory;
extern BlockAllocator volatileMemory;
/* NULL if there is none, or the caller may not have it. */
BlockAllocator *BlockAllocatorFromID(int id);
BlockAllocator *BlockAllocatorFromAddr(u32 addr);
int sceKernelGetCompiledSdkVersion(void);
int sceKernelAllocPartitionMemory(int partition, const char *name, int type, u32 size, u32 addr);
int sceKernelFreePartitionMemory(int id);
u32 sceKernelGetBlockHeadAddr(int id);
u32 sceKernelDevkitVersion(void);
int sceKernelGetTlsAddr(int uid);

/* sceUtility: one of PSP_SYSTEMPARAM_LANGUAGE_*. */
int GetPSPLanguage(void);
/* "en_US" gives what the language calls itself, "" if it isn't known. */
const char *language_name(const char *code);

/* proAdhoc: the console's MAC address. */
void net_local_mac(u8 mac[6]);

/* sceDisplay, sceGe, cheats and save states */
void __DisplayInit(void);
void __DisplayDoState(PointerWrap *p);
void __DisplayShutdown(void);
void Register_sceDisplay(void);
void Register_sceDisplay_driver(void);
void __GeInit(void);
void __GeDoState(PointerWrap *p);
void __GeShutdown(void);
void Register_sceGe_user(void);
void __CheatInit(void);
void __CheatDoState(PointerWrap *p);
void __CheatShutdown(void);
void save_state_init(void);

#ifdef __cplusplus
}
#endif
