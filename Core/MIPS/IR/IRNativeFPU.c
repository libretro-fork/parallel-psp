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

#if PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)

#include <stddef.h>

#include "Core/MIPS/IR/IRNative.h"
#include "Core/MIPS/IR/IRRegCache.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MIPS/MIPSVFPUUtils.h"

/* All that it uses, and one more that is free */
static int map_with_temp(IRInst inst)
{
#if PPSSPP_ARCH(LOONGARCH64)
	regs_map(inst);
	return SCRATCHF1;
#else
	return regs_map_with_fpr_temp(inst);
#endif
}

/* ---- One at once ---- */

/* 1 or -1, and 0 for those without an exponent */
static void comp_sign(int dest, int src)
{
	FixupBranch skip;

	native_classify(SCRATCH1, src, CLASS_ZERO | CLASS_DENORMAL);
	SEQZ(SCRATCH1, SCRATCH1);
	skip = BEQZ(SCRATCH1);
	LI_FLOAT(SCRATCH1, 1.0f);
	FMV_X_W(SCRATCH2, src);
	SRAIW(SCRATCH2, SCRATCH2, 31);
	SLLIW(SCRATCH2, SCRATCH2, 31);
	OR(SCRATCH1, SCRATCH1, SCRATCH2);
	SetJumpTarget(skip);
	FMV_W_X(dest, SCRATCH1);
}

/* -NaN is the smallest and NaN the largest, as their bits say. Of 0 and -0 it's the second. */
static void comp_min_max(int dest, int src1, int src2, bool max)
{
	FixupBranch unordered, done, second;

	/* SCRATCH1 = is it the first? */
	native_fcompare(SCRATCH1, src1, src2, IRFCMP_EitherUnordered);
	unordered = BNEZ(SCRATCH1);
	native_fcompare(SCRATCH1, max ? src2 : src1, max ? src1 : src2, IRFCMP_LessOrdered);
	done = J();

	SetJumpTarget(unordered);
	FMV_X_W(SCRATCH1, max ? src2 : src1);
	FMV_X_W(SCRATCH2, max ? src1 : src2);
	/* If both are negative it's the other way round, as they aren't two's complement. */
	AND(R_RA, SCRATCH1, SCRATCH2);
	SRLIW(R_RA, R_RA, 31);
	SLT(SCRATCH1, SCRATCH1, SCRATCH2);
	XOR(SCRATCH1, SCRATCH1, R_RA);
	SetJumpTarget(done);

	if (dest == src1)
	{
		second = BNEZ(SCRATCH1);
		FMV_S(dest, src2);
		SetJumpTarget(second);
		return;
	}
	if (dest != src2)
		FMV_S(dest, src2);
	second = BEQZ(SCRATCH1);
	FMV_S(dest, src1);
	SetJumpTarget(second);
}

void jit_comp_farith(IRInst inst)
{
	int dest, src, temp;

	if (inst.op == IROP_FMov && inst.dest == inst.src1)
		return;
	if (inst.op == IROP_FSat0_1 || inst.op == IROP_FSatMinus1_1)
	{
		temp = map_with_temp(inst);
		native_saturate(regs_F(inst.dest), regs_F(inst.src1), inst.op == IROP_FSatMinus1_1, temp);
		return;
	}

	regs_map(inst);
	dest = regs_F(inst.dest);
	src  = regs_F(inst.src1);
	switch (inst.op)
	{
	case IROP_FAdd:
		FADD_S(dest, src, regs_F(inst.src2));
		break;
	case IROP_FSub:
		FSUB_S(dest, src, regs_F(inst.src2));
		break;
	case IROP_FMul:
		FMUL_S(dest, src, regs_F(inst.src2));
		break;
	case IROP_FDiv:
		FDIV_S(dest, src, regs_F(inst.src2));
		break;
	case IROP_FSqrt:
		FSQRT_S(dest, src);
		break;
	case IROP_FNeg:
		FNEG_S(dest, src);
		break;
	case IROP_FMin:
	case IROP_FMax:
		comp_min_max(dest, src, regs_F(inst.src2), inst.op == IROP_FMax);
		break;
	case IROP_FMov:
		FMV_S(dest, src);
		break;
	case IROP_FAbs:
		FABS_S(dest, src);
		break;
	default: /* IROP_FSign */
		comp_sign(dest, src);
		break;
	}
}

/* TODO: Often there is a transfer from or to a general reg before or after it, which could be one with it. */
void jit_comp_fcvt(IRInst inst)
{
	const int bits = inst.src2 & 0x1F;
	int temp;

	switch (inst.op)
	{
	case IROP_FCvtScaledWS:
		temp = map_with_temp(inst);
		QuickFLI(temp, (float)((u32)1 << bits), SCRATCH1);
		native_scaled_to_int(regs_F(inst.dest), regs_F(inst.src1), temp, inst.src2 >> 6);
		return;
	case IROP_FCvtScaledSW:
		temp = map_with_temp(inst);
		native_int_to_float(regs_F(inst.dest), regs_F(inst.src1));
		QuickFLI(temp, 1.0f / (float)((u32)1 << bits), SCRATCH1);
		FMUL_S(regs_F(inst.dest), regs_F(inst.dest), temp);
		return;
	}

	regs_map(inst);
	if (inst.op == IROP_FCvtSW)
		native_int_to_float(regs_F(inst.dest), regs_F(inst.src1));
	else
		native_float_to_int(regs_F(inst.dest), regs_F(inst.src1), inst.op == IROP_FRound ? 0 : inst.op == IROP_FTrunc ? 1
				: inst.op == IROP_FCeil ? 2 : inst.op == IROP_FFloor ? 3 : NATIVE_ROUND_CURRENT);
}

/* ---- Compare ---- */

void jit_comp_fcompare(IRInst inst)
{
	if (inst.dest == IRFCMP_False)
	{
		regs_set_imm(IRREG_FPCOND, 0);
		return;
	}
	regs_map_with(inst, IRREG_FPCOND, 1, MAP_NOINIT);
	native_fcompare(regs_R(IRREG_FPCOND), regs_F(inst.src1), regs_F(inst.src2), inst.dest);
	regs_mark_dirty(IRREG_FPCOND, true);
}

void jit_comp_fcmov_vfpu(IRInst inst)
{
	FixupBranch skip;

	regs_map_with(inst, IRREG_VFPU_CC, 1, MAP_INIT);
	native_get_bit(SCRATCH1, regs_R(IRREG_VFPU_CC), inst.src2 & 0xF);
	skip = inst.src2 >> 7 ? BEQZ(SCRATCH1) : BNEZ(SCRATCH1);
	FMV_S(regs_F(inst.dest), regs_F(inst.src1));
	SetJumpTarget(skip);
}

/* One lane of vcmp */
void jit_comp_fcompare_vfpu(IRInst inst)
{
	const int condition = inst.dest & 0xF;
	const int bit = inst.dest >> 4;
	int cc;

	regs_map_gpr(IRREG_VFPU_CC, MAP_DIRTY);
	switch (condition)
	{
	case VC_EQ:
	case VC_NE:
		regs_map(inst);
		native_fcompare(SCRATCH1, regs_F(inst.src1), regs_F(inst.src2), IRFCMP_EqualOrdered);
		/* NaN isn't equal. */
		if (condition == VC_NE)
			SEQZ(SCRATCH1, SCRATCH1);
		break;
	case VC_LT:
		regs_map(inst);
		native_fcompare(SCRATCH1, regs_F(inst.src1), regs_F(inst.src2), IRFCMP_LessOrdered);
		break;
	case VC_LE:
		regs_map(inst);
		native_fcompare(SCRATCH1, regs_F(inst.src1), regs_F(inst.src2), IRFCMP_LessEqualOrdered);
		break;
	case VC_GT:
		regs_map(inst);
		native_fcompare(SCRATCH1, regs_F(inst.src2), regs_F(inst.src1), IRFCMP_LessOrdered);
		break;
	case VC_GE:
		regs_map(inst);
		native_fcompare(SCRATCH1, regs_F(inst.src2), regs_F(inst.src1), IRFCMP_LessEqualOrdered);
		break;
	case VC_TR:
	case VC_FL:
		LI(SCRATCH1, condition == VC_TR);
		break;
	default:
	{
		/* VC_EZ, VC_EN, VC_EI and VC_ES, and with 4 the opposite */
		static const u16 classes[4] = { CLASS_ZERO, CLASS_NAN, CLASS_INF, CLASS_INF | CLASS_NAN };

		regs_map_fpr(inst.src1, MAP_INIT);
		native_classify(SCRATCH1, regs_F(inst.src1), classes[condition & 3]);
		if (condition & 4)
			SEQZ(SCRATCH1, SCRATCH1);
		else
			SNEZ(SCRATCH1, SCRATCH1);
		break;
	}
	}

	cc = regs_R(IRREG_VFPU_CC);
	ANDI(cc, cc, ~(1 << bit));
	if (bit != 0)
		SLLI(SCRATCH1, SCRATCH1, bit);
	OR(cc, cc, SCRATCH1);
}

/* Any (bit 4) and all (bit 5) of the lanes in dest */
void jit_comp_fcompare_vfpu_all(IRInst inst)
{
	int cc;

	regs_map_gpr(IRREG_VFPU_CC, MAP_DIRTY);
	cc = regs_R(IRREG_VFPU_CC);
	ANDI(SCRATCH1, cc, inst.dest);
	if (inst.dest == 1)
	{
		/* Both are the same. */
		SUB(SCRATCH1, R_ZERO, SCRATCH1);
		ANDI(SCRATCH1, SCRATCH1, 0x30);
	}
	else
	{
		FixupBranch none = BEQZ(SCRATCH1);

		ADDI(SCRATCH1, SCRATCH1, -inst.dest);
		SEQZ(SCRATCH1, SCRATCH1);
		SLLI(SCRATCH1, SCRATCH1, 5);
		ORI(SCRATCH1, SCRATCH1, 0x10);
		SetJumpTarget(none);
	}
	ANDI(cc, cc, ~0x30);
	OR(cc, cc, SCRATCH1);
}

/* ---- Functions ---- */

static void call_with(const void *func, IRReg src)
{
	regs_flush_before_call();
	/* It can be in one that survives the call. */
	if (!regs_is_fpr_mapped(src))
		FLW(FARG_REG, CTXREG, regs_offset(src + 32));
#if PPSSPP_ARCH(LOONGARCH64)
	else if (regs_fpr_lane(src) != 0)
		VREPLVEI_W(EncodeRegToV(FARG_REG), EncodeRegToV(regs_F(src)), regs_fpr_lane(src));
#endif
	else
		FMV_S(FARG_REG, regs_F(src));
	QuickCallFunction(func, SCRATCH1);
}

void jit_comp_fspecial(IRInst inst)
{
	const void *func = NULL;

	switch (inst.op)
	{
	case IROP_FSin:
		func = FN(vfpu_sin);
		break;
	case IROP_FCos:
		func = FN(vfpu_cos);
		break;
	case IROP_FRSqrt:
		func = FN(vfpu_rsqrt);
		break;
	case IROP_FRecip:
		func = FN(vfpu_rcp);
		break;
	case IROP_FAsin:
		func = FN(vfpu_asin);
		break;
	case IROP_FVSqrt:
		func = FN(vfpu_sqrt);
		break;
	case IROP_FExp2:
		func = FN(vfpu_exp2);
		break;
	case IROP_FLog2:
		func = FN(vfpu_log2);
		break;
	case IROP_FHalfToFloat:
		func = inst.src2 ? FN(vfpu_h2f_upper) : FN(vfpu_h2f_lower);
		break;
	}

	if (func)
	{
		call_with(func, inst.src1);
		regs_map_fpr(inst.dest, MAP_NOINIT);
		if (regs_F(inst.dest) != FARG_REG)
			FMV_S(regs_F(inst.dest), FARG_REG);
		return;
	}

	/* IROP_FSinCos: the cosine is in the upper half. */
	call_with(FN(vfpu_sincos_packed), inst.src1);
	FMV_X_D(SCRATCH1, FARG_REG);
	regs_lock_fpr(inst.dest, inst.dest + 1, IRREG_INVALID, IRREG_INVALID);
	regs_map_fpr(inst.dest, MAP_NOINIT);
	regs_map_fpr(inst.dest + 1, MAP_NOINIT);
	regs_unlock_fpr(inst.dest, inst.dest + 1, IRREG_INVALID, IRREG_INVALID);
	FMV_W_X(regs_F(inst.dest), SCRATCH1);
	SRLI(SCRATCH1, SCRATCH1, 32);
	FMV_W_X(regs_F(inst.dest + 1), SCRATCH1);
}

/* ---- Four at once, each in its own native reg ---- */

static bool overlap(int reg1, int count1, int reg2, int count2)
{
	return reg1 < reg2 + count2 && reg1 + count1 > reg2;
}

static void comp_vec_init(IRInst inst)
{
	/* Which lanes aren't 0 */
	static const u8 lanes[] = { 0x0, 0xF, 0xF, 0x1, 0x2, 0x4, 0x8 };
	const int set = lanes[inst.src1];
	int first = -1;
	int i;

	for (i = 0; i < 4; i++)
	{
		const int reg = regs_F(inst.dest + i);

		if (!((set >> i) & 1))
			FMV_W_X(reg, R_ZERO);
		else if (first != -1)
			FMV_S(reg, first);
		else
		{
			QuickFLI(reg, inst.src1 == VEC4_AllMinusONE ? -1.0f : 1.0f, SCRATCH1);
			first = reg;
		}
	}
}

/* Where value is from that one on, 4 if it isn't there */
static int find_lane(const int *lanes, int value, int from)
{
	while (from < 4 && lanes[from] != value)
		from++;
	return from;
}

/* Each goes to the one before it, and the first to the last if it's a circle. */
static void move_chained(IRReg dest, int *state, const int *lanes, int count, bool circle, int temp)
{
	const int first = state[lanes[0]];
	int i;

	if (circle)
		FMV_S(temp, regs_F(dest + lanes[0]));
	for (i = 1; i < count; i++)
	{
		FMV_S(regs_F(dest + lanes[i - 1]), regs_F(dest + lanes[i]));
		state[lanes[i - 1]] = state[lanes[i]];
	}
	if (circle)
	{
		FMV_S(regs_F(dest + lanes[count - 1]), temp);
		state[lanes[count - 1]] = first;
	}
}

/* With as few moves as it takes, at most 6 */
static void shuffle_in_place(IRReg dest, int shuffle, int temp)
{
	int state[4], goal[4];
	int i;

	for (i = 0; i < 4; i++)
	{
		state[i] = i;
		goal[i]  = (shuffle >> (i * 2)) & 3;
	}
	for (i = 0; i < 4; i++)
	{
		/* Who needs what is in the next one, this one, and where it's from */
		int chain[4];
		int *start = chain + 2;
		int needed_by;

		if (goal[i] == state[i])
			continue;
		start[0]  = i;
		start[1]  = find_lane(state, goal[i], 0);
		needed_by = find_lane(goal, state[i], i + 1);
		while (start > chain && needed_by != 4 && needed_by != chain[3])
		{
			*--start  = needed_by;
			needed_by = find_lane(goal, state[needed_by], i + 1);
		}
		move_chained(dest, state, start, (int)(chain + 4 - start), needed_by == chain[3], temp);
	}
}

static void comp_vec_assign(IRInst inst)
{
	int i;

	if (inst.op == IROP_Vec4Shuffle && inst.dest == inst.src1)
	{
		const int temp = map_with_temp(inst);

		shuffle_in_place(inst.dest, inst.src2, temp);
		return;
	}
	if (inst.op == IROP_Vec4Mov && inst.dest == inst.src1)
		return;

	regs_map(inst);
	for (i = 0; i < 4; i++)
	{
		if (inst.op == IROP_Vec4Shuffle)
			FMV_S(regs_F(inst.dest + i), regs_F(inst.src1 + ((inst.src2 >> (i * 2)) & 3)));
		else if (inst.op == IROP_Vec4Mov)
			FMV_S(regs_F(inst.dest + i), regs_F(inst.src1 + i));
		else
		{
			/* IROP_Vec4Blend */
			const IRReg src = (inst.constant >> i) & 1 ? inst.src2 : inst.src1;

			if (inst.dest != src)
				FMV_S(regs_F(inst.dest + i), regs_F(src + i));
		}
	}
}

static void comp_vec_arith(IRInst inst)
{
	int i;

	regs_map(inst);
	for (i = 0; i < 4; i++)
	{
		const int dest = regs_F(inst.dest + i);
		const int src  = regs_F(inst.src1 + i);

		switch (inst.op)
		{
		case IROP_Vec4Add:
			FADD_S(dest, src, regs_F(inst.src2 + i));
			break;
		case IROP_Vec4Sub:
			FSUB_S(dest, src, regs_F(inst.src2 + i));
			break;
		case IROP_Vec4Mul:
			FMUL_S(dest, src, regs_F(inst.src2 + i));
			break;
		case IROP_Vec4Div:
			FDIV_S(dest, src, regs_F(inst.src2 + i));
			break;
		case IROP_Vec4Neg:
			FNEG_S(dest, src);
			break;
		case IROP_Vec4Abs:
			FABS_S(dest, src);
			break;
		default: /* IROP_Vec4Scale: if the scale is in dest, that lane comes last. */
			if (inst.src2 != inst.dest + i)
				FMUL_S(dest, src, regs_F(inst.src2));
			break;
		}
	}
	if (inst.op == IROP_Vec4Scale && overlap(inst.src2, 1, inst.dest, 4))
		FMUL_S(regs_F(inst.src2), regs_F(inst.src1 + inst.src2 - inst.dest), regs_F(inst.src2));
}

static void comp_vec_dot(IRInst inst)
{
	int first = 0;
	int count = 0;
	int dest, i;

	/* A lane that is in dest has to be first. */
	for (i = 0; i < 4; i++)
		if (inst.dest == inst.src1 + i || inst.dest == inst.src2 + i)
		{
			first = i;
			count++;
		}
	if (count > 1)
	{
		jit_comp_generic(inst);
		return;
	}

	regs_map(inst);
	dest = regs_F(inst.dest);
	FMUL_S(dest, regs_F(inst.src1 + first), regs_F(inst.src2 + first));
	for (i = 0; i < 4; i++)
		if (i != first)
			FMADD_S(dest, regs_F(inst.src1 + i), regs_F(inst.src2 + i), dest);
}

static void comp_vec_unpack(IRInst inst)
{
	int i;

	regs_map(inst);
	FMV_X_W(SCRATCH2, regs_F(inst.src1));
	if (inst.op == IROP_Vec4Unpack8To32)
	{
		for (i = 0; i < 4; i++)
		{
			if (i != 0)
				SRLI(SCRATCH1, SCRATCH2, i * 8);
			SLLI(SCRATCH1, i != 0 ? SCRATCH1 : SCRATCH2, 24);
			FMV_W_X(regs_F(inst.dest + i), SCRATCH1);
		}
		return;
	}

	/* IROP_Vec2Unpack16To31 is one less. */
	SLLI(SCRATCH1, SCRATCH2, 16);
	if (inst.op == IROP_Vec2Unpack16To31)
		SRLIW(SCRATCH1, SCRATCH1, 1);
	FMV_W_X(regs_F(inst.dest), SCRATCH1);
	SRLIW(SCRATCH1, SCRATCH2, 16);
	SLLI(SCRATCH1, SCRATCH1, inst.op == IROP_Vec2Unpack16To31 ? 15 : 16);
	FMV_W_X(regs_F(inst.dest + 1), SCRATCH1);
}

static void comp_vec_pack(IRInst inst)
{
	/* From 31 bits negative ones are 0. */
	const bool signs = inst.op == IROP_Vec4Pack31To8 || inst.op == IROP_Vec2Pack31To16;
	const int count  = inst.op == IROP_Vec4Pack31To8 || inst.op == IROP_Vec4Pack32To8 ? 4 : 2;
	const int bits   = 32 / count;
	int temp = INVALID_REG;
	int i;

	regs_map(inst);
	if (signs)
		temp = regs_lock_temp();
	/* All are read before dest is written. */
	for (i = 0; i < count; i++)
	{
		const int reg = i == 0 ? SCRATCH2 : SCRATCH1;

		FMV_X_W(reg, regs_F(inst.src1 + i));
		if (signs)
			native_clamp_to_zero(reg, temp);
		SRLIW(reg, reg, 32 - bits - (signs ? 1 : 0));
		if (i != 0)
		{
			SLLI(SCRATCH1, SCRATCH1, bits * i);
			OR(SCRATCH2, SCRATCH2, SCRATCH1);
		}
	}
	FMV_W_X(regs_F(inst.dest), SCRATCH2);
}

static void comp_vec_duplicate_bits(IRInst inst)
{
	int i;

	regs_map(inst);
	for (i = 0; i < 4; i++)
	{
		FMV_X_W(SCRATCH1, regs_F(inst.src1 + i));
		SRLIW(SCRATCH2, SCRATCH1, 8);
		OR(SCRATCH1, SCRATCH1, SCRATCH2);
		SRLIW(SCRATCH2, SCRATCH1, 16);
		OR(SCRATCH1, SCRATCH1, SCRATCH2);
		SRLIW(SCRATCH1, SCRATCH1, 1);
		FMV_W_X(regs_F(inst.dest + i), SCRATCH1);
	}
}

void jit_comp_vec(IRInst inst)
{
	if (ir_regs.simd)
	{
		native_comp_vec(inst);
		return;
	}

	switch (inst.op)
	{
	case IROP_Vec4Init:
		regs_map(inst);
		comp_vec_init(inst);
		break;
	case IROP_Vec4Shuffle:
	case IROP_Vec4Blend:
	case IROP_Vec4Mov:
		comp_vec_assign(inst);
		break;
	case IROP_Vec4Dot:
		comp_vec_dot(inst);
		break;
	case IROP_Vec2Unpack16To31:
	case IROP_Vec2Unpack16To32:
	case IROP_Vec4Unpack8To32:
		comp_vec_unpack(inst);
		break;
	case IROP_Vec4Pack31To8:
	case IROP_Vec4Pack32To8:
	case IROP_Vec2Pack31To16:
	case IROP_Vec2Pack32To16:
		comp_vec_pack(inst);
		break;
	case IROP_Vec4DuplicateUpperBitsAndShift1:
		comp_vec_duplicate_bits(inst);
		break;
	default:
		comp_vec_arith(inst);
		break;
	}
}

#endif
