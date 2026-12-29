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


#include <retro_posix_source.h>
#include "ppsspp_config.h"
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)

#include "Common/ABI.h"

#if PPSSPP_ARCH(X86)

/* Everything is on the stack, the first parameter last. */
void ABI_CallFunction(const void *func)
{
	ABI_AlignStack(0);
	CALL(func);
	ABI_RestoreStack(0);
}

void ABI_CallFunctionA(const void *func, OpArg arg1)
{
	ABI_AlignStack(1 * 4);
	PUSH_OP(32, arg1);
	CALL(func);
	ABI_RestoreStack(1 * 4);
}

void ABI_CallFunctionAA(const void *func, OpArg arg1, OpArg arg2)
{
	ABI_AlignStack(2 * 4);
	PUSH_OP(32, arg2);
	PUSH_OP(32, arg1);
	CALL(func);
	ABI_RestoreStack(2 * 4);
}

void ABI_CallFunctionC(const void *func, u32 param1) { ABI_CallFunctionA(func, Imm32(param1)); }
void ABI_CallFunctionP(const void *func, const void *param1) { ABI_CallFunctionA(func, ImmPtr(param1)); }

void ABI_PushAllCalleeSavedRegsAndAdjustStack(void)
{
	/* 16 bytes, so it stays aligned */
	PUSH(EBP);
	PUSH(EBX);
	PUSH(ESI);
	PUSH(EDI);
}

void ABI_PopAllCalleeSavedRegsAndAdjustStack(void)
{
	POP(EDI);
	POP(ESI);
	POP(EBX);
	POP(EBP);
}

/* With the return address. macOS and GCC want 16 bytes before every call, MSVC does not. */
unsigned int ABI_GetAlignedFrameSize(unsigned int frameSize)
{
#ifdef __GNUC__
	return (frameSize + 4 + 15) & ~15U;
#else
	return (frameSize + 4 + 3) & ~3U;
#endif
}

void ABI_AlignStack(unsigned int frameSize)
{
	const unsigned int fill = ABI_GetAlignedFrameSize(frameSize) - (frameSize + 4);

	if (fill != 0)
		SUB(32, R(ESP), Imm8(fill));
}

void ABI_RestoreStack(unsigned int frameSize)
{
	/* The return takes its address with it. */
	const unsigned int size = ABI_GetAlignedFrameSize(frameSize) - 4;

	if (size != 0)
		ADD(32, R(ESP), Imm8(size));
}

#else

void ABI_CallFunction(const void *func)
{
	if (CanCALLDirect(func))
		CALL(func);
	else
	{
		MOV(64, R(RAX), ImmPtr(func));
		CALLptr(R(RAX));
	}
}

void ABI_CallFunctionC(const void *func, u32 param1)
{
	MOV(32, R(ABI_PARAM1), Imm32(param1));
	ABI_CallFunction(func);
}

void ABI_CallFunctionP(const void *func, const void *param1)
{
	MOV(64, R(ABI_PARAM1), ImmPtr(param1));
	ABI_CallFunction(func);
}

void ABI_CallFunctionA(const void *func, OpArg arg1)
{
	if (!op_is_this_reg(arg1, ABI_PARAM1))
		MOV(32, R(ABI_PARAM1), arg1);
	ABI_CallFunction(func);
}

/* Neither is the other's register: those of the parameters aren't allocated. */
void ABI_CallFunctionAA(const void *func, OpArg arg1, OpArg arg2)
{
	if (!op_is_this_reg(arg1, ABI_PARAM1))
		MOV(32, R(ABI_PARAM1), arg1);
	if (!op_is_this_reg(arg2, ABI_PARAM2))
		MOV(32, R(ABI_PARAM2), arg2);
	ABI_CallFunction(func);
}

unsigned int ABI_GetAlignedFrameSize(unsigned int frameSize)
{
	return frameSize;
}

#ifdef _WIN32

/* XMM6-15 are the callee's to save, here together with the others. */
void ABI_PushAllCalleeSavedRegsAndAdjustStack(void)
{
	int i;

	PUSH(RBX);
	PUSH(RSI);
	PUSH(RDI);
	PUSH(RBP);
	PUSH(R12);
	PUSH(R13);
	PUSH(R14);
	PUSH(R15);
	ABI_AlignStack(0);
	SUB(64, R(RSP), Imm32(16 * 16));
	for (i = 0; i < 16; i++)
		MOVAPS_ST(MDisp(RSP, i * 16), XMM0 + i);
}

void ABI_PopAllCalleeSavedRegsAndAdjustStack(void)
{
	int i;

	for (i = 0; i < 16; i++)
		MOVAPS(XMM0 + i, MDisp(RSP, i * 16));
	ADD(64, R(RSP), Imm32(16 * 16));
	ABI_RestoreStack(0);
	POP(R15);
	POP(R14);
	POP(R13);
	POP(R12);
	POP(RBP);
	POP(RDI);
	POP(RSI);
	POP(RBX);
}

/* With what the callee may use for its parameters */
#define FRAME_SIZE 0x28

#else

void ABI_PushAllCalleeSavedRegsAndAdjustStack(void)
{
	PUSH(RBX);
	PUSH(RBP);
	PUSH(R12);
	PUSH(R13);
	PUSH(R14);
	PUSH(R15);
	PUSH(R15); /* to align the stack */
}

void ABI_PopAllCalleeSavedRegsAndAdjustStack(void)
{
	POP(R15);
	POP(R15);
	POP(R14);
	POP(R13);
	POP(R12);
	POP(RBP);
	POP(RBX);
}

#define FRAME_SIZE 8

#endif

void ABI_AlignStack(unsigned int frameSize) { SUB(64, R(RSP), Imm8(FRAME_SIZE)); }
void ABI_RestoreStack(unsigned int frameSize) { ADD(64, R(RSP), Imm8(FRAME_SIZE)); }

#endif

void ABI_CallFunctionCC(const void *func, u32 param1, u32 param2) { ABI_CallFunctionAA(func, Imm32(param1), Imm32(param2)); }
void ABI_CallFunctionAC(const void *func, OpArg arg1, u32 param2) { ABI_CallFunctionAA(func, arg1, Imm32(param2)); }

#endif
