/* Copyright (c) 2023- PPSSPP Project.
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

#if PPSSPP_ARCH(RISCV64)

#include <stddef.h>

#include "Common/CommonFuncs.h"
#include "Common/CPUDetect.h"
#include "Core/MIPS/IR/IRNative.h"
#include "Core/MIPS/IR/IRRegCache.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"

const s8 native_saved_gprs[] = { R_RA, X8, X9, X18, X19, X20, X21, X22, X23, X24, X25, X26, X27 };
const s8 native_saved_fprs[] = { F8, F9, F18, F19, F20, F21, F22, F23, F24, F25, F26, F27 };
const int native_num_saved_gprs = ARRAY_SIZE(native_saved_gprs);
const int native_num_saved_fprs = ARRAY_SIZE(native_saved_fprs);

const static_reg_t native_statics[] =
{
	{ MIPS_REG_SP, X8 },
	{ MIPS_REG_V0, X9 },
	{ MIPS_REG_V1, X18 },
	{ MIPS_REG_A0, X19 },
	{ MIPS_REG_RA, X20 }
};
const int native_num_statics = ARRAY_SIZE(native_statics);

const s8 *native_order(reg_loc_t loc, int *count)
{
	/* First those in the short forms, then those that survive calls */
	static const s8 general[] =
	{
		X12, X13, X14, X15, X21, X22, X23, X5, X6, X7, X16, X17, X28, X29, X30, X31
	};
	static const s8 fp[] =
	{
		F8, F9, F10, F11, F12, F13, F14, F15,
		F18, F19, F20, F21, F22, F23, F24, F25, F26, F27,
		F0, F1, F2, F3, F4, F5, F6, F7,
		F16, F17, F28, F29, F30, F31
	};

	*count = loc == LOC_REG ? (int)ARRAY_SIZE(general) : (int)ARRAY_SIZE(fp);
	return loc == LOC_REG ? general : fp;
}

void native_init(void)
{
	regs_init(false, ((uintptr_t)g_memBase & 0xFFFFFFFF) == 0);
}

void native_add_u32(int rd, int rs, int base)
{
	if (cpu_info.RiscV_Zba)
		ADD_UW(rd, rs, base);
	else
	{
		SLLI(rd, rs, 32);
		SRLI(rd, rd, 32);
		ADD(rd, rd, base);
	}
}

void native_load(int reg, IRReg first, int lanes)
{
	if (reg >= F0)
		FLW(reg, CTXREG, regs_offset(first));
	else
	{
		if (lanes == 1)
			LW(reg, CTXREG, regs_offset(first));
		else
			LD(reg, CTXREG, regs_offset(first));
		ir_regs.native[reg].normalized = true;
	}
}

void native_store(int reg, IRReg first, int lanes)
{
	if (reg >= F0)
		FSW(reg, CTXREG, regs_offset(first));
	else if (lanes == 1)
		SW(reg, CTXREG, regs_offset(first));
	else
		SD(reg, CTXREG, regs_offset(first));
}

void native_adjust_ptr(int reg, bool to_pointer)
{
	if (to_pointer)
		native_add_u32(reg, reg, MEMBASEREG);
	else
		SUB(reg, reg, MEMBASEREG);
	ir_regs.native[reg].normalized = false;
}

bool native_transfer(int reg, int dest, reg_loc_t loc, IRReg first, int lanes, int flags)
{
	return false;
}

static void flush_range(int first, int last)
{
	for (; first <= last; first++)
		native_flush(first);
}

void regs_flush_before_call(void)
{
	/* X0 to X4 are never mapped, but F0 to F4 are, and they don't survive. */
	flush_range(X5, X7);
	flush_range(X10, X17);
	flush_range(X28, X31);
	flush_range(F0, F7);
	flush_range(F10, F17);
	flush_range(F28, F31);
}

void native_restore_rounding(void)
{
	FSRMI(ROUND_NEAREST_EVEN);
}

void native_apply_rounding(void)
{
	FixupBranch skip;

	/* fcr31 has others bits beside these two. TODO: Is there any flush to zero? */
	LWU(SCRATCH2, CTXREG, offsetof(MIPSState, fcr31));
	ANDI(SCRATCH2, SCRATCH2, 3);
	/* To the nearest: it's that already. */
	skip = BEQ(SCRATCH2, R_ZERO);
	/* Up (2) and down (3) are the other way round. */
	ANDI(SCRATCH1, SCRATCH2, 2);
	SRLI(SCRATCH1, SCRATCH1, 1);
	XOR(SCRATCH2, SCRATCH2, SCRATCH1);
	FSRM(SCRATCH2);
	SetJumpTarget(skip);
}

#endif
