/* Copyright (C) 2003 Dolphin Project.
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
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */


/* Calls of C functions from code that x64Emitter.h writes */

#ifndef COMMON_ABI_H
#define COMMON_ABI_H

#include "Common/x64Emitter.h"

/* Where the parameters go. On 32-bit they are on the stack. */
#if PPSSPP_ARCH(X86)
#define ABI_PARAM1 RCX
#define ABI_PARAM2 RDX
#define ABI_XMM_REGS 8
#else
#define ABI_XMM_REGS 16
#ifdef _WIN32
#define ABI_PARAM1 RCX
#define ABI_PARAM2 RDX
#define ABI_PARAM3 R8
#define ABI_PARAM4 R9
#else
#define ABI_PARAM1 RDI
#define ABI_PARAM2 RSI
#define ABI_PARAM3 RDX
#define ABI_PARAM4 RCX
#define ABI_PARAM5 R8
#define ABI_PARAM6 R9
#endif
#endif

/* ISO C has no cast of a function to a pointer. */
#define FN(func) ((const void *)(uintptr_t)(func))

#ifdef __cplusplus
extern "C" {
#endif

/* They align the stack where that's needed, and clobber eax. The parameters are of 32 bits: C is a constant,
 * A an operand, and P a pointer. */
void ABI_CallFunction(const void *func);
void ABI_CallFunctionC(const void *func, u32 param1);
void ABI_CallFunctionCC(const void *func, u32 param1, u32 param2);
void ABI_CallFunctionP(const void *func, const void *param1);
void ABI_CallFunctionA(const void *func, OpArg arg1);
void ABI_CallFunctionAC(const void *func, OpArg arg1, u32 param2);
void ABI_CallFunctionAA(const void *func, OpArg arg1, OpArg arg2);

/* Around code that does with the registers what it likes, such as the dispatcher */
void ABI_PushAllCalleeSavedRegsAndAdjustStack(void);
void ABI_PopAllCalleeSavedRegsAndAdjustStack(void);

unsigned int ABI_GetAlignedFrameSize(unsigned int frameSize);
void ABI_AlignStack(unsigned int frameSize);
void ABI_RestoreStack(unsigned int frameSize);

#ifdef __cplusplus
}
#endif

#endif
