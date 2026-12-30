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
#if PPSSPP_ARCH(ARM64)

#include "Core/ConfigC.h"
#include "Core/MIPS/ARM64/Arm64Jit.h"
#include "Core/MIPS/ARM64/Arm64RegCache.h"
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

/* Destroys SCRATCH2 */
void arm64_effective_address(int rs, s16 offset)
{
	if (offset)
		ADDI2R(SCRATCH1, gpr_R(rs), offset, SCRATCH2);
	else
		MOV(SCRATCH1, gpr_R(rs));
#ifdef MASKED_PSP_MEMORY
	ANDI2R(SCRATCH1, SCRATCH1, 0x3FFFFFFF, INVALID_REG);
#endif
}

int arm64_safe_address(int rs, s16 offset, ARM64Reg temp, FixupBranch *skips)
{
	FixupBranch in_ram, in_vram;

	arm64_effective_address(rs, offset);

	/* We can do this a little smarter by shifting out the lower 8 bits, since blocks are 0x100 aligned.
	 * PSP_GetUserMemoryEnd() is dynamic, but the others encode to imms just fine.
	 * So we only need to safety check the one value.
	 * This is because ARM64 immediates for many instructions like CMP can only encode
	 * immediates up to 12 bits, shifted by 12 or not. */
	if ((PSP_GetUserMemoryEnd() & 0x000FFFFF) == 0)
	{
		/* In other words, shift right 8, and kill off the top 4 bits as we don't want them involved in the compares. */
		UBFX(temp, SCRATCH1, 8, 24 - 4);
		CMPI2R(temp, PSP_GetUserMemoryEnd() >> 8, INVALID_REG);
	}
	else
	{
		/* Compare first using temp (need it because we have a full 28-bit value), then shift into it. */
		ANDI2R(SCRATCH1, SCRATCH1, 0x0FFFFFFF, INVALID_REG);
		CMPI2R(SCRATCH1, PSP_GetUserMemoryEnd(), temp);
		UBFX(temp, SCRATCH1, 8, 24);
	}
	skips[0] = B_CC(CC_HS);
	CMPI2R(temp, PSP_GetKernelMemoryBase() >> 8, INVALID_REG);
	in_ram = B_CC(CC_HS);
	CMPI2R(temp, PSP_GetVidMemEnd() >> 8, INVALID_REG);
	skips[1] = B_CC(CC_HS);
	CMPI2R(temp, PSP_GetVidMemBase() >> 8, INVALID_REG);
	in_vram = B_CC(CC_HS);
	CMPI2R(temp, PSP_GetScratchpadMemoryEnd() >> 8, INVALID_REG);
	skips[2] = B_CC(CC_HS);
	CMPI2R(temp, PSP_GetScratchpadMemoryBase() >> 8, INVALID_REG);
	skips[3] = B_CC(CC_LO);

	SetJumpTarget(in_ram);
	SetJumpTarget(in_vram);
	return 4;
}

void arm64_skips_done(const FixupBranch *skips, int count)
{
	int i;

	for (i = 0; i < count; i++)
		SetJumpTarget(skips[i]);
}

int arm64_float_address(int rs, s16 offset, FixupBranch *skips)
{
	if (gpr_is_imm(rs))
	{
		u32 addr = offset + (u32)gpr_get_imm(rs);

#ifdef MASKED_PSP_MEMORY
		addr &= 0x3FFFFFFF;
#endif
		MOVI2R(SCRATCH1, addr);
		return 0;
	}
	gpr_map(rs, 0);
	if (!config_fast_memory())
		return arm64_safe_address(rs, offset, SCRATCH2, skips);
	arm64_effective_address(rs, offset);
	return 0;
}

/* lwl, lwr, swl and swr at an address that is known */
static void load_store_left_right(int what, int rt, u32 addr)
{
	const bool store = what >= 42;
	const int shift  = (addr & 3) * 8;

	/* Need to initialize since this only loads part of the register.
	 * But rs no longer matters (even if rs == rt) since we have the address. */
	gpr_map(rt, store ? 0 : MAP_DIRTY);
	MOVI2R(SCRATCH1, addr & ~3U);
	LDR_R(store ? SCRATCH2 : SCRATCH1, MEMBASEREG, SCRATCH1, false);
	switch (what)
	{
	case 34: /* lwl */
		ANDI2R(gpr_R(rt), gpr_R(rt), 0x00FFFFFF >> shift, INVALID_REG);
		ORR_S(gpr_R(rt), gpr_R(rt), SCRATCH1, ST_LSL, 24 - shift);
		break;
	case 38: /* lwr */
		ANDI2R(gpr_R(rt), gpr_R(rt), 0xFFFFFF00 << (24 - shift), INVALID_REG);
		ORR_S(gpr_R(rt), gpr_R(rt), SCRATCH1, ST_LSR, shift);
		break;
	case 42: /* swl */
		ANDI2R(SCRATCH2, SCRATCH2, 0xFFFFFF00 << shift, INVALID_REG);
		ORR_S(SCRATCH2, SCRATCH2, gpr_R(rt), ST_LSR, 24 - shift);
		break;
	case 46: /* swr */
		ANDI2R(SCRATCH2, SCRATCH2, 0x00FFFFFF >> (24 - shift), INVALID_REG);
		ORR_S(SCRATCH2, SCRATCH2, gpr_R(rt), ST_LSL, shift);
		break;
	}
	if (store)
		STR_R(SCRATCH2, MEMBASEREG, SCRATCH1);
}

static void CompITypeMemLR(u32 op, bool load)
{
	const int offset = (s16)(op & 0xFFFF);
	const int rt = _RT, rs = _RS, o = op >> 26;
	FixupBranch skips[ARM64_MAX_SKIPS];
	ARM64Reg LR_SCRATCH3, LR_SCRATCH4;
	int count = 0;

	if (!arm64_js.inDelaySlot)
	{
		/* Optimisation: Combine to single unaligned load/store */
		const bool left = o == 34 || o == 42;
		const u32 next  = mips_instruction_at(arm64_js.compilerPC + 4, false);

		/* Find a matching shift in opposite direction with opposite offset. */
		if (next == (left ? op + (4U << 26) - 3 : op - (4U << 26) + 3))
		{
			arm64_eat_instruction(next);
			/* lw, sw */
			arm64_comp_ITypeMem(NULL, (load ? 35U : 43U) << 26 | ((left ? next : op) & 0x03FFFFFF));
			return;
		}
	}

	if (gpr_is_imm(rs) && IsValidAddress(offset + (u32)gpr_get_imm(rs)))
	{
#ifdef MASKED_PSP_MEMORY
		load_store_left_right(o, rt, (offset + (u32)gpr_get_imm(rs)) & 0x3FFFFFFF);
#else
		load_store_left_right(o, rt, offset + (u32)gpr_get_imm(rs));
#endif
		return;
	}

	if (load)
		gpr_map_dirty_in(rt, rs, false);
	else
		gpr_map_in_in(rt, rs);
	gpr_spill_lock(rt, rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
	/* Need to get temps before skipping safe mem. */
	LR_SCRATCH3 = gpr_lock_temp();
	LR_SCRATCH4 = load ? INVALID_REG : gpr_lock_temp();

	if (!config_fast_memory() && rs != MIPS_REG_SP)
		count = arm64_safe_address(rs, offset, SCRATCH2, skips);
	else
		arm64_effective_address(rs, offset);

	/* Here's our shift amount. */
	ANDI2R(SCRATCH2, SCRATCH1, 3, INVALID_REG);
	LSL(SCRATCH2, SCRATCH2, 3);

	/* Now align the address for the actual read. */
	ANDI2R(SCRATCH1, SCRATCH1, ~3U, INVALID_REG);

	switch (o)
	{
	case 34: /* lwl */
		MOVI2R(LR_SCRATCH3, 0x00ffffff);
		LDR_R(SCRATCH1, MEMBASEREG, SCRATCH1, false);
		LSRV(LR_SCRATCH3, LR_SCRATCH3, SCRATCH2);
		AND(gpr_R(rt), gpr_R(rt), LR_SCRATCH3);
		NEG(SCRATCH2, SCRATCH2);
		ADDI2R(SCRATCH2, SCRATCH2, 24, INVALID_REG);
		LSLV(SCRATCH1, SCRATCH1, SCRATCH2);
		ORR(gpr_R(rt), gpr_R(rt), SCRATCH1);
		break;

	case 38: /* lwr */
		MOVI2R(LR_SCRATCH3, 0xffffff00);
		LDR_R(SCRATCH1, MEMBASEREG, SCRATCH1, false);
		LSRV(SCRATCH1, SCRATCH1, SCRATCH2);
		NEG(SCRATCH2, SCRATCH2);
		ADDI2R(SCRATCH2, SCRATCH2, 24, INVALID_REG);
		LSLV(LR_SCRATCH3, LR_SCRATCH3, SCRATCH2);
		AND(gpr_R(rt), gpr_R(rt), LR_SCRATCH3);
		ORR(gpr_R(rt), gpr_R(rt), SCRATCH1);
		break;

	case 42: /* swl */
		MOVI2R(LR_SCRATCH3, 0xffffff00);
		LDR_R(LR_SCRATCH4, MEMBASEREG, SCRATCH1, false);
		LSLV(LR_SCRATCH3, LR_SCRATCH3, SCRATCH2);
		AND(LR_SCRATCH4, LR_SCRATCH4, LR_SCRATCH3);
		NEG(SCRATCH2, SCRATCH2);
		ADDI2R(SCRATCH2, SCRATCH2, 24, INVALID_REG);

		LSRV(LR_SCRATCH3, gpr_R(rt), SCRATCH2);
		ORR(LR_SCRATCH4, LR_SCRATCH4, LR_SCRATCH3);
		STR_R(LR_SCRATCH4, MEMBASEREG, SCRATCH1);
		break;

	case 46: /* swr */
		MOVI2R(LR_SCRATCH3, 0x00ffffff);
		LDR_R(LR_SCRATCH4, MEMBASEREG, SCRATCH1, false);
		NEG(SCRATCH2, SCRATCH2);
		ADDI2R(SCRATCH2, SCRATCH2, 24, INVALID_REG);
		LSRV(LR_SCRATCH3, LR_SCRATCH3, SCRATCH2);
		AND(LR_SCRATCH4, LR_SCRATCH4, LR_SCRATCH3);
		NEG(SCRATCH2, SCRATCH2);
		ADDI2R(SCRATCH2, SCRATCH2, 24, INVALID_REG);
		LSLV(LR_SCRATCH3, gpr_R(rt), SCRATCH2);
		ORR(LR_SCRATCH4, LR_SCRATCH4, LR_SCRATCH3);
		STR_R(LR_SCRATCH4, MEMBASEREG, SCRATCH1);
		break;
	}

	arm64_skips_done(skips, count);

	gpr_release_locks();
}

static void write_load_store(u32 what, ARM64Reg reg, ARM64Reg addr)
{
	switch (what)
	{
	case 32: LDRSB_R(reg, MEMBASEREG, addr); break;
	case 33: LDRSH_R(reg, MEMBASEREG, addr); break;
	case 35: LDR_R(reg, MEMBASEREG, addr, false); break;
	case 36: LDRB_R(reg, MEMBASEREG, addr); break;
	case 37: LDRH_R(reg, MEMBASEREG, addr); break;
	case 40: STRB_R(reg, MEMBASEREG, addr); break;
	case 41: STRH_R(reg, MEMBASEREG, addr); break;
	case 43: STR_R(reg, MEMBASEREG, addr); break;
	}
}

#ifndef MASKED_PSP_MEMORY
static void write_load_store_at(u32 what, ARM64Reg reg, ARM64Reg pointer, int offset)
{
	switch (what)
	{
	case 32: LDRSB(INDEX_UNSIGNED, reg, pointer, offset); break;
	case 33: LDRSH(INDEX_UNSIGNED, reg, pointer, offset); break;
	case 35: LDR(INDEX_UNSIGNED, reg, pointer, offset); break;
	case 36: LDRB(INDEX_UNSIGNED, reg, pointer, offset); break;
	case 37: LDRH(INDEX_UNSIGNED, reg, pointer, offset); break;
	case 40: STRB(INDEX_UNSIGNED, reg, pointer, offset); break;
	case 41: STRH(INDEX_UNSIGNED, reg, pointer, offset); break;
	case 43: STR(INDEX_UNSIGNED, reg, pointer, offset); break;
	}
}
#endif

/* In bytes */
static int size_of_access(u32 what)
{
	return what == 32 || what == 36 || what == 40 ? 1 : what == 33 || what == 37 || what == 41 ? 2 : 4;
}

static void CompLoadStore(u32 op, bool load)
{
	const int offset = (s16)(op & 0xFFFF);
	const int rt = _RT, rs = _RS;
	const u32 o  = op >> 26;
	/* The address if it's known */
	const u32 iaddr = gpr_is_imm(rs) ? offset + (u32)gpr_get_imm(rs) : 0xFFFFFFFF;
	const bool known = gpr_is_imm(rs) && IsValidAddress(iaddr);
	FixupBranch skips[ARM64_MAX_SKIPS];
	ARM64Reg reg = INVALID_REG;
	int count = 0;

#ifndef MASKED_PSP_MEMORY
	/* TODO: INDEX_UNSIGNED reaches 0xFFF times the size.
	 * lwl and lwr get here too, with offsets that aren't aligned. */
	if (config_fast_memory() && !gpr_is_imm(rs) && rs != rt && offset >= 0
		&& offset <= (o == 32 || o == 33 || o == 37 || o == 41 ? 0xFF : 0x3FF) && !(offset & (size_of_access(o) - 1)))
	{
		gpr_spill_lock(rs, rt, MIPS_REG_INVALID, MIPS_REG_INVALID);
		gpr_map_as_pointer(rs);
		/* For a store, try to avoid mapping a reg if not needed. */
		if (!load)
			reg = gpr_try_map_temp_imm(rt);
		if (reg == INVALID_REG)
			reg = gpr_map(rt, load ? MAP_NOINIT : 0);
		write_load_store_at(o, reg, gpr_RPtr(rs), offset);
		gpr_release_locks();
		return;
	}
#endif

	if (!load && gpr_is_imm(rt) && gpr_try_map_temp_imm(rt) != INVALID_REG)
	{
		/* Where rs is needed too that may flush the register that has the value. */
		if (!known || offset == 0)
			gpr_map(rs, 0);
		reg = gpr_try_map_temp_imm(rt);
	}

	if (known)
	{
#ifdef MASKED_PSP_MEMORY
		const u32 addr = iaddr & 0x3FFFFFFF;
#else
		const u32 addr = iaddr;
#endif

		if (addr == iaddr && offset == 0)
		{
			if (reg == INVALID_REG)
			{
				if (load)
					gpr_map_dirty_in(rt, rs, true);
				else
					gpr_map_in_in(rt, rs);
				reg = gpr_R(rt);
			}
			write_load_store(o, reg, gpr_R(rs));
			return;
		}
		if (reg == INVALID_REG)
			reg = gpr_map(rt, load ? MAP_NOINIT : 0);
		MOVI2R(SCRATCH1, addr);
		write_load_store(o, reg, SCRATCH1);
		return;
	}

	if (reg == INVALID_REG)
	{
		if (load)
			gpr_map_dirty_in(rt, rs, true);
		else
			gpr_map_in_in(rt, rs);
		reg = gpr_R(rt);
	}
	if (!config_fast_memory() && rs != MIPS_REG_SP)
		count = arm64_safe_address(rs, offset, SCRATCH2, skips);
	else
		arm64_effective_address(rs, offset);
	write_load_store(o, reg, SCRATCH1);
	arm64_skips_done(skips, count);
}

void arm64_comp_ITypeMem(void *jit, u32 op)
{
	/* TODO: Do something faster for the kernel's - but it hardly matters, currently this is VSH-only. */
	if (arm64_js.kernelMode)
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

void arm64_comp_StoreSync(void *jit, u32 op)
{
	const int offset = (s16)(op & 0xFFFF);
	const int rt = _RT, rs = _RS;

	/* ll loads a word and sets llBit. sc stores a word only if llBit is set, and sets rt to
	 * whether it did. Only the fast memory path, like the plain loads and stores mostly take. */
	if (arm64_js.kernelMode || !config_fast_memory())
		DISABLE;

	switch (op >> 26)
	{
	case 48: /* ll */
		if (rt != MIPS_REG_ZERO)
		{
			gpr_map_dirty_in(rt, rs, true);
			arm64_effective_address(rs, offset);
			LDR_R(gpr_R(rt), MEMBASEREG, SCRATCH1, false);
		}
		MOVI2R(SCRATCH2, 1);
		STR(INDEX_UNSIGNED, SCRATCH2, CTXREG, (int)offsetof(MIPSState, llBit));
		break;

	case 56: /* sc */
	{
		FixupBranch failed, done;

		if (rt == MIPS_REG_ZERO)
			DISABLE;
		/* rt is both the value to store and the result. */
		gpr_map_dirty_in(rt, rs, false);
		arm64_effective_address(rs, offset);
		LDR(INDEX_UNSIGNED, SCRATCH2, CTXREG, (int)offsetof(MIPSState, llBit));
		failed = CBZ(SCRATCH2);
		STR_R(gpr_R(rt), MEMBASEREG, SCRATCH1);
		MOVI2R(gpr_R(rt), 1);
		done = B();
		SetJumpTarget(failed);
		MOVI2R(gpr_R(rt), 0);
		SetJumpTarget(done);
		break;
	}

	default:
		DISABLE;
	}
}

void arm64_comp_Cache(void *jit, u32 op)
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
