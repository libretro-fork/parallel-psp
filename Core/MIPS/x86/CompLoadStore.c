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

#include "Common/LogC.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/JitSafeMem.h"
#include "Core/MIPS/x86/RegCache.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _IMM16 (s16)(op & 0xFFFF)

/* Leaves it to the interpreter */
#define DISABLE \
	{ \
		COMP_GENERIC(op); \
		return; \
	}

static void CompITypeMemRead(u32 op, u32 bits, x64_extend_t mov, const u8 *safeFunc)
{
	int offset = _IMM16;
	int rt = _RT;
	int rs = _RS;
	safe_mem_t safe;
	OpArg src;

	gpr_lock(rt, rs, MIPS_REG_INVALID);
	gpr_map(rt, rt == rs, true);

	safe_mem_init(&safe, rs, offset, 0xFFFFFFFF);
	if (safe_mem_read(&safe, &src, bits / 8))
		mov(32, bits, gpr_RX(rt), src);
	if (safe_mem_slow_read(&safe, safeFunc))
		mov(32, bits, gpr_RX(rt), R(EAX));
	safe_mem_finish(&safe);

	gpr_unlock_all();
}

/* A constant of no more bits than are written */
static OpArg DowncastImm(OpArg in, int bits)
{
	if (op_is_imm(in) && op_imm_bits(in) > bits)
		in.scale = bits == 8 ? SCALE_IMM8 : bits == 16 ? SCALE_IMM16 : SCALE_IMM32;
	return in;
}

static void CompITypeMemWrite(u32 op, u32 bits, const u8 *safeFunc, bool makeRTWritable)
{
	int offset = _IMM16;
	int rt = _RT;
	int rs = _RS;
	bool needSwap;
	safe_mem_t safe;
	OpArg dest;

	gpr_lock(rt, rs, MIPS_REG_INVALID);

	if (rt == MIPS_REG_ZERO || op_is_imm(gpr_R(rt)))
	{
		if (makeRTWritable)
			gpr_map(rt, true, true);
		/* NOTICE_LOG(LOG_JIT, "%d-bit Imm at %08x : %08x", bits, x86_js.blockStart, (u32)gpr_R(rt).GetImmValue()); */
	}
	else
		gpr_map(rt, true, false);

#if PPSSPP_ARCH(X86)
	/* We use EDX so we can have DL for 8-bit ops. */
	needSwap = bits == 8 && !op_is_this_reg(gpr_R(rt), EDX) && !op_is_this_reg(gpr_R(rt), ECX);
	if (needSwap)
		gpr_flush_lock_x(EDX, INVALID_REG);
#else
	needSwap = false;
#endif

	safe_mem_init(&safe, rs, offset, 0xFFFFFFFF);
	if (safe_mem_write(&safe, &dest, bits / 8))
	{
		if (needSwap)
		{
			MOV(32, R(EDX), gpr_R(rt));
			MOV(bits, dest, R(EDX));
		}
		else
		{
			if (rt == MIPS_REG_ZERO)
			{
				switch (bits)
				{
				case 8: MOV(8, dest, Imm8(0)); break;
				case 16: MOV(16, dest, Imm16(0)); break;
				case 32: MOV(32, dest, Imm32(0)); break;
				}
			}
			else
			{
				/* The downcast is needed so we don't try to generate a 8-bit write with a 32-bit imm
				 * (that might have been generated from an li instruction) which is illegal. */
				MOV(bits, dest, DowncastImm(gpr_R(rt), bits));
			}
		}
	}
	if (safe_mem_prepare_slow_write(&safe))
		safe_mem_slow_write(&safe, safeFunc, gpr_R(rt), 0);
	safe_mem_finish(&safe);

	if (needSwap)
		gpr_unlock_all_x();
	gpr_unlock_all();
}

static void CompITypeMemUnpairedLRInner(u32 op, X64Reg shiftReg)
{
	int o = op >> 26;
	int rt = _RT;

	/* Make sure we have the shift for the target in ECX. */
	if (shiftReg != ECX)
		MOV(32, R(ECX), R(shiftReg));

	/* Now use that shift (left on target, right on source.) */
	switch (o)
	{
	case 34: /* lwl */
		MOV(32, R(EDX), Imm32(0x00ffffff));
		SHR(32, R(EDX), R(CL));
		AND(32, gpr_R(rt), R(EDX));
		break;

	case 38: /* lwr */
		SHR(32, R(EAX), R(CL));
		break;

	case 42: /* swl */
		MOV(32, R(EDX), Imm32(0xffffff00));
		SHL(32, R(EDX), R(CL));
		AND(32, R(EAX), R(EDX));
		break;

	case 46: /* swr */
		MOV(32, R(EDX), gpr_R(rt));
		SHL(32, R(EDX), R(CL));
		/* EDX is already the target value to write, but may be overwritten below.  Save it. */
		PUSH(EDX);
		break;

	default:
		break;
	}

	/* Flip ECX around from 3 bytes / 24 bits. */
	if (shiftReg == ECX)
	{
		MOV(32, R(EDX), Imm32(24));
		SUB(32, R(EDX), R(ECX));
		MOV(32, R(ECX), R(EDX));
	}
	else
	{
		MOV(32, R(ECX), Imm32(24));
		SUB(32, R(ECX), R(shiftReg));
	}

	/* Use the flipped shift (left on source, right on target) and write target. */
	switch (o)
	{
	case 34: /* lwl */
		SHL(32, R(EAX), R(CL));

		OR(32, gpr_R(rt), R(EAX));
		break;

	case 38: /* lwr */
		MOV(32, R(EDX), Imm32(0xffffff00));
		SHL(32, R(EDX), R(CL));
		AND(32, gpr_R(rt), R(EDX));

		OR(32, gpr_R(rt), R(EAX));
		break;

	case 42: /* swl */
		MOV(32, R(EDX), gpr_R(rt));
		SHR(32, R(EDX), R(CL));

		OR(32, R(EDX), R(EAX));
		break;

	case 46: /* swr */
		MOV(32, R(EDX), Imm32(0x00ffffff));
		SHR(32, R(EDX), R(CL));
		AND(32, R(EAX), R(EDX));

		/* This is the target value we saved earlier. */
		POP(EDX);
		OR(32, R(EDX), R(EAX));
		break;

	default:
		break;
	}
}

static void CompITypeMemUnpairedLR(u32 op, bool isStore)
{
	int offset = _IMM16;
	int rt = _RT;
	int rs = _RS;

	X64Reg shiftReg = ECX;

	gpr_flush_lock_x(ECX, EDX);
#if PPSSPP_ARCH(AMD64)
	/* On x64, we need ECX for CL, but it's also the first arg and gets lost.  Annoying. */
	gpr_flush_lock_x(R9, INVALID_REG);
	shiftReg = R9;
#endif

	gpr_lock(rt, rs, MIPS_REG_INVALID);
	gpr_map(rt, true, !isStore);

	/* Grab the offset from alignment for shifting (<< 3 for bytes -> bits.) */
	MOV(32, R(shiftReg), gpr_R(rs));
	ADD(32, R(shiftReg), Imm32(offset));
	AND(32, R(shiftReg), Imm32(3));
	SHL(32, R(shiftReg), Imm8(3));

	{
		safe_mem_t safe;
		OpArg src;

		safe_mem_init(&safe, rs, offset, ~3U);
		if (safe_mem_read(&safe, &src, 4))
		{
			if (!op_is_this_reg(src, EAX))
				MOV(32, R(EAX), src);

			CompITypeMemUnpairedLRInner(op, shiftReg);
		}
		if (safe_mem_slow_read(&safe, safe_mem.read_u32))
			CompITypeMemUnpairedLRInner(op, shiftReg);
		safe_mem_finish(&safe);
	}

	/* For store ops, write EDX back to memory. */
	if (isStore)
	{
		safe_mem_t safe;
		OpArg dest;

		safe_mem_init(&safe, rs, offset, ~3U);
		if (safe_mem_write(&safe, &dest, 4))
			MOV(32, dest, R(EDX));
		if (safe_mem_prepare_slow_write(&safe))
			safe_mem_slow_write(&safe, safe_mem.write_u32, R(EDX), 0);
		safe_mem_finish(&safe);
	}

	gpr_unlock_all();
	gpr_unlock_all_x();
}

void x86_comp_ITypeMem(void *jit, u32 op)
{
	int offset, rt, o;

	if (x86_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only.
		 * NOTE: This should be done before the $zr check in case there are reads with side effects. */
		DISABLE;
	}

	offset = _IMM16;
	rt = _RT;
	o = op >> 26;
	if (((op >> 29) & 1) == 0 && rt == MIPS_REG_ZERO)
	{
		/* Don't load anything into $zr */
		return;
	}

	switch (o)
	{
	case 37: /* lhu: R(rt) = ReadMem16(addr) */
		CompITypeMemRead(op, 16, MOVZX, safe_mem.read_u16);
		break;

	case 36: /* lbu: R(rt) = ReadMem8 (addr) */
		CompITypeMemRead(op, 8, MOVZX, safe_mem.read_u8);
		break;

	case 35: /* lw: R(rt) = ReadMem32(addr) */
		CompITypeMemRead(op, 32, MOVZX, safe_mem.read_u32);
		break;

	case 32: /* lb: R(rt) = SignExtend8ToU32 (ReadMem8 (addr)) */
		CompITypeMemRead(op, 8, MOVSX, safe_mem.read_u8);
		break;

	case 33: /* lh: R(rt) = SignExtend16ToU32(ReadMem16(addr)) */
		CompITypeMemRead(op, 16, MOVSX, safe_mem.read_u16);
		break;

	case 40: /* sb: WriteMem8 (addr, R(rt)) */
		CompITypeMemWrite(op, 8, safe_mem.write_u8, false);
		break;

	case 41: /* sh: WriteMem16(addr, R(rt)) */
		CompITypeMemWrite(op, 16, safe_mem.write_u16, false);
		break;

	case 43: /* sw: WriteMem32(addr, R(rt)) */
		CompITypeMemWrite(op, 32, safe_mem.write_u32, false);
		break;

	case 34: /* lwl */
	{
		u32 nextOp = mips_instruction_at(x86_js.compilerPC + 4, false);
		/* Looking for lwr rd, offset-3(rs) which makes a pair. */
		u32 desiredOp = ((op & 0xFFFF0000) + (4 << 26)) + (offset - 3);

		if (!x86_js.inDelaySlot && nextOp == desiredOp)
		{
			x86_eat_instruction(nextOp);
			/* nextOp has the correct address. */
			CompITypeMemRead(nextOp, 32, MOVZX, safe_mem.read_u32);
		}
		else
			CompITypeMemUnpairedLR(op, false);
	}
	break;

	case 38: /* lwr */
	{
		u32 nextOp = mips_instruction_at(x86_js.compilerPC + 4, false);
		/* Looking for lwl rd, offset+3(rs) which makes a pair. */
		u32 desiredOp = ((op & 0xFFFF0000) - (4 << 26)) + (offset + 3);

		if (!x86_js.inDelaySlot && nextOp == desiredOp)
		{
			x86_eat_instruction(nextOp);
			/* op has the correct address. */
			CompITypeMemRead(op, 32, MOVZX, safe_mem.read_u32);
		}
		else
			CompITypeMemUnpairedLR(op, false);
	}
	break;

	case 42: /* swl */
	{
		u32 nextOp = mips_instruction_at(x86_js.compilerPC + 4, false);
		/* Looking for swr rd, offset-3(rs) which makes a pair. */
		u32 desiredOp = ((op & 0xFFFF0000) + (4 << 26)) + (offset - 3);

		if (!x86_js.inDelaySlot && nextOp == desiredOp)
		{
			x86_eat_instruction(nextOp);
			/* nextOp has the correct address. */
			CompITypeMemWrite(nextOp, 32, safe_mem.write_u32, false);
		}
		else
			CompITypeMemUnpairedLR(op, true);
	}
	break;

	case 46: /* swr */
	{
		u32 nextOp = mips_instruction_at(x86_js.compilerPC + 4, false);
		/* Looking for swl rd, offset+3(rs) which makes a pair. */
		u32 desiredOp = ((op & 0xFFFF0000) - (4 << 26)) + (offset + 3);

		if (!x86_js.inDelaySlot && nextOp == desiredOp)
		{
			x86_eat_instruction(nextOp);
			/* op has the correct address. */
			CompITypeMemWrite(op, 32, safe_mem.write_u32, false);
		}
		else
			CompITypeMemUnpairedLR(op, true);
	}
	break;

	default:
		COMP_GENERIC(op);
		return;
	}
}

void x86_comp_StoreSync(void *jit, u32 op)
{
	int rt, rs;
	FixupBranch skipStore, finish;

	if (x86_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only. */
		DISABLE;
	}

	rt = _RT;
	rs = _RS;
	/* Note: still does something even if loading to zero. */

	switch (op >> 26)
	{
	case 48: /* ll */
		CompITypeMemRead(op, 32, MOVZX, safe_mem.read_u32);
		MOV(8, MDisp(CTXREG, -128 + offsetof(MIPSState, llBit)), Imm8(1));
		break;

	case 56: /* sc */
		/* Map before the jump in case any regs spill.  Unlock happens inside CompITypeMemWrite.
		 * This is not a very common op, but it's in jit so memory breakpoints can trip. */
		gpr_lock(rt, rs, MIPS_REG_INVALID);
		gpr_map(rt, true, true);
		gpr_map(rs, true, false);

		CMP(8, MDisp(CTXREG, -128 + offsetof(MIPSState, llBit)), Imm8(1));
		skipStore = J_CC(CC_NE, false);

		CompITypeMemWrite(op, 32, safe_mem.write_u32, true);
		if (rt != MIPS_REG_ZERO)
			MOV(32, gpr_R(rt), Imm32(1));
		finish = J(false);

		SetJumpTarget(skipStore);
		if (rt != MIPS_REG_ZERO)
			MOV(32, gpr_R(rt), Imm32(0));
		SetJumpTarget(finish);
		break;

	default:
		DISABLE;
	}
}

void x86_comp_Cache(void *jit, u32 op)
{
	int func = (op >> 16) & 0x1F;

	/* See Int_Cache for the definitions. */
	switch (func)
	{
	case 24: break;
	case 25: break;
	case 27: break;
	case 30: break;
	default:
		/* Fall back to the interpreter. */
		DISABLE;
	}
}

#endif
