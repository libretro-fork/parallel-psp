// Copyright (c) 2012- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#pragma once

#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelObject.h"
#include <map>
#include <string>

#include "Common/CommonTypes.h"
#include "Common/Log.h"
#include "Common/Swap.h"

class PointerWrap;

typedef unsigned int SceSize;
typedef int SceSSize;
typedef unsigned char SceUChar;
typedef unsigned int SceUInt;
typedef int SceMode;
typedef s64 SceOff;
typedef u64 SceIores;

typedef s32_le SceUID_le;
typedef u32_le SceSize_le;
typedef s32_le SceSSize_le;
typedef u32_le SceUInt_le;
typedef s32_le SceMode_le;
typedef s64_le SceOff_le;
typedef s64_le SceIores_le;

struct SceKernelLoadExecParam
{
	SceSize_le size;    // Size of the structure
	SceSize_le args;    // Size of the arg string
	u32_le argp;      // Pointer to the arg string
	u32_le keyp; // Encryption key? Not yet used
};

// Used by the VSH's own LoadExec variants (sceKernelLoadExecVSHMs2 and friends, see
// LoadExecForKernel in sceKernel.cpp) instead of SceKernelLoadExecParam above. The first four
// fields share the same layout as SceKernelLoadExecParam, which is why the plain
// sceKernelLoadExec happens to work fine even when handed one of these. Fields past "flags"
// are only present if size >= 0x30 - see JPCSP's SceKernelLoadExecVSHParam for the reference
// this was ported from.
struct SceKernelLoadExecVSHParam
{
	SceSize_le size;             // Size of the structure
	SceSize_le args;             // Size of the arg string
	u32_le argp;                 // Pointer to the arg string
	u32_le keyp;                 // Pointer to the encryption key string
	SceSize_le vshmainArgsSize;  // Size of the vshmain-specific arg buffer
	u32_le vshmainArgs;          // Pointer to the vshmain-specific arg buffer
	u32_le configFilep;          // Pointer to a config file path string
	u32_le unknownString;
	u32_le flags;
	u32_le extArgs;
	u32_le extArgp;
	u32_le opt11;
};

void __KernelInit();
void __KernelShutdown();
void __KernelDoState(PointerWrap &p);
bool __KernelIsRunning();
bool __KernelLoadExec(const char *filename, SceKernelLoadExecParam *param);

// These HLE functions are declared here to be included in tables that are in other files.

int sceKernelLoadExec(const char *filename, u32 paramPtr);

void sceKernelExitGameWithStatus();

u32 sceKernelRegisterKprintfHandler();
int sceKernelRegisterDefaultExceptionHandler();

u32 sceKernelFindModuleByName(const char *name);

void sceKernelSetGPO(u32 ledAddr);
u32 sceKernelGetGPI();
int sceKernelDcacheInvalidateRange(u32 addr, int size);
int sceKernelDcacheWritebackAll();
int sceKernelDcacheWritebackRange(u32 addr, int size);
int sceKernelDcacheWritebackInvalidateRange(u32 addr, int size);
int sceKernelDcacheWritebackInvalidateAll();
int sceKernelGetThreadStackFreeSize(SceUID threadID);
u32 sceKernelIcacheInvalidateAll();
u32 sceKernelIcacheClearAll();
int sceKernelIcacheInvalidateRange(u32 addr, int size);

extern u32 registeredExitCbId;

extern u32 g_GPOBits;
extern u32 g_GPIBits;

void Register_ThreadManForUser();
void Register_ThreadManForKernel();
void Register_LoadExecForUser();
void Register_LoadExecForKernel();
void Register_UtilsForKernel();

// returns nullptr if not found.
const char *KernelErrorToString(u32 err);
