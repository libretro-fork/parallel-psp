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
#include <string.h>

#include "Core/Core.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/IR/IRNative.h"
#include "Core/MIPS/IR/IRRegCache.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MIPS/MIPSTables.h"

/* ---- Functions of the core ---- */

/* Everything in MIPSState, for a function of the core */
static void call_begin(void)
{
	regs_flush_all();
	jit_save_statics();
}

static void call(const void *func)
{
	QuickCallFunction(func, SCRATCH2);
	jit_load_statics();
}

static void call_with(const void *func, u32 arg)
{
	call_begin();
	LI(ARG_REG, (u64)(s64)(s32)arg);
	call(func);
}

/* 0, or the PC where it goes on */
static u32 interpret_inst(u64 value)
{
	IRInst inst[2];

	memset(inst, 0, sizeof(inst));
	memcpy(&inst[0], &value, sizeof(value));
	/* Whatever that returns */
	inst[1].op = IROP_ExitToPC;
	return IRInterpret(currentMIPS, inst);
}

void jit_comp_generic(IRInst inst)
{
	u64 value;

	memcpy(&value, &inst, sizeof(inst));
	call_begin();
	LI_TEMP(ARG_REG, value, SCRATCH2);
	QuickCallFunction(FN(interpret_inst), SCRATCH2);
	/* What loads the static ones leaves ARG_REG alone. */
	jit_load_statics();
	if (ir_meta[inst.op].flags & IRFLAG_EXIT)
		jit_write_exit_if_result();
}

static void comp_interpret(IRInst inst)
{
	/* It's no branch. */
	call_with(FN(mips_interpret_current), inst.constant);
}

static void comp_system(IRInst inst)
{
	switch (inst.op)
	{
	case IROP_Syscall:
	{
		const HLEFunction *func = GetSyscallFunctionData(inst.constant, 0);
		const hle_call_t quick  = func ? GetQuickSyscallFunc(func, inst.constant) : NULL;

		/* After it always comes IROP_ExitToPC, which looks at the state of the core. */
		if (quick)
		{
			call_begin();
			LI_PTR(ARG_REG, func);
			call(FN(quick));
		}
		else if (func)
			call_with(FN(CallSyscall), inst.constant);
		else
			call_with(FN(CallSyscallUnresolvedAtPC), 0);
		break;
	}
	case IROP_SyscallUnresolved:
		call_with(FN(CallSyscallUnresolvedAtPC), inst.constant);
		break;
	case IROP_CallReplacement:
		call_begin();
		call(FN(GetReplacementFunc(inst.constant)->replaceFunc));
		if (ARG_REG != SCRATCH1)
			MV(SCRATCH1, ARG_REG);
		/* dest gets the sign, and the downcount goes down by the absolute value: (x ^ -1) + 1 if it's negative. */
		regs_map(inst);
		SRAIW(regs_R(inst.dest), SCRATCH1, 31);
		XOR(SCRATCH1, SCRATCH1, regs_R(inst.dest));
		SUBW(SCRATCH1, SCRATCH1, regs_R(inst.dest));
		SUB(DOWNCOUNTREG, DOWNCOUNTREG, SCRATCH1);
		break;
	case IROP_Break:
		regs_flush_all();
		native_restore_rounding();
		jit_save_statics();
		jit_mov_from_pc(ARG_REG);
		call(FN(Core_BreakException));
		jit_apply_rounding();
		jit_mov_from_pc(SCRATCH1);
		ADDI(SCRATCH1, SCRATCH1, 4);
		jit_write_exit_scratch();
		break;
	default:
		jit_comp_generic(inst);
		break;
	}
}

/* ---- Values, and what is in MIPSState ---- */

static void comp_basic(IRInst inst)
{
	switch (inst.op)
	{
	case IROP_SetConst:
		regs_set_imm(inst.dest, inst.constant);
		break;
	case IROP_SetConstF:
		regs_map(inst);
		if (inst.constant == 0)
			FMV_W_X(regs_F(inst.dest), R_ZERO);
		else
		{
			float value;

			memcpy(&value, &inst.constant, sizeof(value));
			QuickFLI(regs_F(inst.dest), value, SCRATCH1);
		}
		break;
	case IROP_Downcount:
		if (inst.constant <= 2048)
			ADDI(DOWNCOUNTREG, DOWNCOUNTREG, -(s32)inst.constant);
		else
		{
			LI_TEMP(SCRATCH1, inst.constant, SCRATCH2);
			SUB(DOWNCOUNTREG, DOWNCOUNTREG, SCRATCH1);
		}
		break;
	case IROP_SetPC:
		regs_map(inst);
		jit_mov_to_pc(regs_R(inst.src1));
		break;
	case IROP_SetPCConst:
		LI(SCRATCH1, (u64)(s64)(s32)inst.constant);
		jit_mov_to_pc(SCRATCH1);
		break;
	default:
		jit_comp_generic(inst);
		break;
	}
}

static void move_gpr(IRReg dest, IRReg src)
{
	MV(regs_R(dest), regs_R(src));
	regs_mark_dirty(dest, regs_is_normalized(src));
}

static void comp_transfer(IRInst inst)
{
	switch (inst.op)
	{
	case IROP_SetCtrlVFPU:
		regs_set_imm(IRREG_VFPU_CTRL_BASE + inst.dest, inst.constant);
		break;
	case IROP_SetCtrlVFPUReg:
		regs_map(inst);
		move_gpr(IRREG_VFPU_CTRL_BASE + inst.dest, inst.src1);
		break;
	case IROP_SetCtrlVFPUFReg:
		regs_map(inst);
		FMV_X_W(regs_R(IRREG_VFPU_CTRL_BASE + inst.dest), regs_F(inst.src1));
		regs_mark_dirty(IRREG_VFPU_CTRL_BASE + inst.dest, true);
		break;
	case IROP_FpCondFromReg:
		regs_map_with(inst, IRREG_FPCOND, 1, MAP_NOINIT);
		move_gpr(IRREG_FPCOND, inst.src1);
		break;
	case IROP_FpCondToReg:
		regs_map_with(inst, IRREG_FPCOND, 1, MAP_INIT);
		move_gpr(inst.dest, IRREG_FPCOND);
		break;
	case IROP_FpCtrlFromReg:
		regs_map_with(inst, IRREG_FPCOND, 1, MAP_NOINIT);
		LI(SCRATCH1, 0x0181FFFF);
		AND(SCRATCH1, regs_R(inst.src1), SCRATCH1);
		native_get_bit(regs_R(IRREG_FPCOND), SCRATCH1, 23);
		SW(SCRATCH1, CTXREG, IRREG_FCR31 * 4);
		regs_mark_dirty(IRREG_FPCOND, true);
		break;
	case IROP_FpCtrlToReg:
		regs_map_with(inst, IRREG_FPCOND, 1, MAP_INIT);
		/* fcr31 with the condition in it, there as well */
		LW(SCRATCH1, CTXREG, IRREG_FCR31 * 4);
		LI(SCRATCH2, (u64)(s64)~(1 << 23));
		AND(SCRATCH1, SCRATCH1, SCRATCH2);
		ANDI(SCRATCH2, regs_R(IRREG_FPCOND), 1);
		SLLI(SCRATCH2, SCRATCH2, 23);
		OR(regs_R(inst.dest), SCRATCH1, SCRATCH2);
		SW(regs_R(inst.dest), CTXREG, IRREG_FCR31 * 4);
		regs_mark_dirty(inst.dest, true);
		break;
	case IROP_VfpuCtrlToReg:
		regs_map(inst);
		move_gpr(inst.dest, IRREG_VFPU_CTRL_BASE + inst.src1);
		break;
	case IROP_FMovFromGPR:
		if (regs_is_imm(inst.src1) && regs_get_imm(inst.src1) == 0)
		{
			regs_map_fpr(inst.dest, MAP_NOINIT);
			FMV_W_X(regs_F(inst.dest), R_ZERO);
		}
		else
		{
			regs_map(inst);
			FMV_W_X(regs_F(inst.dest), regs_R(inst.src1));
		}
		break;
	case IROP_FMovToGPR:
		regs_map(inst);
		FMV_X_W(regs_R(inst.dest), regs_F(inst.src1));
		regs_mark_dirty(inst.dest, true);
		break;
	default:
		jit_comp_generic(inst);
		break;
	}
}

static void comp_rounding_mode(IRInst inst)
{
	if (inst.op == IROP_RestoreRoundingMode)
		native_restore_rounding();
	else if (inst.op == IROP_ApplyRoundingMode)
		jit_apply_rounding();
	/* Nothing for the other one: what rounds looks at the mode when it runs. */
}

/* ---- Integers ---- */

/* Sign-extended, so that it can be compared. It goes to temp if what is there has to stay: that's so for a pointer (the
 * stack pointer in LittleBigPlanet), and if it's reg dest too. */
static int normalize(IRReg reg, IRReg dest, int temp)
{
	if (regs_is_imm(reg) && regs_get_imm(reg) == 0)
		return R_ZERO;
	return regs_normalize(reg, regs_is_pointer(reg) || reg == dest ? temp : INVALID_REG);
}

/* dest = src1, if that's another one */
static void comp_move(IRInst inst)
{
	if (inst.dest != inst.src1)
	{
		regs_map(inst);
		move_gpr(inst.dest, inst.src1);
	}
}

static void comp_arith(IRInst inst)
{
	s32 value = (s32)inst.constant;
	int dest;

	/* Subtracting a constant that is small enough is adding the negative one. */
	if (inst.op == IROP_SubConst && value >= -2047 && value <= 2048)
	{
		inst.op = IROP_AddConst;
		value   = -value;
	}
	/* As for the stack pointer */
	if (inst.op == IROP_AddConst && value >= -2048 && value <= 2047 && inst.dest == inst.src1 && regs_is_pointer(inst.dest))
	{
		regs_mark_pointer_dirty(inst.dest);
		ADDI(regs_RPtr(inst.dest), regs_RPtr(inst.dest), value);
		return;
	}

	regs_map(inst);
	dest = regs_R(inst.dest);
	switch (inst.op)
	{
	case IROP_Add:
		ADDW(dest, regs_R(inst.src1), regs_R(inst.src2));
		break;
	case IROP_Sub:
		SUBW(dest, regs_R(inst.src1), regs_R(inst.src2));
		break;
	case IROP_AddConst:
		if (value >= -2048 && value <= 2047)
			ADDIW(dest, regs_R(inst.src1), value);
		else
		{
			LI(SCRATCH1, (u64)(s64)value);
			ADDW(dest, regs_R(inst.src1), SCRATCH1);
		}
		break;
	case IROP_SubConst:
		LI(SCRATCH1, (u64)(s64)value);
		SUBW(dest, regs_R(inst.src1), SCRATCH1);
		break;
	default: /* IROP_Neg */
		SUBW(dest, R_ZERO, regs_R(inst.src1));
		break;
	}
	regs_mark_dirty(inst.dest, true);
}

static void comp_logic(IRInst inst)
{
	const u32 value = inst.constant;
	bool normalized = false;
	int dest, src;

	if (inst.src1 == inst.src2)
	{
		if (inst.op == IROP_Xor)
		{
			regs_set_imm(inst.dest, 0);
			return;
		}
		if (inst.op == IROP_And || inst.op == IROP_Or)
		{
			comp_move(inst);
			return;
		}
	}

	switch (inst.op)
	{
	case IROP_Or:
		normalized = regs_is_normalized(inst.src1) && regs_is_normalized(inst.src2);
		break;
	case IROP_AndConst:
		/* Without the sign it is. */
		normalized = !(value & 0x80000000) || regs_is_normalized(inst.src1);
		break;
	case IROP_OrConst:
		normalized = regs_is_normalized(inst.src1);
		break;
	}

	regs_map(inst);
	dest = regs_R(inst.dest);
	src  = regs_R(inst.src1);
	if (inst.op == IROP_AndConst || inst.op == IROP_OrConst || inst.op == IROP_XorConst)
	{
		const bool fits = LOGIC_IMM_FITS(value);

		if (!fits)
			LI(SCRATCH1, (u64)(s64)(s32)value);
		if (inst.op == IROP_AndConst)
		{
			if (fits)
				ANDI(dest, src, value);
			else
				AND(dest, src, SCRATCH1);
		}
		else if (inst.op == IROP_OrConst)
		{
			if (fits)
				ORI(dest, src, value);
			else
				OR(dest, src, SCRATCH1);
		}
		else if (fits)
			XORI(dest, src, value);
		else
			XOR(dest, src, SCRATCH1);
	}
	else if (inst.op == IROP_And)
		AND(dest, src, regs_R(inst.src2));
	else if (inst.op == IROP_Or)
		OR(dest, src, regs_R(inst.src2));
	else if (inst.op == IROP_Xor)
		XOR(dest, src, regs_R(inst.src2));
	else
		NOT(dest, src);
	regs_mark_dirty(inst.dest, normalized);
}

/* What is done with one, or with one and the bits of another, natively */
static void comp_bits(IRInst inst)
{
	bool normalized = true;
	int dest, src;

	regs_map(inst);
	dest = regs_R(inst.dest);
	src  = regs_R(inst.src1);
	switch (inst.op)
	{
	case IROP_Ext8to32:
		native_sext_b(dest, src);
		break;
	case IROP_Ext16to32:
		native_sext_h(dest, src);
		break;
	case IROP_ReverseBits:
		native_reverse_bits(dest, src);
		break;
	case IROP_BSwap16:
		native_swap_bytes16(dest, src);
		break;
	case IROP_BSwap32:
		normalized = native_swap_bytes(dest, src);
		break;
	default: /* IROP_Clz */
		native_count_zeros(dest, src);
		break;
	}
	regs_mark_dirty(inst.dest, normalized);
}

static void comp_shift(IRInst inst)
{
	int dest, src;

	regs_map(inst);
	dest = regs_R(inst.dest);
	src  = regs_R(inst.src1);
	switch (inst.op)
	{
	case IROP_Shl:
		SLLW(dest, src, regs_R(inst.src2));
		break;
	case IROP_Shr:
		SRLW(dest, src, regs_R(inst.src2));
		break;
	case IROP_Sar:
		SRAW(dest, src, regs_R(inst.src2));
		break;
	default: /* IROP_Ror */
		native_rotate(dest, src, regs_R(inst.src2));
		break;
	}
	regs_mark_dirty(inst.dest, true);
}

static void comp_shift_imm(IRInst inst)
{
	int amount = inst.src2;
	int dest, src;

	if (amount == 0)
	{
		comp_move(inst);
		return;
	}
	/* That should not be, but a pass of the IR could do it. */
	if (amount >= 32)
	{
		if (inst.op == IROP_ShlImm || inst.op == IROP_ShrImm)
		{
			regs_set_imm(inst.dest, 0);
			return;
		}
		amount = inst.op == IROP_SarImm ? 31 : amount & 31;
	}

	regs_map(inst);
	dest = regs_R(inst.dest);
	src  = regs_R(inst.src1);
	switch (inst.op)
	{
	case IROP_ShlImm:
		SLLIW(dest, src, amount);
		break;
	case IROP_ShrImm:
		SRLIW(dest, src, amount);
		break;
	case IROP_SarImm:
		SRAIW(dest, src, amount);
		break;
	default: /* IROP_RorImm */
		native_rotate_imm(dest, src, amount);
		break;
	}
	regs_mark_dirty(inst.dest, true);
}

static void comp_compare(IRInst inst)
{
	regs_map(inst);
	/* This is fine without a sign as well: the larger half only gets larger. */
	if (inst.op == IROP_Slt || inst.op == IROP_SltU)
	{
		const int lhs = normalize(inst.src1, 0, SCRATCH1);
		const int rhs = normalize(inst.src2, 0, SCRATCH2);

		if (inst.op == IROP_Slt)
			SLT(regs_R(inst.dest), lhs, rhs);
		else
			SLTU(regs_R(inst.dest), lhs, rhs);
	}
	regs_mark_dirty(inst.dest, true);
}

static void comp_compare_const(IRInst inst)
{
	const s32 value = (s32)inst.constant;
	int lhs;

	if (value == 0 && inst.op == IROP_SltUConst)
	{
		regs_set_imm(inst.dest, 0);
		return;
	}

	regs_map(inst);
	if (value == 0)
	{
		/* That's the sign. */
		SRLIW(regs_R(inst.dest), regs_R(inst.src1), 31);
		regs_mark_dirty(inst.dest, true);
		return;
	}

	lhs = normalize(inst.src1, inst.dest, SCRATCH1);
	if (value >= -2048 && value <= 2047)
	{
		if (inst.op == IROP_SltConst)
			SLTI(regs_R(inst.dest), lhs, value);
		else
			SLTIU(regs_R(inst.dest), lhs, value);
	}
	else
	{
		LI(SCRATCH2, (u64)(s64)value);
		if (inst.op == IROP_SltConst)
			SLT(regs_R(inst.dest), lhs, SCRATCH2);
		else
			SLTU(regs_R(inst.dest), lhs, SCRATCH2);
	}
	regs_mark_dirty(inst.dest, true);
}

static void comp_cond_move(IRInst inst)
{
	FixupBranch skip;
	int reg;

	if (inst.dest == inst.src2)
		return;
	/* The upper half doesn't have to be what it should, after an XOR for example. */
	regs_map(inst);
	reg  = normalize(inst.src1, 0, SCRATCH1);
	skip = inst.op == IROP_MovZ ? BNEZ(reg) : BEQZ(reg);
	MV(regs_R(inst.dest), regs_R(inst.src2));
	SetJumpTarget(skip);
}

static void comp_min_max(IRInst inst)
{
	int lhs, rhs;

	if (inst.src1 == inst.src2)
	{
		comp_move(inst);
		return;
	}
	regs_map(inst);
	lhs = normalize(inst.src1, 0, SCRATCH1);
	rhs = normalize(inst.src2, 0, SCRATCH2);
	if (inst.op == IROP_Max)
		native_max(regs_R(inst.dest), lhs, rhs);
	else
		native_min(regs_R(inst.dest), lhs, rhs);
	regs_mark_dirty(inst.dest, true);
}

/* LO and HI are the halves of one reg. */
static void comp_hilo(IRInst inst)
{
	switch (inst.op)
	{
	case IROP_MtLo:
		regs_map_with(inst, IRREG_LO, 2, MAP_DIRTY);
		native_set_lo(regs_R(IRREG_LO), regs_R(inst.src1));
		break;
	case IROP_MtHi:
		regs_map_with(inst, IRREG_LO, 2, MAP_DIRTY);
		native_set_hi(regs_R(IRREG_LO), regs_R(inst.src1));
		break;
	case IROP_MfLo:
		regs_map_with(inst, IRREG_LO, 2, MAP_INIT);
		MV(regs_R(inst.dest), regs_R(IRREG_LO));
		break;
	default: /* IROP_MfHi */
		regs_map_with(inst, IRREG_LO, 2, MAP_INIT);
		SRAI(regs_R(inst.dest), regs_R(IRREG_LO), 32);
		regs_mark_dirty(inst.dest, true);
		break;
	}
}

/* TODO: HI isn't always needed. */
static void comp_mult(IRInst inst)
{
	const bool first = inst.op == IROP_Mult || inst.op == IROP_MultU;
	int lo, product;

	regs_map_with(inst, IRREG_LO, 2, first ? MAP_NOINIT : MAP_DIRTY);
	lo      = regs_R(IRREG_LO);
	product = first ? lo : SCRATCH1;
	if (inst.op == IROP_MultU || inst.op == IROP_MaddU || inst.op == IROP_MsubU)
		native_multiply_unsigned(product, regs_R(inst.src1), regs_R(inst.src2));
	else
	{
		const int lhs = normalize(inst.src1, 0, SCRATCH1);

		MUL(product, lhs, normalize(inst.src2, 0, SCRATCH2));
	}
	if (inst.op == IROP_Madd || inst.op == IROP_MaddU)
		ADD(lo, lo, SCRATCH1);
	else if (!first)
		SUB(lo, lo, SCRATCH1);
}

static void comp_div(IRInst inst)
{
	int lhs, rhs;

	regs_map_with(inst, IRREG_LO, 2, MAP_NOINIT);
	lhs = normalize(inst.src1, 0, SCRATCH1);
	rhs = normalize(inst.src2, 0, SCRATCH2);
	if (inst.op == IROP_Div)
		native_divide(regs_R(IRREG_LO), lhs, rhs);
	else
		native_divide_unsigned(regs_R(IRREG_LO), lhs, rhs);
}

/* ---- Exits ---- */

static void comp_exit(IRInst inst)
{
	int reg;

	switch (inst.op)
	{
	case IROP_ExitToConst:
		regs_flush_all();
		jit_write_exit(inst.constant);
		break;
	case IROP_ExitToReg:
		reg = regs_map_gpr(inst.src1, MAP_INIT);
		regs_flush_all();
		MV(SCRATCH1, reg);
		jit_write_exit_scratch();
		break;
	case IROP_ExitToPC:
		regs_flush_all();
		jit_write_exit_checked();
		break;
	default:
		jit_comp_generic(inst);
		break;
	}
}

static void comp_exit_if(IRInst inst)
{
	FixupBranch stay;
	int lhs, rhs;

	regs_map(inst);
	/* What flushes uses SCRATCH1, but not the return address. */
	if (inst.op == IROP_ExitToConstIfEq || inst.op == IROP_ExitToConstIfNeq)
	{
		lhs = normalize(inst.src1, 0, R_RA);
		rhs = normalize(inst.src2, 0, SCRATCH2);
	}
	else
	{
		lhs = normalize(inst.src1, 0, SCRATCH2);
		rhs = R_ZERO;
	}
	regs_flush_all();

	switch (inst.op)
	{
	case IROP_ExitToConstIfEq:
		stay = BNE(lhs, rhs);
		break;
	case IROP_ExitToConstIfNeq:
		stay = BEQ(lhs, rhs);
		break;
	case IROP_ExitToConstIfGtZ:
		stay = BGE(rhs, lhs);
		break;
	case IROP_ExitToConstIfGeZ:
		stay = BLT(lhs, rhs);
		break;
	case IROP_ExitToConstIfLtZ:
		stay = BGE(lhs, rhs);
		break;
	default: /* IROP_ExitToConstIfLeZ */
		stay = BLT(rhs, lhs);
		break;
	}
	jit_write_exit(inst.constant);
	SetJumpTarget(stay);
}

/* ---- Memory ---- */

/* The reg with the address, to which the rest in *offset is added. range more have to be in reach as well.
 * as_value: src1 isn't changed, for when it's what is written there. */
static int map_address(IRInst inst, bool as_value)
{
	if (inst.src1 == MIPS_REG_ZERO)
		return MEMBASEREG;
	if (!as_value)
		return regs_map_gpr_as_pointer(inst.src1);
	regs_map_gpr(inst.src1, MAP_INIT);
	native_add_u32(SCRATCH1, regs_R(inst.src1), MEMBASEREG);
	return SCRATCH1;
}

static int adjust_address(int reg, s32 *offset, int range)
{
	if (*offset >= -2048 && *offset + range <= 2047)
		return reg;
	/* If it's that negative, it's a constant that is a kernel address. */
	if ((*offset & 0xC0000000) == 0x80000000)
		LI(SCRATCH2, (u32)*offset);
	else
		LI(SCRATCH2, (u64)(s64)*offset);
	ADD(SCRATCH1, reg, SCRATCH2);
	*offset = 0;
	return SCRATCH1;
}

static void comp_load(IRInst inst)
{
	s32 offset = (s32)inst.constant;
	int address, dest;

	regs_lock_gpr(inst.dest, inst.src1, IRREG_INVALID);
	address = map_address(inst, false);
	/* The address stays in its reg even if it's the same one. */
	dest = regs_map_gpr(inst.dest, MAP_NOINIT);
	regs_mark_dirty(inst.dest, true);
	address = adjust_address(address, &offset, 0);

	switch (inst.op)
	{
	case IROP_Load8:
		LBU(dest, address, offset);
		break;
	case IROP_Load8Ext:
		LB(dest, address, offset);
		break;
	case IROP_Load16:
		LHU(dest, address, offset);
		break;
	case IROP_Load16Ext:
		LH(dest, address, offset);
		break;
	case IROP_Load32:
		LW(dest, address, offset);
		break;
	case IROP_Load32Linked:
		if (inst.dest != MIPS_REG_ZERO)
			LW(dest, address, offset);
		regs_set_imm(IRREG_LLBIT, 1);
		break;
	}
}

static void comp_store(IRInst inst)
{
	s32 offset = (s32)inst.constant;
	int address, value;

	regs_lock_gpr(inst.dest, inst.src1, IRREG_INVALID);
	address = map_address(inst, inst.dest == inst.src1);
	value   = regs_try_map_temp_imm(inst.dest);
	if (value == INVALID_REG)
		value = regs_map_gpr(inst.dest, MAP_INIT);
	address = adjust_address(address, &offset, 0);

	if (inst.op == IROP_Store8)
		SB(value, address, offset);
	else if (inst.op == IROP_Store16)
		SH(value, address, offset);
	else
		SW(value, address, offset);
}

static void comp_cond_store(IRInst inst)
{
	s32 offset = (s32)inst.constant;
	FixupBranch failed;
	int address;

	regs_lock_gpr(IRREG_LLBIT, inst.dest, inst.src1);
	address = map_address(inst, inst.dest == inst.src1);
	regs_map_gpr(inst.dest, inst.dest == MIPS_REG_ZERO ? MAP_INIT : MAP_DIRTY);
	regs_map_gpr(IRREG_LLBIT, MAP_INIT);
	address = adjust_address(address, &offset, 0);

	failed = BEQZ(regs_R(IRREG_LLBIT));
	SW(regs_R(inst.dest), address, offset);
	if (inst.dest != MIPS_REG_ZERO)
	{
		FixupBranch done;

		LI(regs_R(inst.dest), 1);
		done = J();
		SetJumpTarget(failed);
		LI(regs_R(inst.dest), 0);
		SetJumpTarget(done);
	}
	else
		SetJumpTarget(failed);
}

static void comp_fload(IRInst inst)
{
	s32 offset = (s32)inst.constant;
	const int address = adjust_address(map_address(inst, false), &offset, 0);

	FLW(regs_map_fpr(inst.dest, MAP_NOINIT), address, offset);
}

static void comp_fstore(IRInst inst)
{
	s32 offset = (s32)inst.constant;
	const int address = adjust_address(map_address(inst, false), &offset, 0);

	FSW(regs_map_fpr(inst.dest, MAP_INIT), address, offset);
}

static void comp_vec_load(IRInst inst)
{
	s32 offset = (s32)inst.constant;
	const int address = adjust_address(map_address(inst, false), &offset, 12);
	int i;

#if PPSSPP_ARCH(LOONGARCH64)
	if (ir_regs.simd)
	{
		VLD(EncodeRegToV(regs_map_vec4(inst.dest, MAP_NOINIT)), address, offset);
		return;
	}
#endif
	/* One can push out the one before. */
	for (i = 0; i < 4; i++)
		FLW(regs_map_fpr(inst.dest + i, MAP_NOINIT), address, offset + 4 * i);
}

static void comp_vec_store(IRInst inst)
{
	s32 offset = (s32)inst.constant;
	const int address = adjust_address(map_address(inst, false), &offset, 12);
	int i;

#if PPSSPP_ARCH(LOONGARCH64)
	if (ir_regs.simd)
	{
		VST(EncodeRegToV(regs_map_vec4(inst.dest, MAP_INIT)), address, offset);
		return;
	}
#endif
	for (i = 0; i < 4; i++)
		FSW(regs_map_fpr(inst.dest + i, MAP_INIT), address, offset + 4 * i);
}

/* ---- All of them ---- */

void jit_comp_inst(IRInst inst)
{
	switch (inst.op)
	{
	case IROP_Nop:
		break;
	case IROP_SetConst:
	case IROP_SetConstF:
	case IROP_Downcount:
	case IROP_SetPC:
	case IROP_SetPCConst:
		comp_basic(inst);
		break;
	case IROP_Add:
	case IROP_Sub:
	case IROP_AddConst:
	case IROP_SubConst:
	case IROP_Neg:
		comp_arith(inst);
		break;
	case IROP_And:
	case IROP_Or:
	case IROP_Xor:
	case IROP_AndConst:
	case IROP_OrConst:
	case IROP_XorConst:
	case IROP_Not:
		comp_logic(inst);
		break;
	case IROP_Mov:
		comp_move(inst);
		break;
	case IROP_Ext8to32:
	case IROP_Ext16to32:
	case IROP_ReverseBits:
	case IROP_BSwap16:
	case IROP_BSwap32:
	case IROP_Clz:
		comp_bits(inst);
		break;
	case IROP_Shl:
	case IROP_Shr:
	case IROP_Sar:
	case IROP_Ror:
		comp_shift(inst);
		break;
	case IROP_ShlImm:
	case IROP_ShrImm:
	case IROP_SarImm:
	case IROP_RorImm:
		comp_shift_imm(inst);
		break;
	case IROP_Slt:
	case IROP_SltU:
		comp_compare(inst);
		break;
	case IROP_SltConst:
	case IROP_SltUConst:
		comp_compare_const(inst);
		break;
	case IROP_MovZ:
	case IROP_MovNZ:
		comp_cond_move(inst);
		break;
	case IROP_Max:
	case IROP_Min:
		comp_min_max(inst);
		break;
	case IROP_MtLo:
	case IROP_MtHi:
	case IROP_MfLo:
	case IROP_MfHi:
		comp_hilo(inst);
		break;
	case IROP_Mult:
	case IROP_MultU:
	case IROP_Madd:
	case IROP_MaddU:
	case IROP_Msub:
	case IROP_MsubU:
		comp_mult(inst);
		break;
	case IROP_Div:
	case IROP_DivU:
		comp_div(inst);
		break;
	case IROP_Load8:
	case IROP_Load8Ext:
	case IROP_Load16:
	case IROP_Load16Ext:
	case IROP_Load32:
	case IROP_Load32Linked:
		comp_load(inst);
		break;
	case IROP_LoadFloat:
		comp_fload(inst);
		break;
	case IROP_LoadVec4:
		comp_vec_load(inst);
		break;
	case IROP_Store8:
	case IROP_Store16:
	case IROP_Store32:
		comp_store(inst);
		break;
	case IROP_Store32Conditional:
		comp_cond_store(inst);
		break;
	case IROP_StoreFloat:
		comp_fstore(inst);
		break;
	case IROP_StoreVec4:
		comp_vec_store(inst);
		break;
	case IROP_FAdd:
	case IROP_FSub:
	case IROP_FMul:
	case IROP_FDiv:
	case IROP_FSqrt:
	case IROP_FNeg:
	case IROP_FMin:
	case IROP_FMax:
	case IROP_FMov:
	case IROP_FAbs:
	case IROP_FSign:
	case IROP_FSat0_1:
	case IROP_FSatMinus1_1:
		jit_comp_farith(inst);
		break;
	case IROP_FRound:
	case IROP_FTrunc:
	case IROP_FCeil:
	case IROP_FFloor:
	case IROP_FCvtWS:
	case IROP_FCvtSW:
	case IROP_FCvtScaledWS:
	case IROP_FCvtScaledSW:
		jit_comp_fcvt(inst);
		break;
	case IROP_FCmp:
		jit_comp_fcompare(inst);
		break;
	case IROP_FCmovVfpuCC:
		jit_comp_fcmov_vfpu(inst);
		break;
	case IROP_FCmpVfpuBit:
		jit_comp_fcompare_vfpu(inst);
		break;
	case IROP_FCmpVfpuAggregate:
		jit_comp_fcompare_vfpu_all(inst);
		break;
	case IROP_RestoreRoundingMode:
	case IROP_ApplyRoundingMode:
	case IROP_UpdateRoundingMode:
		comp_rounding_mode(inst);
		break;
	case IROP_SetCtrlVFPU:
	case IROP_SetCtrlVFPUReg:
	case IROP_SetCtrlVFPUFReg:
	case IROP_FpCondFromReg:
	case IROP_FpCondToReg:
	case IROP_FpCtrlFromReg:
	case IROP_FpCtrlToReg:
	case IROP_VfpuCtrlToReg:
	case IROP_FMovFromGPR:
	case IROP_FMovToGPR:
		comp_transfer(inst);
		break;
	case IROP_Vec4Init:
	case IROP_Vec4Shuffle:
	case IROP_Vec4Blend:
	case IROP_Vec4Mov:
	case IROP_Vec4Add:
	case IROP_Vec4Sub:
	case IROP_Vec4Mul:
	case IROP_Vec4Div:
	case IROP_Vec4Scale:
	case IROP_Vec4Neg:
	case IROP_Vec4Abs:
	case IROP_Vec4Dot:
	case IROP_Vec2Unpack16To31:
	case IROP_Vec2Unpack16To32:
	case IROP_Vec4Unpack8To32:
	case IROP_Vec4DuplicateUpperBitsAndShift1:
	case IROP_Vec4Pack31To8:
	case IROP_Vec4Pack32To8:
	case IROP_Vec2Pack31To16:
	case IROP_Vec2Pack32To16:
		jit_comp_vec(inst);
		break;
	case IROP_FSin:
	case IROP_FCos:
	case IROP_FRSqrt:
	case IROP_FRecip:
	case IROP_FAsin:
	case IROP_FVSqrt:
	case IROP_FExp2:
	case IROP_FLog2:
	case IROP_FHalfToFloat:
	case IROP_FSinCos:
		jit_comp_fspecial(inst);
		break;
	case IROP_Interpret:
		comp_interpret(inst);
		break;
	case IROP_Syscall:
	case IROP_SyscallUnresolved:
	case IROP_CallReplacement:
	case IROP_Break:
		comp_system(inst);
		break;
	case IROP_ExitToConst:
	case IROP_ExitToReg:
	case IROP_ExitToPC:
		comp_exit(inst);
		break;
	case IROP_ExitToConstIfEq:
	case IROP_ExitToConstIfNeq:
	case IROP_ExitToConstIfGtZ:
	case IROP_ExitToConstIfGeZ:
	case IROP_ExitToConstIfLtZ:
	case IROP_ExitToConstIfLeZ:
		comp_exit_if(inst);
		break;
	default:
		jit_comp_generic(inst);
		break;
	}
}

#endif
