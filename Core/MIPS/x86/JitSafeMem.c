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


#include <retro_posix_source.h>
#include "ppsspp_config.h"
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)

#include "Common/ABI.h"
#include "Common/Thunk.h"
#include "Core/Config.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/JitSafeMem.h"
#include "Core/MIPS/x86/RegCache.h"

safe_mem_funcs_t safe_mem;

static code_space_t space;

/* An address of the guest */
static OpArg at(u32 address)
{
#ifdef MASKED_PSP_MEMORY
	address &= MEMVIEW32_MASK;
#endif
#if PPSSPP_ARCH(32BIT)
	return M(g_memBase + address);
#else
	return MDisp(MEMBASEREG, (int)address);
#endif
}

/* The same in a register */
static OpArg at_reg(X64Reg reg, int offset)
{
#if PPSSPP_ARCH(32BIT)
	return MDisp(reg, (int)((u32)(uintptr_t)g_memBase + (u32)offset));
#else
	return MComplex(MEMBASEREG, reg, SCALE_1, offset);
#endif
}

void safe_mem_init(safe_mem_t *mem, int raddr, s32 offset, u32 align_mask)
{
	mem->raddr       = raddr;
	mem->offset      = offset;
	mem->size        = 0;
	mem->align_mask  = align_mask;
	mem->is_imm      = gpr_is_imm(raddr);
	/* Without the bit for the kernel's memory, which would make it a negative offset */
	mem->iaddr       = mem->is_imm ? (gpr_get_imm(raddr) + (u32)offset) & 0x7FFFFFFF : 0;
	mem->fast        = g_Config.bFastMemory || raddr == MIPS_REG_SP;
	mem->needs_check = false;
	mem->needs_skip  = false;
	mem->xaddr       = EAX;
	mem->safe        = NULL;

	/* If the register is used again soon it's better to have it in one of the CPU's. */
	if (!mem->is_imm && mips_is_register_used(raddr, x86_js.compilerPC + 4, 3))
		gpr_map(raddr, true, false);
}

static bool imm_is_valid(const safe_mem_t *mem)
{
	return IsValidAddress(mem->iaddr) && IsValidAddress(mem->iaddr + mem->size - 1);
}

/* Which register the address is in, and whether it's in range */
static OpArg prepare(safe_mem_t *mem)
{
	bool needs_temp = mem->align_mask != 0xFFFFFFFF;

#ifdef MASKED_PSP_MEMORY
	needs_temp = needs_temp || mem->fast;
#endif
	if (op_is_reg(gpr_R(mem->raddr)) && !needs_temp)
		mem->xaddr = gpr_RX(mem->raddr);
	else
	{
		MOV(32, R(EAX), gpr_R(mem->raddr));
		mem->xaddr = EAX;
	}

	if (!mem->fast)
	{
		/* Is it in physical ram? */
		CMP(32, R(mem->xaddr), Imm32(PSP_GetKernelMemoryBase() - mem->offset));
		mem->too_low = J_CC(CC_B, false);
		CMP(32, R(mem->xaddr), Imm32(PSP_GetUserMemoryEnd() - mem->offset - (mem->size - 1)));
		mem->too_high = J_CC(CC_AE, false);
		/* The scratchpad jumps back here. */
		mem->safe = code_ptr;
	}
#ifdef MASKED_PSP_MEMORY
	else
		AND(32, R(EAX), Imm32(MEMVIEW32_MASK));
#endif

	/* TODO: This could be more optimal, but the common case is that we want xaddr not to include the offset. */
	if (mem->align_mask != 0xFFFFFFFF)
	{
		ADD(32, R(mem->xaddr), Imm32((u32)mem->offset));
		AND(32, R(mem->xaddr), Imm32(mem->align_mask));
		SUB(32, R(mem->xaddr), Imm32((u32)mem->offset));
	}
	return at_reg(mem->xaddr, mem->offset);
}

bool safe_mem_read(safe_mem_t *mem, OpArg *src, int size)
{
	mem->size = size;
	if (!mem->is_imm)
		*src = prepare(mem);
	else if (imm_is_valid(mem))
		*src = at(mem->iaddr & mem->align_mask);
	else
		return false;
	return true;
}

bool safe_mem_write(safe_mem_t *mem, OpArg *dest, int size)
{
	return safe_mem_read(mem, dest, size);
}

OpArg safe_mem_next(const safe_mem_t *mem, int suboffset)
{
	if (mem->is_imm)
		return at((mem->iaddr + suboffset) & mem->align_mask);
	return at_reg(mem->xaddr, mem->offset + suboffset);
}

static void prepare_slow(safe_mem_t *mem)
{
	FixupBranch too_low;

	/* Over the fast one, which was written just now */
	mem->skip       = J(true);
	mem->needs_skip = true;
	SetJumpTarget(mem->too_low);
	SetJumpTarget(mem->too_high);

	/* Might also be the scratchpad. */
	CMP(32, R(mem->xaddr), Imm32(PSP_GetScratchpadMemoryBase() - mem->offset));
	too_low = J_CC(CC_B, false);
	CMP(32, R(mem->xaddr), Imm32(PSP_GetScratchpadMemoryEnd() - mem->offset - (mem->size - 1)));
	J_CC_TO(CC_B, mem->safe, false);
	SetJumpTarget(too_low);
}

/* The address to eax */
static void slow_address(const safe_mem_t *mem, int suboffset)
{
	if (mem->is_imm)
		MOV(32, R(EAX), Imm32((mem->iaddr + suboffset) & mem->align_mask));
	else
	{
		LEA(32, EAX, MDisp(mem->xaddr, mem->offset + suboffset));
		if (mem->align_mask != 0xFFFFFFFF)
			AND(32, R(EAX), Imm32(mem->align_mask));
	}
}

static void call_slow(const u8 *func)
{
	if (!g_Config.bIgnoreBadMemAccess)
		MOV(32, MIPSSTATE_VAR(pc), Imm32(x86_js.compilerPC));
	if (CanCALLDirect(func))
		CALL(func);
	else
	{
		/* No register can be flushed safely here. It shouldn't be normal. */
#if PPSSPP_ARCH(32BIT)
		const int align = 16 - 4;
#else
		const int align = 8;
#endif

		PUSH(RCX);
		SUB(PTRBITS, R(RSP), Imm8(align));
		MOV(PTRBITS, R(RCX), ImmPtr(func));
		CALLptr(R(RCX));
		ADD(PTRBITS, R(RSP), Imm8(align));
		POP(RCX);
	}
}

bool safe_mem_prepare_slow_write(safe_mem_t *mem)
{
	if (mem->fast)
		return false;
	if (mem->is_imm)
		return !imm_is_valid(mem);
	prepare_slow(mem);
	return true;
}

void safe_mem_slow_write(safe_mem_t *mem, const u8 *func, OpArg src, int suboffset)
{
	slow_address(mem, suboffset);
#if PPSSPP_ARCH(32BIT)
	PUSH(EDX);
#endif
	if (!op_is_this_reg(src, EDX))
		MOV(32, R(EDX), src);
	call_slow(func);
#if PPSSPP_ARCH(32BIT)
	POP(EDX);
#endif
	mem->needs_check = true;
}

bool safe_mem_slow_read(safe_mem_t *mem, const u8 *func)
{
	if (mem->fast)
		return false;
	if (mem->is_imm)
	{
		if (imm_is_valid(mem))
			return false;
	}
	else
		prepare_slow(mem);
	slow_address(mem, 0);
	call_slow(func);
	mem->needs_check = true;
	return true;
}

void safe_mem_next_slow_read(safe_mem_t *mem, const u8 *func, int suboffset)
{
	/* The first was read by safe_mem_slow_read. */
	if (suboffset != 0)
	{
		slow_address(mem, suboffset);
		call_slow(func);
	}
}

void safe_mem_finish(safe_mem_t *mem)
{
	/* The slow ones may have changed the core state. */
	if (mem->needs_check && !g_Config.bIgnoreBadMemAccess)
		x86_js.afterOp |= JIT_AFTER_CORE_STATE;
	if (mem->needs_skip)
		SetJumpTarget(mem->skip);
}

/* What isn't in one of the ranges goes on after this, what is, where the branches say. */
static void check_direct(FixupBranch direct[3])
{
	FixupBranch above[3];
	int i;

	/* Without the bits for the cache and the kernel */
	AND(32, R(EAX), Imm32(0x3FFFFFFF));

	/* From the highest on, so each end is a start for the next */
	CMP(32, R(EAX), Imm32(PSP_GetUserMemoryEnd()));
	above[0] = J_CC(CC_AE, false);
	CMP(32, R(EAX), Imm32(PSP_GetKernelMemoryBase()));
	direct[0] = J_CC(CC_AE, false);
	CMP(32, R(EAX), Imm32(PSP_GetVidMemEnd()));
	above[1] = J_CC(CC_AE, false);
	CMP(32, R(EAX), Imm32(PSP_GetVidMemBase()));
	direct[1] = J_CC(CC_AE, false);
	CMP(32, R(EAX), Imm32(PSP_GetScratchpadMemoryEnd()));
	above[2] = J_CC(CC_AE, false);
	CMP(32, R(EAX), Imm32(PSP_GetScratchpadMemoryBase()));
	direct[2] = J_CC(CC_AE, false);
	for (i = 0; i < 3; i++)
		SetJumpTarget(above[i]);
}

/* These were called, so the stack isn't aligned. */
static const u8 *write_read_func(int bits, const void *slow)
{
	const u8 *const start = code_ptr;
	FixupBranch direct[3];
	int i;

	check_direct(direct);
#if PPSSPP_ARCH(32BIT)
	SUB(32, R(ESP), Imm8(16 - 4));
	ABI_CallFunctionA(thunk_of(slow, 1), R(EAX));
	ADD(32, R(ESP), Imm8(16 - 4));
#else
	SUB(64, R(RSP), Imm8(0x28));
	ABI_CallFunctionA(thunk_of(slow, 1), R(EAX));
	ADD(64, R(RSP), Imm8(0x28));
#endif
	RET();

	for (i = 0; i < 3; i++)
		SetJumpTarget(direct[i]);
	MOVZX(32, bits, EAX, at_reg(EAX, 0));
	RET();
	return start;
}

static const u8 *write_write_func(int bits, const void *slow)
{
	const u8 *const start = code_ptr;
	FixupBranch direct[3];
	int i;

	check_direct(direct);
#if PPSSPP_ARCH(32BIT)
	/* edx is on the stack too. */
	SUB(32, R(ESP), Imm8(16 - 4 - 4));
	ABI_CallFunctionAA(thunk_of(slow, 2), R(EDX), R(EAX));
	ADD(32, R(ESP), Imm8(16 - 4 - 4));
#else
	SUB(64, R(RSP), Imm8(0x28));
	ABI_CallFunctionAA(thunk_of(slow, 2), R(EDX), R(EAX));
	ADD(64, R(RSP), Imm8(0x28));
#endif
	RET();

	for (i = 0; i < 3; i++)
		SetJumpTarget(direct[i]);
	MOV(bits, at_reg(EAX, 0), R(EDX));
	RET();
	return start;
}

void safe_mem_funcs_init(void)
{
	if (!code_space_alloc(&space, 512 * 1024))
		return;
	code_space_begin(&space, 1024);
	safe_mem.read_u32  = write_read_func(32, FN(ReadOrException_U32));
	safe_mem.read_u16  = write_read_func(16, FN(ReadOrException_U16));
	safe_mem.read_u8   = write_read_func(8, FN(ReadOrException_U8));
	safe_mem.write_u32 = write_write_func(32, FN(WriteOrException_U32));
	safe_mem.write_u16 = write_write_func(16, FN(WriteOrException_U16));
	safe_mem.write_u8  = write_write_func(8, FN(WriteOrException_U8));
	code_space_end(&space);
}

void safe_mem_funcs_free(void)
{
	code_space_free(&space);
}

bool safe_mem_funcs_have(const void *ptr)
{
	return code_space_has(&space, ptr);
}

#endif
