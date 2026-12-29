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

#include <retro_miscellaneous.h>
#include "Common/ABI.h"
#include "Common/Thunk.h"

/* There are some 20 of them. */
#define MAX_THUNKS 64

static code_space_t space;
static const u8 *save_regs, *load_regs;
static struct
{
	const void *func;
	const u8 *thunk;
} thunks[MAX_THUNKS];
static int num_thunks;

#if PPSSPP_ARCH(AMD64)

/* The callee preserves the others. LAST_XMM: of those from 2 on. HOME_SIZE: the return address, and on Windows
 * what the callee may use for its parameters, which is lowest */
#ifdef _WIN32
#define LAST_XMM 5
#define HOME_SIZE 0x28
static const X64Reg saved_gprs[] = { RCX, RDX, R8, R9, R10, R11 };
#else
#define LAST_XMM 15
#define HOME_SIZE 8
static const X64Reg saved_gprs[] = { RCX, RDX, R8, R9, R10, R11, RSI, RDI };
#endif

#define MXCSR_AT (HOME_SIZE + (LAST_XMM - 1) * 16)
#define FRAME_SIZE (HOME_SIZE + (((LAST_XMM - 1) * 16 + 8 + (int)ARRAY_SIZE(saved_gprs) * 8 + 15) & ~15))

#else

static CODE_ALIGNED16(u8, saved_xmms[8 * 16]);
static u32 saved_ecx, saved_edx, saved_mxcsr;

#endif

void thunks_init(void)
{
	int i;

	num_thunks = 0;
	if (!code_space_alloc(&space, 1024 * 1024))
		return;
	code_space_begin(&space, 512);
#if PPSSPP_ARCH(AMD64)
	save_regs = code_ptr;
	for (i = 2; i <= LAST_XMM; i++)
		MOVAPS_ST(MDisp(RSP, HOME_SIZE + (i - 2) * 16), XMM0 + i);
	STMXCSR(MDisp(RSP, MXCSR_AT));
	for (i = 0; i < (int)ARRAY_SIZE(saved_gprs); i++)
		MOV(64, MDisp(RSP, MXCSR_AT + 8 + i * 8), R(saved_gprs[i]));
	RET();

	load_regs = code_ptr;
	for (i = 2; i <= LAST_XMM; i++)
		MOVAPS(XMM0 + i, MDisp(RSP, HOME_SIZE + (i - 2) * 16));
	LDMXCSR(MDisp(RSP, MXCSR_AT));
	for (i = 0; i < (int)ARRAY_SIZE(saved_gprs); i++)
		MOV(64, R(saved_gprs[i]), MDisp(RSP, MXCSR_AT + 8 + i * 8));
	RET();
#else
	save_regs = code_ptr;
	for (i = 2; i < 8; i++)
		MOVAPS_ST(M(saved_xmms + i * 16), XMM0 + i);
	STMXCSR(M(&saved_mxcsr));
	MOV(32, M(&saved_ecx), R(ECX));
	MOV(32, M(&saved_edx), R(EDX));
	RET();

	load_regs = code_ptr;
	LDMXCSR(M(&saved_mxcsr));
	for (i = 2; i < 8; i++)
		MOVAPS(XMM0 + i, M(saved_xmms + i * 16));
	MOV(32, R(ECX), M(&saved_ecx));
	MOV(32, R(EDX), M(&saved_edx));
	RET();
#endif
	code_space_end(&space);
}

void thunks_free(void)
{
	code_space_free(&space);
	num_thunks = 0;
}

bool thunks_have(const void *ptr)
{
	return code_space_has(&space, ptr);
}

const void *thunk_of(const void *func, int num_params)
{
	const u8 *thunk;
	int i;

	for (i = 0; i < num_thunks; i++)
	{
		if (thunks[i].func == func)
			return thunks[i].thunk;
	}

	code_space_begin(&space, 128);
	thunk = code_ptr;
#if PPSSPP_ARCH(AMD64)
	SUB(64, R(RSP), Imm32(FRAME_SIZE));
	ABI_CallFunction(save_regs);
	ABI_CallFunction(func);
	ABI_CallFunction(load_regs);
	ADD(64, R(RSP), Imm32(FRAME_SIZE));
#else
	CALL(save_regs);
	/* The parameters are in the frame before this one, so they are pushed again. */
	ABI_AlignStack(num_params * 4);
	for (i = 0; i < num_params; i++)
		PUSH_OP(32, MDisp(ESP, ABI_GetAlignedFrameSize(num_params * 4) - 4));
	CALL(func);
	ABI_RestoreStack(num_params * 4);
	CALL(load_regs);
#endif
	RET();
	code_space_end(&space);

	if (num_thunks < MAX_THUNKS)
	{
		thunks[num_thunks].func  = func;
		thunks[num_thunks].thunk = thunk;
		num_thunks++;
	}
	return thunk;
}

#endif
