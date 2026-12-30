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
#if PPSSPP_ARCH(ARM)

#include "Core/ConfigC.h"
#include "Core/MIPS/ARM/ArmJit.h"
#include "Core/MIPS/ARM/ArmRegCache.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/MIPSTables.h"
#include "Core/MemMapC.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)

#define DISABLE \
	{ \
		COMP_GENERIC(op); \
		return; \
	}

/* &= 0x3FFFFFFF */
static void write_mask(ARMReg dest, ARMReg reg)
{
	BIC(dest, reg, IMM_ROT(0xC0, 4));
}

void arm_effective_address(int rs, s16 offset)
{
	Operand2 op2;
	bool negated;

	if (!offset)
	{
		write_mask(SCRATCH1, gpr_R(rs));
		return;
	}
	if (TryMakeOperand2_AllowNegation(offset, &op2, &negated))
	{
		if (negated)
			SUB(SCRATCH1, gpr_R(rs), op2);
		else
			ADD(SCRATCH1, gpr_R(rs), op2);
	}
	/* Try to avoid using MOVT */
	else if (offset < 0)
	{
		gpr_write_imm(SCRATCH1, (u32)-offset);
		SUB(SCRATCH1, gpr_R(rs), SCRATCH1);
	}
	else
	{
		gpr_write_imm(SCRATCH1, (u32)offset);
		ADD(SCRATCH1, gpr_R(rs), SCRATCH1);
	}
	write_mask(SCRATCH1, SCRATCH1);
}

/* Clears the bit in SCRATCH2 if SCRATCH1 isn't in the range. */
static void write_range_check(u32 start, u32 end, int bit)
{
	CMP(SCRATCH1, AssumeMakeOperand2(start));
	SetCC(CC_LO);
	BIC(SCRATCH2, SCRATCH2, IMM(bit));
	SetCC(CC_HS);
	CMP(SCRATCH1, AssumeMakeOperand2(end));
	BIC(SCRATCH2, SCRATCH2, IMM(bit));
	SetCC(CC_AL);
}

void arm_safe_address(int rs, s16 offset)
{
	arm_effective_address(rs, offset);

	/* There are three valid ranges.  Each one gets a bit. If any is left, the address is OK. */
	MOVI2R(SCRATCH2, 7);
	write_range_check(PSP_GetScratchpadMemoryBase(), PSP_GetScratchpadMemoryEnd(), 1);
	write_range_check(PSP_GetVidMemBase(), PSP_GetVidMemEnd(), 4);
	write_range_check(PSP_GetKernelMemoryBase(), PSP_GetUserMemoryEnd(), 2);
	CMP(SCRATCH2, IMM(0));
}

bool arm_float_address(int rs, s16 offset)
{
	bool check = false;

	if (gpr_is_imm(rs))
	{
		gpr_write_imm(SCRATCH1, ((offset + gpr_get_imm(rs)) & 0x3FFFFFFF) + (u32)(uintptr_t)g_memBase);
		return false;
	}
	gpr_map(rs, 0);
	if (config_fast_memory())
		arm_effective_address(rs, offset);
	else
	{
		arm_safe_address(rs, offset);
		SetCC(CC_NEQ);
		check = true;
	}
	ADD(SCRATCH1, SCRATCH1, MEMBASEREG);
	return check;
}

/* lwl, lwr, swl and swr at an address that is known */
static void load_store_left_right(int what, int rt, u32 addr)
{
	const bool store = what >= 42;
	const int shift  = (addr & 3) * 8;

	/* Need to initialize since this only loads part of the register.
	 * But rs no longer matters (even if rs == rt) since we have the address. */
	gpr_map(rt, store ? 0 : MAP_DIRTY);
	gpr_write_imm(SCRATCH1, addr & ~3U);
	LDR_R(store ? SCRATCH2 : SCRATCH1, MEMBASEREG, SCRATCH1);
	switch (what)
	{
	case 34: /* lwl */
		ANDI2R(gpr_R(rt), gpr_R(rt), 0x00FFFFFF >> shift, SCRATCH2);
		ORR(gpr_R(rt), gpr_R(rt), SHIFT(SCRATCH1, ST_LSL, 24 - shift));
		break;
	case 38: /* lwr */
		ANDI2R(gpr_R(rt), gpr_R(rt), 0xFFFFFF00 << (24 - shift), SCRATCH2);
		ORR(gpr_R(rt), gpr_R(rt), SHIFT(SCRATCH1, ST_LSR, shift));
		break;
	/* These don't need the temporary register, which has the address. */
	case 42: /* swl */
		ANDI2R(SCRATCH2, SCRATCH2, 0xFFFFFF00 << shift, SCRATCH1);
		ORR(SCRATCH2, SCRATCH2, SHIFT(gpr_R(rt), ST_LSR, 24 - shift));
		break;
	case 46: /* swr */
		ANDI2R(SCRATCH2, SCRATCH2, 0x00FFFFFF >> (24 - shift), SCRATCH1);
		ORR(SCRATCH2, SCRATCH2, SHIFT(gpr_R(rt), ST_LSL, shift));
		break;
	}
	if (store)
		STR_R(SCRATCH2, MEMBASEREG, SCRATCH1);
}

/* TODO: Get them from the regcache? */
#define LR_SCRATCH3 JITBASEREG
#define LR_SCRATCH4 CTXREG

static void CompITypeMemLR(u32 op, bool load)
{
	const int offset = (s16)(op & 0xFFFF);
	const int rt = _RT, rs = _RS, o = op >> 26;
	const bool check = !config_fast_memory() && rs != MIPS_REG_SP;
	const u32 saved  = load ? 1U << LR_SCRATCH3 : 1U << LR_SCRATCH3 | 1U << LR_SCRATCH4;
	FixupBranch skip;

	if (!arm_js.inDelaySlot)
	{
		/* Optimisation: Combine to single unaligned load/store */
		const bool left = o == 34 || o == 42;
		const u32 next  = mips_instruction_at(arm_js.compilerPC + 4, false);

		/* Find a matching shift in opposite direction with opposite offset. */
		if (next == (left ? op + (4U << 26) - 3 : op - (4U << 26) + 3))
		{
			arm_eat_instruction(next);
			/* lw, sw */
			arm_comp_ITypeMem(NULL, (load ? 35U : 43U) << 26 | ((left ? next : op) & 0x03FFFFFF));
			return;
		}
	}

	if (gpr_is_imm(rs) && IsValidAddress(offset + gpr_get_imm(rs)))
	{
		load_store_left_right(o, rt, (offset + gpr_get_imm(rs)) & 0x3FFFFFFF);
		return;
	}

	if (load)
		gpr_map_dirty_in(rt, rs, false);
	else
		gpr_map_in_in(rt, rs);

	if (check)
	{
		arm_safe_address(rs, offset);
		skip = B_CC(CC_EQ);
	}
	else
	{
		arm_effective_address(rs, offset);
		skip.ptr = NULL;
	}
	PUSH(saved);

	/* Here's our shift amount. */
	AND(SCRATCH2, SCRATCH1, IMM(3));
	LSL(SCRATCH2, SCRATCH2, 3);

	/* Now align the address for the actual read. */
	BIC(SCRATCH1, SCRATCH1, IMM(3));

	switch (o)
	{
	case 34: /* lwl */
		MOVI2R(LR_SCRATCH3, 0x00ffffff);
		LDR_R(SCRATCH1, MEMBASEREG, SCRATCH1);
		AND(gpr_R(rt), gpr_R(rt), SHIFT_R(LR_SCRATCH3, ST_LSR, SCRATCH2));
		RSB(SCRATCH2, SCRATCH2, IMM(24));
		ORR(gpr_R(rt), gpr_R(rt), SHIFT_R(SCRATCH1, ST_LSL, SCRATCH2));
		break;

	case 38: /* lwr */
		MOVI2R(LR_SCRATCH3, 0xffffff00);
		LDR_R(SCRATCH1, MEMBASEREG, SCRATCH1);
		LSR_R(SCRATCH1, SCRATCH1, SCRATCH2);
		RSB(SCRATCH2, SCRATCH2, IMM(24));
		AND(gpr_R(rt), gpr_R(rt), SHIFT_R(LR_SCRATCH3, ST_LSL, SCRATCH2));
		ORR(gpr_R(rt), gpr_R(rt), SCRATCH1);
		break;

	case 42: /* swl */
		MOVI2R(LR_SCRATCH3, 0xffffff00);
		LDR_R(LR_SCRATCH4, MEMBASEREG, SCRATCH1);
		AND(LR_SCRATCH4, LR_SCRATCH4, SHIFT_R(LR_SCRATCH3, ST_LSL, SCRATCH2));
		RSB(SCRATCH2, SCRATCH2, IMM(24));
		ORR(LR_SCRATCH4, LR_SCRATCH4, SHIFT_R(gpr_R(rt), ST_LSR, SCRATCH2));
		STR_R(LR_SCRATCH4, MEMBASEREG, SCRATCH1);
		break;

	case 46: /* swr */
		MOVI2R(LR_SCRATCH3, 0x00ffffff);
		LDR_R(LR_SCRATCH4, MEMBASEREG, SCRATCH1);
		RSB(SCRATCH2, SCRATCH2, IMM(24));
		AND(LR_SCRATCH4, LR_SCRATCH4, SHIFT_R(LR_SCRATCH3, ST_LSR, SCRATCH2));
		RSB(SCRATCH2, SCRATCH2, IMM(24));
		ORR(LR_SCRATCH4, LR_SCRATCH4, SHIFT_R(gpr_R(rt), ST_LSL, SCRATCH2));
		STR_R(LR_SCRATCH4, MEMBASEREG, SCRATCH1);
		break;
	}

	POP(saved);
	if (check)
		SetJumpTarget(skip);
}

static void write_load_store(u32 what, ARMReg reg, ARMReg addr)
{
	switch (what)
	{
	case 32: LDRSB_R(reg, MEMBASEREG, addr); break;
	case 33: LDRSH_R(reg, MEMBASEREG, addr); break;
	case 35: LDR_R(reg, MEMBASEREG, addr); break;
	case 36: LDRB_R(reg, MEMBASEREG, addr); break;
	case 37: LDRH_R(reg, MEMBASEREG, addr); break;
	case 40: STRB_R(reg, MEMBASEREG, addr); break;
	case 41: STRH_R(reg, MEMBASEREG, addr); break;
	case 43: STR_R(reg, MEMBASEREG, addr); break;
	}
}

static void write_load_store_at(u32 what, ARMReg reg, ARMReg pointer, int offset)
{
	switch (what)
	{
	case 32: LDRSB(reg, pointer, offset); break;
	case 33: LDRSH(reg, pointer, offset); break;
	case 35: LDR(reg, pointer, offset); break;
	case 36: LDRB(reg, pointer, offset); break;
	case 37: LDRH(reg, pointer, offset); break;
	case 40: STRB(reg, pointer, offset); break;
	case 41: STRH(reg, pointer, offset); break;
	case 43: STR(reg, pointer, offset); break;
	}
}

static void CompLoadStore(u32 op, bool load)
{
	const int offset = (s16)(op & 0xFFFF);
	const int rt = _RT, rs = _RS;
	const u32 o = op >> 26;
	/* Some have 8 bits for it only. */
	const int offset_range = o == 32 || o == 33 || o == 37 || o == 41 ? 0xFF : 0x3FF;
	/* The address if it's known */
	const u32 iaddr = gpr_is_imm(rs) ? offset + gpr_get_imm(rs) : 0xFFFFFFFF;
	const u32 addr  = iaddr & 0x3FFFFFFF;

	/* This is faster if there are multiple loads from the same pointer. */
	if (config_fast_memory() && !gpr_is_imm(rs) && rs != rt && offset <= offset_range && offset >= -offset_range)
	{
		gpr_spill_lock(rs, rt, MIPS_REG_INVALID, MIPS_REG_INVALID);
		gpr_map_as_pointer(rs);
		gpr_map(rt, load ? MAP_NOINIT : 0);
		write_load_store_at(o, gpr_R(rt), gpr_RPtr(rs), offset);
		gpr_release_locks();
		return;
	}

	if (gpr_is_imm(rs) && IsValidAddress(iaddr) && (addr != iaddr || offset != 0))
	{
		gpr_map(rt, load ? MAP_NOINIT : 0);
		gpr_write_imm(SCRATCH1, addr);
		write_load_store(o, gpr_R(rt), SCRATCH1);
		return;
	}

	if (load)
		gpr_map_dirty_in(rt, rs, true);
	else
		gpr_map_in_in(rt, rs);
	/* It was already safe. */
	if (gpr_is_imm(rs) && IsValidAddress(iaddr))
		write_load_store(o, gpr_R(rt), gpr_R(rs));
	else if (!config_fast_memory() && rs != MIPS_REG_SP)
	{
		arm_safe_address(rs, offset);
		SetCC(CC_NEQ);
		write_load_store(o, gpr_R(rt), SCRATCH1);
		if (load)
		{
			SetCC(CC_EQ);
			MOVI2R(gpr_R(rt), 0);
		}
		SetCC(CC_AL);
	}
	else
	{
		arm_effective_address(rs, offset);
		write_load_store(o, gpr_R(rt), SCRATCH1);
	}
}

void arm_comp_ITypeMem(void *jit, u32 op)
{
	/* TODO: Do something faster for the kernel's - but it hardly matters, currently this is VSH-only. */
	if (arm_js.kernelMode)
		DISABLE;
	/* Don't load anything into $zr */
	if (!((op >> 29) & 1) && _RT == MIPS_REG_ZERO)
		return;

	switch (op >> 26)
	{
	case 32: /* lb */
	case 33: /* lh */
	case 35: /* lw */
	case 36: /* lbu */
	case 37: /* lhu */
		CompLoadStore(op, true);
		break;
	case 40: /* sb */
	case 41: /* sh */
	case 43: /* sw */
		CompLoadStore(op, false);
		break;
	case 34: /* lwl */
	case 38: /* lwr */
		CompITypeMemLR(op, true);
		break;
	case 42: /* swl */
	case 46: /* swr */
		CompITypeMemLR(op, false);
		break;
	default:
		COMP_GENERIC(op);
		break;
	}
}

void arm_comp_StoreSync(void *jit, u32 op)
{
	const int offset = (s16)(op & 0xFFFF);
	const int rt = _RT, rs = _RS;

	/* ll loads a word and sets llBit. sc stores a word only if llBit is set, and sets rt to
	 * whether it did. Only the fast memory path, like the plain loads and stores mostly take. */
	if (arm_js.kernelMode || !config_fast_memory())
		DISABLE;

	switch (op >> 26)
	{
	case 48: /* ll */
		if (rt != MIPS_REG_ZERO)
		{
			gpr_map_dirty_in(rt, rs, true);
			arm_effective_address(rs, offset);
			LDR_R(gpr_R(rt), MEMBASEREG, SCRATCH1);
		}
		MOVI2R(SCRATCH2, 1);
		STR(SCRATCH2, CTXREG, (int)offsetof(MIPSState, llBit));
		break;

	case 56: /* sc */
		if (rt == MIPS_REG_ZERO)
			DISABLE;
		/* rt is both the value to store and the result. */
		gpr_map_dirty_in(rt, rs, false);
		arm_effective_address(rs, offset);
		LDR(SCRATCH2, CTXREG, (int)offsetof(MIPSState, llBit));
		CMP(SCRATCH2, IMM(0));
		SetCC(CC_NEQ);
		STR_R(gpr_R(rt), MEMBASEREG, SCRATCH1);
		MOVI2R(gpr_R(rt), 1);
		SetCC(CC_EQ);
		MOVI2R(gpr_R(rt), 0);
		SetCC(CC_AL);
		break;

	default:
		DISABLE;
	}
}

void arm_comp_Cache(void *jit, u32 op)
{
	int func = (op >> 16) & 0x1F;

	/* See Int_Cache for the definitions. */
	switch (func)
	{
	case 24:
	case 25:
	case 27:
	case 30:
		break;
	default:
		DISABLE;
	}
}

#endif
