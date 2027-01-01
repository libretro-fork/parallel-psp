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

#include "Common/CPUDetect.h"
#include "Core/MIPS/IR/IRNative.h"
#include "Core/MIPS/IR/IRRegCache.h"

/* ---- Bits ---- */

void native_sext_b(int rd, int rs)
{
	if (cpu_info.RiscV_Zbb)
		SEXT_B(rd, rs);
	else
	{
		SLLI(rd, rs, 24);
		SRAIW(rd, rd, 24);
	}
}

void native_sext_h(int rd, int rs)
{
	if (cpu_info.RiscV_Zbb)
		SEXT_H(rd, rs);
	else
	{
		SLLI(rd, rs, 16);
		SRAIW(rd, rd, 16);
	}
}

/* Those in mask go up by shift, and those above them down. */
static void swap_bits(int reg, s32 mask, int shift)
{
	LI(SCRATCH1, (u64)(s64)mask);
	SRLIW(SCRATCH2, reg, shift);
	AND(SCRATCH2, SCRATCH2, SCRATCH1);
	AND(reg, reg, SCRATCH1);
	SLLIW(reg, reg, shift);
	OR(reg, reg, SCRATCH2);
}

void native_reverse_bits(int rd, int rs)
{
	native_swap_bytes(rd, rs);
	swap_bits(rd, 0x0F0F0F0F, 4);
	swap_bits(rd, 0x33333333, 2);
	swap_bits(rd, 0x55555555, 1);
}

void native_swap_bytes16(int rd, int rs)
{
	LI(SCRATCH1, 0x00FF00FF);
	SRLIW(SCRATCH2, rs, 8);
	AND(SCRATCH2, SCRATCH2, SCRATCH1);
	AND(SCRATCH1, rs, SCRATCH1);
	SLLIW(SCRATCH1, SCRATCH1, 8);
	OR(rd, SCRATCH1, SCRATCH2);
}

bool native_swap_bytes(int rd, int rs)
{
	if (cpu_info.RiscV_Zbb)
	{
		/* They come out at the top. */
		REV8(rd, rs);
		SRAI(rd, rd, 32);
		return true;
	}
	SRLIW(SCRATCH1, rs, 24);
	SRLIW(SCRATCH2, rs, 16);
	ANDI(SCRATCH2, SCRATCH2, 0xFF);
	SLLI(SCRATCH2, SCRATCH2, 8);
	OR(SCRATCH1, SCRATCH1, SCRATCH2);
	SRLIW(SCRATCH2, rs, 8);
	ANDI(SCRATCH2, SCRATCH2, 0xFF);
	SLLI(SCRATCH2, SCRATCH2, 16);
	OR(SCRATCH1, SCRATCH1, SCRATCH2);
	SLLIW(SCRATCH2, rs, 24);
	OR(rd, SCRATCH1, SCRATCH2);
	return true;
}

void native_count_zeros(int rd, int rs)
{
	int log2;

	if (cpu_info.RiscV_Zbb)
	{
		CLZW(rd, rs);
		return;
	}
	/* If the upper 16 bits are 0 they're shifted out and counted, then the upper 8, and so on. */
	MV(SCRATCH1, rs);
	for (log2 = 4; log2 >= 0; log2--)
	{
		SRLIW(SCRATCH2, SCRATCH1, 32 - (1 << log2));
		SEQZ(SCRATCH2, SCRATCH2);
		if (log2 != 0)
			SLLI(SCRATCH2, SCRATCH2, log2);
		SLLW(SCRATCH1, SCRATCH1, SCRATCH2);
		if (log2 == 4)
			MV(rd, SCRATCH2);
		else
			ADD(rd, rd, SCRATCH2);
	}
	/* That makes 31, and one more if it's 0. */
	SRLIW(SCRATCH2, SCRATCH1, 31);
	SEQZ(SCRATCH2, SCRATCH2);
	ADD(rd, rd, SCRATCH2);
}

void native_rotate(int rd, int rs, int amount)
{
	if (cpu_info.RiscV_Zbb)
	{
		RORW(rd, rs, amount);
		return;
	}
	SRLW(SCRATCH1, rs, amount);
	SUB(SCRATCH2, R_ZERO, amount);
	SLLW(SCRATCH2, rs, SCRATCH2);
	OR(rd, SCRATCH1, SCRATCH2);
}

void native_rotate_imm(int rd, int rs, int amount)
{
	if (cpu_info.RiscV_Zbb)
	{
		RORIW(rd, rs, amount);
		return;
	}
	SRLIW(SCRATCH1, rs, amount);
	SLLIW(SCRATCH2, rs, (32 - amount) & 31);
	OR(rd, SCRATCH1, SCRATCH2);
}

void native_get_bit(int rd, int rs, int bit)
{
	if (bit == 0)
		ANDI(rd, rs, 1);
	else if (cpu_info.RiscV_Zbs)
		BEXTI(rd, rs, bit);
	else
	{
		SRLI(rd, rs, bit);
		ANDI(rd, rd, 1);
	}
}

/* ---- Arithmetic ---- */

/* rd = a if lhs < rhs, and otherwise b */
static void select_less(int rd, int lhs, int rhs, int a, int b)
{
	FixupBranch less = BLT(lhs, rhs);
	FixupBranch done;

	MV(rd, b);
	done = J();
	SetJumpTarget(less);
	MV(rd, a);
	SetJumpTarget(done);
}

void native_max(int rd, int rs1, int rs2)
{
	if (cpu_info.RiscV_Zbb)
		MAX(rd, rs1, rs2);
	else
		select_less(rd, rs2, rs1, rs1, rs2);
}

void native_min(int rd, int rs1, int rs2)
{
	if (cpu_info.RiscV_Zbb)
		MIN(rd, rs1, rs2);
	else
		select_less(rd, rs1, rs2, rs1, rs2);
}

static void zero_extend(int rd, int rs)
{
	if (cpu_info.RiscV_Zba)
		ZEXT_W(rd, rs);
	else
	{
		SLLI(rd, rs, 32);
		SRLI(rd, rd, 32);
	}
}

void native_multiply_unsigned(int rd, int rs1, int rs2)
{
	zero_extend(SCRATCH1, rs1);
	zero_extend(SCRATCH2, rs2);
	MUL(rd, SCRATCH1, SCRATCH2);
}

void native_set_lo(int lo_hi, int rs)
{
	SRLI(lo_hi, lo_hi, 32);
	SLLI(lo_hi, lo_hi, 32);
	if (cpu_info.RiscV_Zba)
		ADD_UW(lo_hi, rs, lo_hi);
	else
	{
		zero_extend(SCRATCH1, rs);
		ADD(lo_hi, lo_hi, SCRATCH1);
	}
}

/* temp is the upper half already. */
static void combine_hi(int lo_hi, int temp)
{
	if (cpu_info.RiscV_Zba)
		ADD_UW(lo_hi, lo_hi, temp);
	else
	{
		zero_extend(lo_hi, lo_hi);
		ADD(lo_hi, lo_hi, temp);
	}
}

void native_set_hi(int lo_hi, int rs)
{
	SLLI(SCRATCH1, rs, 32);
	combine_hi(lo_hi, SCRATCH1);
}

void native_divide(int lo_hi, int rs1, int rs2)
{
	FixupBranch not_zero, positive;

	DIVW(lo_hi, rs1, rs2);
	REMW(R_RA, rs1, rs2);
	SLLI(R_RA, R_RA, 32);
	combine_hi(lo_hi, R_RA);

	/* By zero it's -1, but should be 1 for a negative number. What overflows is the same. */
	not_zero = BNE(rs2, R_ZERO);
	positive = BGE(rs1, R_ZERO);
	SRLI(lo_hi, lo_hi, 32);
	SLLI(lo_hi, lo_hi, 32);
	ADDI(lo_hi, lo_hi, 1);
	SetJumpTarget(positive);
	SetJumpTarget(not_zero);
}

void native_divide_unsigned(int lo_hi, int rs1, int rs2)
{
	FixupBranch not_zero, large;

	DIVUW(lo_hi, rs1, rs2);
	REMUW(R_RA, rs1, rs2);

	/* By zero it's -1, but should be 0xFFFF for a number that isn't larger. */
	not_zero = BNE(rs2, R_ZERO);
	LI(SCRATCH2, 0xFFFF);
	large = BLTU(SCRATCH2, rs1);
	MV(lo_hi, SCRATCH2);
	SetJumpTarget(large);
	SetJumpTarget(not_zero);

	SLLI(R_RA, R_RA, 32);
	combine_hi(lo_hi, R_RA);
}

void native_clamp_to_zero(int reg, int temp)
{
	if (cpu_info.RiscV_Zbb)
		MAX(reg, reg, R_ZERO);
	else
	{
		SRAI(temp, reg, 63);
		NOT(temp, temp);
		AND(reg, reg, temp);
	}
}

/* ---- Floating point ---- */

void native_classify(int rd, int fs, int mask)
{
	FCLASS_S(rd, fs);
	ANDI(rd, rd, mask);
}

/* rd isn't 0 if one of them is NaN. */
static void any_nan(int rd, int fs1, int fs2, int temp)
{
	FCLASS_S(rd, fs1);
	FCLASS_S(temp, fs2);
	OR(rd, rd, temp);
	ANDI(rd, rd, CLASS_NAN);
}

void native_fcompare(int rd, int fs1, int fs2, int compare)
{
	switch (compare)
	{
	case IRFCMP_EitherUnordered:
		any_nan(SCRATCH1, fs1, fs2, SCRATCH2);
		SNEZ(rd, SCRATCH1);
		break;
	case IRFCMP_EqualOrdered:
		FEQ_S(rd, fs1, fs2);
		break;
	case IRFCMP_EqualUnordered:
		FEQ_S(rd, fs1, fs2);
		any_nan(SCRATCH1, fs1, fs2, SCRATCH2);
		SNEZ(SCRATCH1, SCRATCH1);
		OR(rd, rd, SCRATCH1);
		break;
	case IRFCMP_LessOrdered:
		FLT_S(rd, fs1, fs2);
		break;
	case IRFCMP_LessUnordered:
		FLE_S(rd, fs2, fs1);
		SEQZ(rd, rd);
		break;
	case IRFCMP_LessEqualOrdered:
		FLE_S(rd, fs1, fs2);
		break;
	default: /* IRFCMP_LessEqualUnordered */
		FLT_S(rd, fs2, fs1);
		SEQZ(rd, rd);
		break;
	}
}

void native_saturate(int fd, int fs, bool from_minus_one, int temp)
{
	FixupBranch skip, low, done;

	if (from_minus_one)
	{
		/* Out of that it's 1 with its sign. */
		QuickFLI(temp, -1.0f, SCRATCH2);
		FLT_S(SCRATCH1, fs, temp);
		FNEG_S(temp, temp);
		FLT_S(SCRATCH2, temp, fs);
		if (fd != fs)
			FMV_S(fd, fs);
		OR(SCRATCH1, SCRATCH1, SCRATCH2);
		skip = BEQ(SCRATCH1, R_ZERO);
		FSGNJ_S(fd, temp, fd);
		SetJumpTarget(skip);
		return;
	}

	/* With -0, which gets 0 */
	FMV_W_X(temp, R_ZERO);
	FLE_S(SCRATCH1, fs, temp);
	QuickFLI(temp, 1.0f, SCRATCH2);
	FLT_S(SCRATCH2, temp, fs);
	if (fd != fs)
		FMV_S(fd, fs);
	low  = BNE(SCRATCH1, R_ZERO);
	skip = BEQ(SCRATCH2, R_ZERO);
	FMV_S(fd, temp);
	done = J();
	SetJumpTarget(low);
	FMV_W_X(fd, R_ZERO);
	SetJumpTarget(skip);
	SetJumpTarget(done);
}

/* Up and down are the other way round here. */
static const u8 rounds[] = { ROUND_NEAREST_EVEN, ROUND_TOZERO, ROUND_UP, ROUND_DOWN, ROUND_DYNAMIC };

/* What is too large, and NaN, comes out as it should. */
void native_float_to_int(int fd, int fs, int round)
{
	FCVT_W_S(SCRATCH1, fs, rounds[round]);
	FMV_W_X(fd, SCRATCH1);
}

void native_scaled_to_int(int fd, int fs, int scale, int round)
{
	FMUL_S_RM(fd, fs, scale, rounds[round]);
	native_float_to_int(fd, fd, round);
}

void native_int_to_float(int fd, int fs)
{
	FMV_X_W(SCRATCH1, fs);
	FCVT_S_W(fd, SCRATCH1, ROUND_DYNAMIC);
}

/* TODO: With the V extension */
void native_comp_vec(IRInst inst)
{
	jit_comp_generic(inst);
}

#endif
