/* Copyright (c) 2025- PPSSPP Project.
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

#if PPSSPP_ARCH(LOONGARCH64)

#include "Core/MIPS/IR/IRNative.h"
#include "Core/MIPS/IR/IRRegCache.h"
#include "Core/MIPS/MIPSVFPUUtils.h"

/* ---- Bits ---- */

void native_sext_b(int rd, int rs) { EXT_W_B(rd, rs); }
void native_sext_h(int rd, int rs) { EXT_W_H(rd, rs); }
void native_reverse_bits(int rd, int rs) { BITREV_W(rd, rs); }
void native_swap_bytes16(int rd, int rs) { REVB_2H(rd, rs); }

bool native_swap_bytes(int rd, int rs)
{
	/* Of both halves */
	REVB_2W(rd, rs);
	return false;
}

void native_count_zeros(int rd, int rs) { CLZ_W(rd, rs); }
void native_rotate(int rd, int rs, int amount) { ROTR_W(rd, rs, amount); }
void native_rotate_imm(int rd, int rs, int amount) { ROTRI_W(rd, rs, amount); }

void native_get_bit(int rd, int rs, int bit)
{
	if (bit == 0)
		ANDI(rd, rs, 1);
	else
		BSTRPICK_D(rd, rs, bit, bit);
}

/* ---- Arithmetic ---- */

/* rd = a if lhs < rhs, and otherwise b */
static void select_less(int rd, int lhs, int rhs, int a, int b)
{
	FixupBranch less = BLT(lhs, rhs);
	FixupBranch done;

	MOVE(rd, b);
	done = B();
	SetJumpTarget(less);
	MOVE(rd, a);
	SetJumpTarget(done);
}

void native_max(int rd, int rs1, int rs2) { select_less(rd, rs2, rs1, rs1, rs2); }
void native_min(int rd, int rs1, int rs2) { select_less(rd, rs1, rs2, rs1, rs2); }
void native_multiply_unsigned(int rd, int rs1, int rs2) { MULW_D_WU(rd, rs1, rs2); }
void native_set_lo(int lo_hi, int rs) { BSTRINS_D(lo_hi, rs, 31, 0); }
void native_set_hi(int lo_hi, int rs) { BSTRINS_D(lo_hi, rs, 63, 32); }

void native_divide(int lo_hi, int rs1, int rs2)
{
	FixupBranch not_zero, positive, done;

	DIV_W(lo_hi, rs1, rs2);
	MOD_W(R_RA, rs1, rs2);
	BSTRINS_D(lo_hi, R_RA, 63, 32);

	/* By zero it's anything, but should be 1 for a negative number and otherwise -1, and the number is what remains.
	 * What overflows is the same. */
	not_zero = BNEZ(rs2);
	ADDI_D(lo_hi, R_ZERO, 1);
	positive = BGE(rs1, R_ZERO);
	done     = B();
	SetJumpTarget(positive);
	ADDI_D(lo_hi, R_ZERO, -1);
	SetJumpTarget(done);
	BSTRINS_D(lo_hi, rs1, 63, 32);
	SetJumpTarget(not_zero);
}

void native_divide_unsigned(int lo_hi, int rs1, int rs2)
{
	FixupBranch not_zero, large;

	DIV_WU(lo_hi, rs1, rs2);
	MOD_WU(R_RA, rs1, rs2);

	/* By zero it's anything, but should be 0xFFFF for a number that isn't larger and otherwise -1, and the number is what
	 * remains. */
	not_zero = BNEZ(rs2);
	ADDI_D(lo_hi, R_ZERO, -1);
	MOVE(R_RA, rs1);
	LI(SCRATCH2, 0xFFFF);
	large = BLTU(SCRATCH2, rs1);
	MOVE(lo_hi, SCRATCH2);
	SetJumpTarget(large);
	SetJumpTarget(not_zero);

	BSTRINS_D(lo_hi, R_RA, 63, 32);
}

void native_clamp_to_zero(int reg, int temp)
{
	SRAI_W(temp, reg, 31);
	ANDN(reg, reg, temp);
}

/* ---- Floating point ---- */

void native_classify(int rd, int fs, int mask)
{
	FCLASS_S(SCRATCHF1, fs);
	MOVFR2GR_S(rd, SCRATCHF1);
	ANDI(rd, rd, mask);
}

void native_fcompare(int rd, int fs1, int fs2, int compare)
{
	static const u8 conditions[] = { FCOND_CAF, FCOND_CUN, FCOND_CEQ, FCOND_CUEQ, FCOND_CLT, FCOND_CULT, FCOND_CLE, FCOND_CULE };

	FCMP_COND_S(FCC0, fs1, fs2, conditions[compare]);
	MOVCF2GR(rd, FCC0);
}

void native_saturate(int fd, int fs, bool from_minus_one, int temp)
{
	QuickFLI(temp, 1.0f, SCRATCH1);
	if (from_minus_one)
		FNEG_S(SCRATCHF2, temp);
	else
		MOVGR2FR_W(SCRATCHF2, R_ZERO);
	/* These two would make a number of NaN. */
	FCMP_COND_S(FCC0, fs, fs, FCOND_CUN);
	FMIN_S(temp, fs, temp);
	FMAX_S(temp, temp, SCRATCHF2);
	FSEL(fd, temp, fs, FCC0);
}

/* fs is what fd comes from: for NaN it's the largest number. */
static void convert(int fd, int value, int fs, int round)
{
	FCMP_COND_S(FCC0, fs, fs, FCOND_CUN);
	LI(SCRATCH1, 0x7FFFFFFF);
	MOVGR2FR_W(SCRATCHF2, SCRATCH1);
	switch (round)
	{
	case 0:
		FTINTRNE_W_S(fd, value);
		break;
	case 1:
		FTINTRZ_W_S(fd, value);
		break;
	case 2:
		FTINTRP_W_S(fd, value);
		break;
	case 3:
		FTINTRM_W_S(fd, value);
		break;
	default:
		FTINT_W_S(fd, value);
		break;
	}
	FSEL(fd, fd, SCRATCHF2, FCC0);
}

void native_float_to_int(int fd, int fs, int round)
{
	convert(fd, fs, fs, round);
}

void native_scaled_to_int(int fd, int fs, int scale, int round)
{
	/* NaN stays NaN with that. */
	FMUL_S(fd, fs, scale);
	convert(fd, fd, fd, round);
}

void native_int_to_float(int fd, int fs)
{
	FFINT_S_W(fd, fs);
}

/* ---- LSX ---- */

#define TEMP_V EncodeRegToV(SCRATCHF1)

static bool overlap(int reg1, int count1, int reg2, int count2)
{
	return reg1 < reg2 + count2 && reg1 + count1 > reg2;
}

static int vec(IRReg reg)
{
	return EncodeRegToV(regs_F(reg));
}

static void comp_vec_init(IRInst inst)
{
	const int dest = vec(inst.dest);

	if (inst.src1 != VEC4_AllZERO)
		LI_FLOAT(SCRATCH1, inst.src1 == VEC4_AllMinusONE ? -1.0f : 1.0f);
	if (inst.src1 == VEC4_AllONE || inst.src1 == VEC4_AllMinusONE)
		VREPLGR2VR_W(dest, SCRATCH1);
	else
	{
		VREPLGR2VR_D(dest, R_ZERO);
		if (inst.src1 != VEC4_AllZERO)
			VINSGR2VR_W(dest, SCRATCH1, inst.src1 - VEC4_Set_1000);
	}
}

static void comp_vec_shuffle(IRInst inst)
{
	regs_map(inst);
	/* One that is in all lanes: if it's the first of dest too, it stays until then. */
	if (regs_fpr_lanes(inst.src1) == 1 && (inst.src1 & 3) == 0 && inst.src2 == 0)
	{
		regs_lock_fpr(inst.src1, IRREG_INVALID, IRREG_INVALID, IRREG_INVALID);
		regs_map_vec4(inst.dest, MAP_NOINIT);
	}
	VSHUF4I_W(vec(inst.dest), vec(inst.src1), inst.src2);
}

static void comp_vec_blend(IRInst inst)
{
	const int dest = vec(inst.dest);
	int lanes = inst.constant & 0xF;
	IRReg from = inst.src2;
	int i;

	if (inst.dest == inst.src2)
	{
		from  = inst.src1;
		lanes = ~lanes;
	}
	else if (inst.dest != inst.src1)
		VOR_V(dest, vec(inst.src1), vec(inst.src1));
	for (i = 0; i < 4; i++)
		if ((lanes >> i) & 1)
			VEXTRINS_W(dest, vec(from), (i << 4) | i);
}

/* One lane is in a reg of its own, which can't be if it's one of the four. Those with two lanes are in two regs, and
 * that can't be either if they're part of a vector. */
static bool can_be_mapped(IRInst inst)
{
	switch (inst.op)
	{
	case IROP_Vec4Scale:
		return !overlap(inst.dest, 4, inst.src2, 1) && !overlap(inst.src1, 4, inst.src2, 1);
	case IROP_Vec4Dot:
		return !overlap(inst.dest, 1, inst.src1, 4) && !overlap(inst.dest, 1, inst.src2, 4);
	case IROP_Vec4Pack32To8:
	case IROP_Vec4Pack31To8:
		return !overlap(inst.dest, 1, inst.src1, 4);
	case IROP_Vec4Unpack8To32:
		return !overlap(inst.dest, 4, inst.src1, 1);
	case IROP_Vec2Unpack16To31:
	case IROP_Vec2Unpack16To32:
	case IROP_Vec2Pack31To16:
	case IROP_Vec2Pack32To16:
		return false;
	default:
		return true;
	}
}

void native_comp_vec(IRInst inst)
{
	int dest, src;

	if (!can_be_mapped(inst))
	{
		jit_comp_generic(inst);
		return;
	}
	if (inst.op == IROP_Vec4Shuffle)
	{
		comp_vec_shuffle(inst);
		return;
	}
	if (inst.op == IROP_Vec4Mov && inst.dest == inst.src1)
		return;

	regs_map(inst);
	if (inst.op == IROP_Vec4Init)
	{
		comp_vec_init(inst);
		return;
	}
	dest = vec(inst.dest);
	src  = vec(inst.src1);
	switch (inst.op)
	{
	case IROP_Vec4Blend:
		comp_vec_blend(inst);
		break;
	case IROP_Vec4Mov:
		VOR_V(dest, src, src);
		break;
	case IROP_Vec4Add:
		VFADD_S(dest, src, vec(inst.src2));
		break;
	case IROP_Vec4Sub:
		VFSUB_S(dest, src, vec(inst.src2));
		break;
	case IROP_Vec4Mul:
		VFMUL_S(dest, src, vec(inst.src2));
		break;
	case IROP_Vec4Div:
		VFDIV_S(dest, src, vec(inst.src2));
		break;
	case IROP_Vec4Scale:
		/* The first lane, which is all that counts, stays what it is. */
		VSHUF4I_W(vec(inst.src2), vec(inst.src2), 0);
		VFMUL_S(dest, src, vec(inst.src2));
		break;
	case IROP_Vec4Neg:
		VBITREVI_W(dest, src, 31);
		break;
	case IROP_Vec4Abs:
		VBITCLRI_W(dest, src, 31);
		break;
	case IROP_Vec4Dot:
		/* In pairs, and then those */
		VFMUL_S(dest, src, vec(inst.src2));
		VSHUF4I_W(TEMP_V, dest, VFPU_SWIZZLE(1, 0, 3, 2));
		VFADD_S(dest, dest, TEMP_V);
		VEXTRINS_D(TEMP_V, dest, 1);
		VFADD_S(dest, dest, TEMP_V);
		break;
	case IROP_Vec4Pack31To8:
	case IROP_Vec4Pack32To8:
		if (inst.op == IROP_Vec4Pack31To8)
		{
			/* Negative ones are 0. */
			VREPLGR2VR_D(TEMP_V, R_ZERO);
			VMAX_W(TEMP_V, src, TEMP_V);
			VSRLI_W(TEMP_V, TEMP_V, 23);
		}
		else
			VSRLI_W(TEMP_V, src, 24);
		VPICKEV_B(TEMP_V, TEMP_V, TEMP_V);
		VPICKEV_B(dest, TEMP_V, TEMP_V);
		break;
	case IROP_Vec4Unpack8To32:
		VSLLWIL_HU_BU(dest, src, 0);
		VSLLWIL_WU_HU(dest, dest, 0);
		VSLLI_W(dest, dest, 24);
		break;
	case IROP_Vec4DuplicateUpperBitsAndShift1:
		VSRLI_W(TEMP_V, src, 16);
		VOR_V(TEMP_V, TEMP_V, src);
		VSRLI_W(dest, TEMP_V, 8);
		VOR_V(dest, dest, TEMP_V);
		VSRLI_W(dest, dest, 1);
		break;
	default:
		jit_comp_generic(inst);
		break;
	}
}

#endif
