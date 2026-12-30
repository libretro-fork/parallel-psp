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

#include "Common/BitScan.h"
#include "Common/CPUDetect.h"
#include "Core/MIPS/ARM/ArmJit.h"
#include "Core/MIPS/ARM/ArmRegCache.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _RD MIPS_GET_RD(op)
#define _FD MIPS_GET_FD(op)
#define _SA MIPS_GET_SA(op)
#define _POS ((op >> 6) & 0x1F)
#define _SIZE ((op >> 11) & 0x1F)

#define DISABLE \
	{ \
		COMP_GENERIC(op); \
		return; \
	}

typedef void (*arith_t)(ARMReg dst, ARMReg src, Operand2 op2);
typedef bool (*arith_imm_t)(ARMReg dst, ARMReg src, u32 val);
typedef u32 (*eval_t)(u32 a, u32 b);

static u32 EvalOr(u32 a, u32 b) { return a | b; }
static u32 EvalEor(u32 a, u32 b) { return a ^ b; }
static u32 EvalAnd(u32 a, u32 b) { return a & b; }
static u32 EvalAdd(u32 a, u32 b) { return a + b; }
static u32 EvalSub(u32 a, u32 b) { return a - b; }

static void CompImmLogic(int rs, int rt, u32 uimm, arith_t arith, arith_imm_t try_arith, eval_t eval)
{
	if (gpr_is_imm(rs))
	{
		gpr_set_imm(rt, eval(gpr_get_imm(rs), uimm));
		return;
	}
	gpr_map_dirty_in(rt, rs, true);
	if (!try_arith(gpr_R(rt), gpr_R(rs), uimm))
	{
		gpr_write_imm(SCRATCH1, uimm);
		arith(gpr_R(rt), gpr_R(rs), SCRATCH1);
	}
}

void arm_comp_IType(void *jit, u32 op)
{
	u32 uimm = op & 0xFFFF;
	s32 simm = (s16)(op & 0xFFFF);
	u32 suimm = (u32)(s16)(op & 0xFFFF);

	int rt = _RT;
	int rs = _RS;

	/* noop, won't write to ZERO. */
	if (rt == 0)
		return;

	switch (op >> 26)
	{
	case 8: /* same as addiu? */
	case 9: /* R(rt) = R(rs) + simm; break;	//addiu */
		CompImmLogic(rs, rt, simm, ADD, TryADDI2R, EvalAdd);
		break;

	case 12:
		CompImmLogic(rs, rt, uimm, AND, TryANDI2R, EvalAnd);
		break;
	case 13:
		CompImmLogic(rs, rt, uimm, ORR, TryORI2R, EvalOr);
		break;
	case 14:
		CompImmLogic(rs, rt, uimm, EOR, TryEORI2R, EvalEor);
		break;

	case 10: /* R(rt) = (s32)R(rs) < simm; break; //slti */
	{
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rt, (s32)gpr_get_imm(rs) < simm ? 1 : 0);
			break;
		}
		else if (simm == 0)
		{
			gpr_map_dirty_in(rt, rs, true);
			/* Shift to get the sign bit only (for < 0.) */
			LSR(gpr_R(rt), gpr_R(rs), 31);
			break;
		}
		gpr_map_dirty_in(rt, rs, true);
		if (!TryCMPI2R(gpr_R(rs), simm))
		{
			gpr_write_imm(SCRATCH1, simm);
			CMP(gpr_R(rs), SCRATCH1);
		}
		SetCC(CC_LT);
		MOVI2R(gpr_R(rt), 1);
		SetCC(CC_GE);
		MOVI2R(gpr_R(rt), 0);
		SetCC(CC_AL);
	}
	break;

	case 11: /* R(rt) = R(rs) < suimm; break; //sltiu */
	{
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rt, gpr_get_imm(rs) < suimm ? 1 : 0);
			break;
		}
		gpr_map_dirty_in(rt, rs, true);
		if (!TryCMPI2R(gpr_R(rs), suimm))
		{
			gpr_write_imm(SCRATCH1, suimm);
			CMP(gpr_R(rs), SCRATCH1);
		}
		SetCC(CC_LO);
		MOVI2R(gpr_R(rt), 1);
		SetCC(CC_HS);
		MOVI2R(gpr_R(rt), 0);
		SetCC(CC_AL);
	}
	break;

	case 15: /* R(rt) = uimm << 16;	 //lui */
		gpr_set_imm(rt, uimm << 16);
		break;

	default:
		COMP_GENERIC(op);
		break;
	}
}

void arm_comp_RType2(void *jit, u32 op)
{
	int rs = _RS;
	int rd = _RD;

	/* Don't change $zr. */
	if (rd == 0)
		return;

	switch (op & 63)
	{
	case 22: /* clz */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rd, clz32(gpr_get_imm(rs)));
			break;
		}
		gpr_map_dirty_in(rd, rs, true);
		CLZ(gpr_R(rd), gpr_R(rs));
		break;
	case 23: /* clo */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rd, clz32(~gpr_get_imm(rs)));
			break;
		}
		gpr_map_dirty_in(rd, rs, true);
		MVN(SCRATCH1, gpr_R(rs));
		CLZ(gpr_R(rd), SCRATCH1);
		break;
	default:
		DISABLE;
	}
}

static void CompType3(int rd, int rs, int rt, arith_t arith, arith_imm_t try_arith, eval_t eval, bool symmetric)
{
	if (gpr_is_imm(rs) && gpr_is_imm(rt))
	{
		gpr_set_imm(rd, eval(gpr_get_imm(rs), gpr_get_imm(rt)));
		return;
	}

	if (gpr_is_imm(rt) || (gpr_is_imm(rs) && symmetric))
	{
		int lhs = gpr_is_imm(rs) ? rt : rs;
		int rhs = gpr_is_imm(rs) ? rs : rt;
		u32 rhsImm = gpr_get_imm(rhs);

		gpr_map_dirty_in(rd, lhs, true);
		if (try_arith(gpr_R(rd), gpr_R(lhs), rhsImm))
			return;
		/* If rd is rhs, we may have lost it in the MapDirtyIn().  lhs was kept.
		 * This means the rhsImm value was never flushed to rhs, and would be garbage. */
		if (rd == rhs)
		{
			/* Luckily, it was just an imm. */
			gpr_set_imm(rhs, rhsImm);
		}
	}
	else if (gpr_is_imm(rs) && !symmetric)
	{
		Operand2 op2;
		/* For SUB, we can use RSB as a reverse operation. */
		if (eval == EvalSub && TryMakeOperand2(gpr_get_imm(rs), &op2))
		{
			gpr_map_dirty_in(rd, rt, true);
			RSB(gpr_R(rd), gpr_R(rt), op2);
			return;
		}
	}

	/* Generic solution.  If it's an imm, better to flush at this point. */
	gpr_map_dirty_in_in(rd, rs, rt, true);
	arith(gpr_R(rd), gpr_R(rs), gpr_R(rt));
}

void arm_comp_RType3(void *jit, u32 op)
{
	int rt = _RT;
	int rs = _RS;
	int rd = _RD;

	/* noop, won't write to ZERO. */
	if (rd == 0)
		return;

	switch (op & 63)
	{
	case 10: /* if (!R(rt)) R(rd) = R(rs);       break; //movz */
		if (rd == rs || (gpr_is_imm(rd) && gpr_is_imm(rs) && gpr_get_imm(rd) == gpr_get_imm(rs)))
			break;
		if (!gpr_is_imm(rt))
		{
			Operand2 op2;
			/* Avoid flushing the imm if possible. */
			if (gpr_is_imm(rs) && TryMakeOperand2(gpr_get_imm(rs), &op2))
				gpr_map_dirty_in(rd, rt, false);
			else
			{
				gpr_map_dirty_in_in(rd, rt, rs, false);
				op2 = gpr_R(rs);
			}
			CMP(gpr_R(rt), IMM(0));
			SetCC(CC_EQ);
			MOV(gpr_R(rd), op2);
			SetCC(CC_AL);
		}
		else if (gpr_get_imm(rt) == 0)
		{
			/* Yes, this actually happens. */
			if (gpr_is_imm(rs))
				gpr_set_imm(rd, gpr_get_imm(rs));
			else
			{
				gpr_map_dirty_in(rd, rs, true);
				MOV(gpr_R(rd), gpr_R(rs));
			}
		}
		break;
	case 11: /* if (R(rt)) R(rd) = R(rs);		break; //movn */
		if (rd == rs || (gpr_is_imm(rd) && gpr_is_imm(rs) && gpr_get_imm(rd) == gpr_get_imm(rs)))
			break;
		if (!gpr_is_imm(rt))
		{
			Operand2 op2;
			/* Avoid flushing the imm if possible. */
			if (gpr_is_imm(rs) && TryMakeOperand2(gpr_get_imm(rs), &op2))
				gpr_map_dirty_in(rd, rt, false);
			else
			{
				gpr_map_dirty_in_in(rd, rt, rs, false);
				op2 = gpr_R(rs);
			}
			CMP(gpr_R(rt), IMM(0));
			SetCC(CC_NEQ);
			MOV(gpr_R(rd), op2);
			SetCC(CC_AL);
		}
		else if (gpr_get_imm(rt) != 0)
		{
			/* Yes, this actually happens. */
			if (gpr_is_imm(rs))
				gpr_set_imm(rd, gpr_get_imm(rs));
			else
			{
				gpr_map_dirty_in(rd, rs, true);
				MOV(gpr_R(rd), gpr_R(rs));
			}
		}
		break;

	case 32: /* R(rd) = R(rs) + R(rt);           break; //add */
	case 33: /* R(rd) = R(rs) + R(rt);           break; //addu */
		/* We optimize out 0 as an operand2 ADD. */
		CompType3(rd, rs, rt, ADD, TryADDI2R, EvalAdd, true);
		break;

	case 34: /* R(rd) = R(rs) - R(rt);           break; //sub */
	case 35: /* R(rd) = R(rs) - R(rt);           break; //subu */
		CompType3(rd, rs, rt, SUB, TrySUBI2R, EvalSub, false);
		break;
	case 36: /* R(rd) = R(rs) & R(rt);           break; //and */
		CompType3(rd, rs, rt, AND, TryANDI2R, EvalAnd, true);
		break;
	case 37: /* R(rd) = R(rs) | R(rt);           break; //or */
		CompType3(rd, rs, rt, ORR, TryORI2R, EvalOr, true);
		break;
	case 38: /* R(rd) = R(rs) ^ R(rt);           break; //xor/eor */
		CompType3(rd, rs, rt, EOR, TryEORI2R, EvalEor, true);
		break;

	case 39: /* R(rd) = ~(R(rs) | R(rt));       break; //nor */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
			gpr_set_imm(rd, ~(gpr_get_imm(rs) | gpr_get_imm(rt)));
		else if (gpr_is_imm(rs) || gpr_is_imm(rt))
		{
			int lhs = gpr_is_imm(rs) ? rt : rs;
			int rhs = gpr_is_imm(rs) ? rs : rt;
			u32 rhsImm = gpr_get_imm(rhs);
			Operand2 op2;

			if (TryMakeOperand2(rhsImm, &op2))
				gpr_map_dirty_in(rd, lhs, true);
			else
			{
				gpr_map_dirty_in_in(rd, rs, rt, true);
				op2 = gpr_R(rhs);
			}
			if (rhsImm == 0)
				MVN(gpr_R(rd), gpr_R(lhs));
			else
			{
				ORR(gpr_R(rd), gpr_R(lhs), op2);
				MVN(gpr_R(rd), gpr_R(rd));
			}
		}
		else
		{
			gpr_map_dirty_in_in(rd, rs, rt, true);
			ORR(gpr_R(rd), gpr_R(rs), gpr_R(rt));
			MVN(gpr_R(rd), gpr_R(rd));
		}
		break;

	case 42: /* R(rd) = (int)R(rs) < (int)R(rt); break; //slt */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
			gpr_set_imm(rd, (s32)gpr_get_imm(rs) < (s32)gpr_get_imm(rt));
		else
		{
			CCFlags caseOne = CC_LT;
			CCFlags caseZero = CC_GE;
			Operand2 op2;
			bool negated;

			if (gpr_is_imm(rs) && TryMakeOperand2_AllowNegation(gpr_get_imm(rs), &op2, &negated))
			{
				gpr_map_dirty_in(rd, rt, true);
				if (!negated)
					CMP(gpr_R(rt), op2);
				else
					CMN(gpr_R(rt), op2);

				/* Swap the condition since we swapped the arguments. */
				caseOne = CC_GT;
				caseZero = CC_LE;
			}
			else if (gpr_is_imm(rt) && TryMakeOperand2_AllowNegation(gpr_get_imm(rt), &op2, &negated))
			{
				gpr_map_dirty_in(rd, rs, true);
				if (!negated)
					CMP(gpr_R(rs), op2);
				else
					CMN(gpr_R(rs), op2);
			}
			else
			{
				gpr_map_dirty_in_in(rd, rs, rt, true);
				CMP(gpr_R(rs), gpr_R(rt));
			}

			SetCC(caseOne);
			MOVI2R(gpr_R(rd), 1);
			SetCC(caseZero);
			MOVI2R(gpr_R(rd), 0);
			SetCC(CC_AL);
		}
		break;

	case 43: /* R(rd) = R(rs) < R(rt);           break; //sltu */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
			gpr_set_imm(rd, gpr_get_imm(rs) < gpr_get_imm(rt));
		else
		{
			CCFlags caseOne = CC_LO;
			CCFlags caseZero = CC_HS;
			Operand2 op2;
			bool negated;

			if (gpr_is_imm(rs) && TryMakeOperand2_AllowNegation(gpr_get_imm(rs), &op2, &negated))
			{
				gpr_map_dirty_in(rd, rt, true);
				if (!negated)
					CMP(gpr_R(rt), op2);
				else
					CMN(gpr_R(rt), op2);

				/* Swap the condition since we swapped the arguments. */
				caseOne = CC_HI;
				caseZero = CC_LS;
			}
			else if (gpr_is_imm(rt) && TryMakeOperand2_AllowNegation(gpr_get_imm(rt), &op2, &negated))
			{
				gpr_map_dirty_in(rd, rs, true);
				if (!negated)
					CMP(gpr_R(rs), op2);
				else
					CMN(gpr_R(rs), op2);
			}
			else
			{
				gpr_map_dirty_in_in(rd, rs, rt, true);
				CMP(gpr_R(rs), gpr_R(rt));
			}

			SetCC(caseOne);
			MOVI2R(gpr_R(rd), 1);
			SetCC(caseZero);
			MOVI2R(gpr_R(rd), 0);
			SetCC(CC_AL);
		}
		break;

	case 44: /* R(rd) = max(R(rs), R(rt);        break; //max */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
		{
			gpr_set_imm(rd, (s32)gpr_get_imm(rs) > (s32)gpr_get_imm(rt) ? gpr_get_imm(rs) : gpr_get_imm(rt));
			break;
		}
		gpr_map_dirty_in_in(rd, rs, rt, true);
		CMP(gpr_R(rs), gpr_R(rt));
		SetCC(CC_GT);
		if (rd != rs)
			MOV(gpr_R(rd), gpr_R(rs));
		SetCC(CC_LE);
		if (rd != rt)
			MOV(gpr_R(rd), gpr_R(rt));
		SetCC(CC_AL);
		break;

	case 45: /* R(rd) = min(R(rs), R(rt));       break; //min */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
		{
			gpr_set_imm(rd, (s32)gpr_get_imm(rs) < (s32)gpr_get_imm(rt) ? gpr_get_imm(rs) : gpr_get_imm(rt));
			break;
		}
		gpr_map_dirty_in_in(rd, rs, rt, true);
		CMP(gpr_R(rs), gpr_R(rt));
		SetCC(CC_LT);
		if (rd != rs)
			MOV(gpr_R(rd), gpr_R(rs));
		SetCC(CC_GE);
		if (rd != rt)
			MOV(gpr_R(rd), gpr_R(rt));
		SetCC(CC_AL);
		break;

	default:
		COMP_GENERIC(op);
		break;
	}
}

static void CompShiftImm(u32 op, ShiftType shiftType, int sa)
{
	int rd = _RD;
	int rt = _RT;

	if (gpr_is_imm(rt))
	{
		switch (shiftType)
		{
		case ST_LSL:
			gpr_set_imm(rd, gpr_get_imm(rt) << sa);
			break;
		case ST_LSR:
			gpr_set_imm(rd, gpr_get_imm(rt) >> sa);
			break;
		case ST_ASR:
			gpr_set_imm(rd, (int)gpr_get_imm(rt) >> sa);
			break;
		case ST_ROR:
			gpr_set_imm(rd, (gpr_get_imm(rt) >> sa) | (gpr_get_imm(rt) << (32 - sa)));
			break;
		default:
			DISABLE;
		}
	}
	else
	{
		gpr_map_dirty_in(rd, rt, true);
		MOV(gpr_R(rd), SHIFT(gpr_R(rt), shiftType, sa));
	}
}

static void CompShiftVar(u32 op, ShiftType shiftType)
{
	int rd = _RD;
	int rt = _RT;
	int rs = _RS;

	if (gpr_is_imm(rs))
	{
		int sa = gpr_get_imm(rs) & 0x1F;

		CompShiftImm(op, shiftType, sa);
		return;
	}
	gpr_map_dirty_in_in(rd, rs, rt, true);
	AND(SCRATCH1, gpr_R(rs), IMM(0x1F));
	MOV(gpr_R(rd), SHIFT_R(gpr_R(rt), shiftType, SCRATCH1));
}

void arm_comp_ShiftType(void *jit, u32 op)
{
	int rs = _RS;
	int rd = _RD;
	int fd = _FD;
	int sa = _SA;

	/* noop, won't write to ZERO. */
	if (rd == 0)
		return;

	/* WARNING : ROTR */
	switch (op & 0x3f)
	{
	case 0:
		CompShiftImm(op, ST_LSL, sa);
		break;
	case 2:
		CompShiftImm(op, rs == 1 ? ST_ROR : ST_LSR, sa);
		break;
	case 3:
		CompShiftImm(op, ST_ASR, sa);
		break;
	case 4:
		CompShiftVar(op, ST_LSL);
		break;
	case 6:
		CompShiftVar(op, fd == 1 ? ST_ROR : ST_LSR);
		break;
	case 7:
		CompShiftVar(op, ST_ASR);
		break;

	default:
		COMP_GENERIC(op);
		break;
	}
}

void arm_comp_Special3(void *jit, u32 op)
{
	int rs = _RS;
	int rt = _RT;

	int pos = _POS;
	int size = _SIZE + 1;
	u32 mask = 0xFFFFFFFFU >> (32 - size);

	/* Don't change $zr. */
	if (rt == 0)
		return;

	switch (op & 0x3f)
	{
	case 0x0: /* ext */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rt, (gpr_get_imm(rs) >> pos) & mask);
			return;
		}

		gpr_map_dirty_in(rt, rs, true);
		UBFX(gpr_R(rt), gpr_R(rs), pos, size);
		break;

	case 0x4: /* ins */
	{
		u32 sourcemask = mask >> pos;
		u32 destmask = ~(sourcemask << pos);

		if (gpr_is_imm(rs))
		{
			u32 inserted = (gpr_get_imm(rs) & sourcemask) << pos;

			if (gpr_is_imm(rt))
			{
				gpr_set_imm(rt, (gpr_get_imm(rt) & destmask) | inserted);
				return;
			}

			gpr_map(rt, MAP_DIRTY);
			ANDI2R(gpr_R(rt), gpr_R(rt), destmask, SCRATCH1);
			if (inserted != 0)
				ORI2R(gpr_R(rt), gpr_R(rt), inserted, SCRATCH1);
		}
		else
		{
			gpr_map_dirty_in(rt, rs, false);
			BFI(gpr_R(rt), gpr_R(rs), pos, size - pos);
		}
	}
	break;
	}
}

void arm_comp_Allegrex(void *jit, u32 op)
{
	int rt = _RT;
	int rd = _RD;
	/* Don't change $zr. */
	if (rd == 0)
		return;

	switch ((op >> 6) & 31)
	{
	case 16: /* seb	// R(rd) = SignExtend8ToU32(R(rt)); */
		if (gpr_is_imm(rt))
		{
			gpr_set_imm(rd, (u32)(s8)gpr_get_imm(rt));
			return;
		}
		gpr_map_dirty_in(rd, rt, true);
		SXTB(gpr_R(rd), gpr_R(rt));
		break;

	case 24: /* seh */
		if (gpr_is_imm(rt))
		{
			gpr_set_imm(rd, (u32)(s16)gpr_get_imm(rt));
			return;
		}
		gpr_map_dirty_in(rd, rt, true);
		SXTH(gpr_R(rd), gpr_R(rt));
		break;

	case 20: /* bitrev */
		if (gpr_is_imm(rt))
		{
			gpr_set_imm(rd, reverse_bits32(gpr_get_imm(rt)));
			return;
		}

		gpr_map_dirty_in(rd, rt, true);
		RBIT(gpr_R(rd), gpr_R(rt));
		break;
	default:
		COMP_GENERIC(op);
		return;
	}
}

void arm_comp_Allegrex2(void *jit, u32 op)
{
	int rt = _RT;
	int rd = _RD;
	/* Don't change $zr. */
	if (rd == 0)
		return;

	switch (op & 0x3ff)
	{
	case 0xA0: /* wsbh */
		if (gpr_is_imm(rt))
			gpr_set_imm(rd, ((gpr_get_imm(rt) & 0xFF00FF00) >> 8) | ((gpr_get_imm(rt) & 0x00FF00FF) << 8));
		else
		{
			gpr_map_dirty_in(rd, rt, true);
			REV16(gpr_R(rd), gpr_R(rt));
		}
		break;
	case 0xE0: /* wsbw */
		if (gpr_is_imm(rt))
			gpr_set_imm(rd, swap_bytes32(gpr_get_imm(rt)));
		else
		{
			gpr_map_dirty_in(rd, rt, true);
			REV(gpr_R(rd), gpr_R(rt));
		}
		break;
	default:
		COMP_GENERIC(op);
		break;
	}
}

void arm_comp_MulDivType(void *jit, u32 op)
{
	int rt = _RT;
	int rs = _RS;
	int rd = _RD;

	switch (op & 63)
	{
	case 16: /* R(rd) = HI; //mfhi */
		if (rd != MIPS_REG_ZERO)
		{
			if (gpr_is_imm(MIPS_REG_HI))
			{
				gpr_set_imm(rd, gpr_get_imm(MIPS_REG_HI));
				break;
			}
			gpr_map_dirty_in(rd, MIPS_REG_HI, true);
			MOV(gpr_R(rd), gpr_R(MIPS_REG_HI));
		}
		break;

	case 17: /* HI = R(rs); //mthi */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(MIPS_REG_HI, gpr_get_imm(rs));
			break;
		}
		gpr_map_dirty_in(MIPS_REG_HI, rs, true);
		MOV(gpr_R(MIPS_REG_HI), gpr_R(rs));
		break;

	case 18: /* R(rd) = LO; break; //mflo */
		if (rd != MIPS_REG_ZERO)
		{
			if (gpr_is_imm(MIPS_REG_LO))
			{
				gpr_set_imm(rd, gpr_get_imm(MIPS_REG_LO));
				break;
			}
			gpr_map_dirty_in(rd, MIPS_REG_LO, true);
			MOV(gpr_R(rd), gpr_R(MIPS_REG_LO));
		}
		break;

	case 19: /* LO = R(rs); break; //mtlo */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(MIPS_REG_LO, gpr_get_imm(rs));
			break;
		}
		gpr_map_dirty_in(MIPS_REG_LO, rs, true);
		MOV(gpr_R(MIPS_REG_LO), gpr_R(rs));
		break;

	case 24: /* mult (the most popular one). lo,hi  = signed mul (rs * rt) */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
		{
			s64 result = (s64)(s32)gpr_get_imm(rs) * (s64)(s32)gpr_get_imm(rt);
			u64 resultBits = (u64)result;

			gpr_set_imm(MIPS_REG_LO, (u32)(resultBits >> 0));
			gpr_set_imm(MIPS_REG_HI, (u32)(resultBits >> 32));
			break;
		}
		gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, true);
		SMULL(gpr_R(MIPS_REG_LO), gpr_R(MIPS_REG_HI), gpr_R(rs), gpr_R(rt));
		break;

	case 25: /* multu (2nd) lo,hi  = unsigned mul (rs * rt) */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
		{
			u64 resultBits = (u64)gpr_get_imm(rs) * (u64)gpr_get_imm(rt);

			gpr_set_imm(MIPS_REG_LO, (u32)(resultBits >> 0));
			gpr_set_imm(MIPS_REG_HI, (u32)(resultBits >> 32));
			break;
		}
		gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, true);
		UMULL(gpr_R(MIPS_REG_LO), gpr_R(MIPS_REG_HI), gpr_R(rs), gpr_R(rt));
		break;

	case 26: /* div */
		if (cpu_info.bIDIVa)
		{
			FixupBranch skipZero, skipDiv;

			/* INT_MIN / -1: SDIV gives INT_MIN, and the MUL/SUB below wraps the remainder to 0,
			 * which is what the hardware does (cpu/cpu_alu/cpu_div). */
			gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, true);

			CMPI2R(gpr_R(rt), 0, SCRATCH1);
			skipZero = B_CC(CC_NEQ);
			MOV(gpr_R(MIPS_REG_HI), gpr_R(rs));
			MOVI2R(gpr_R(MIPS_REG_LO), -1);
			CMPI2R(gpr_R(rs), 0, SCRATCH1);
			SetCC(CC_LT);
			MOVI2R(gpr_R(MIPS_REG_LO), 1);
			SetCC(CC_AL);
			skipDiv = B();

			SetJumpTarget(skipZero);
			SDIV(gpr_R(MIPS_REG_LO), gpr_R(rs), gpr_R(rt));
			SetJumpTarget(skipDiv);
			MUL(SCRATCH1, gpr_R(rt), gpr_R(MIPS_REG_LO));
			SUB(gpr_R(MIPS_REG_HI), gpr_R(rs), SCRATCH1);
		}
		else
			DISABLE;
		break;

	case 27: /* divu */
		/* Do we have a known power-of-two denominator?  Yes, this happens. */
		if (gpr_is_imm(rt) && (gpr_get_imm(rt) & (gpr_get_imm(rt) - 1)) == 0 && gpr_get_imm(rt) != 0)
		{
			u32 denominator = gpr_get_imm(rt);
			int shift;

			gpr_map_dirty_dirty_in(MIPS_REG_LO, MIPS_REG_HI, rs, true);
			/* Remainder is just an AND, neat. */
			ANDI2R(gpr_R(MIPS_REG_HI), gpr_R(rs), denominator - 1, SCRATCH1);
			shift = 0;
			while (denominator != 0)
			{
				++shift;
				denominator >>= 1;
			}
			/* The shift value is one too much for the divide by the same value. */
			if (shift > 1)
				LSR(gpr_R(MIPS_REG_LO), gpr_R(rs), shift - 1);
			else
				MOV(gpr_R(MIPS_REG_LO), gpr_R(rs));
		}
		else if (cpu_info.bIDIVa)
		{
			FixupBranch skipZero, skipDiv;

			/* TODO: Does this handle INT_MAX, 0, etc. correctly? */
			gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, true);

			CMPI2R(gpr_R(rt), 0, SCRATCH1);
			skipZero = B_CC(CC_NEQ);
			MOV(gpr_R(MIPS_REG_HI), gpr_R(rs));
			MOVI2R(SCRATCH1, 0xFFFF);
			CMP(gpr_R(rs), SCRATCH1);
			MOVI2R(gpr_R(MIPS_REG_LO), -1);
			SetCC(CC_LS);
			MOV(gpr_R(MIPS_REG_LO), SCRATCH1);
			SetCC(CC_AL);
			skipDiv = B();

			SetJumpTarget(skipZero);
			UDIV(gpr_R(MIPS_REG_LO), gpr_R(rs), gpr_R(rt));
			SetJumpTarget(skipDiv);
			MUL(SCRATCH1, gpr_R(rt), gpr_R(MIPS_REG_LO));
			SUB(gpr_R(MIPS_REG_HI), gpr_R(rs), SCRATCH1);
		}
		else
		{
			FixupBranch skipper, zeroSkip;
			const u8 *doubleLoop, *subLoop;

			/* If rt is 0, we either caught it above, or it's not an imm. */
			gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, true);
			MOV(SCRATCH1, gpr_R(rt));
			/* We start at rs for the remainder and subtract out. */
			MOV(gpr_R(MIPS_REG_HI), gpr_R(rs));

			CMP(gpr_R(rt), IMM(0));
			skipper = B_CC(CC_EQ);

			/* Double SCRATCH1 until it would be (but isn't) bigger than the numerator. */
			CMP(SCRATCH1, SHIFT(gpr_R(rs), ST_LSR, 1));
			doubleLoop = code_ptr;
			SetCC(CC_LS);
			MOV(SCRATCH1, SHIFT(SCRATCH1, ST_LSL, 1));
			SetCC(CC_AL);
			CMP(SCRATCH1, SHIFT(gpr_R(rs), ST_LSR, 1));
			B_CC_TO(CC_LS, doubleLoop);

			MOV(gpr_R(MIPS_REG_LO), IMM(0));

			/* Subtract and halve SCRATCH1 (doubling and adding the result) until it's below the denominator. */
			subLoop = code_ptr;
			CMP(gpr_R(MIPS_REG_HI), SCRATCH1);
			SetCC(CC_HS);
			SUB(gpr_R(MIPS_REG_HI), gpr_R(MIPS_REG_HI), SCRATCH1);
			SetCC(CC_AL);
			/* Carry will be set if we subtracted. */
			ADC(gpr_R(MIPS_REG_LO), gpr_R(MIPS_REG_LO), gpr_R(MIPS_REG_LO));
			MOV(SCRATCH1, SHIFT(SCRATCH1, ST_LSR, 1));
			CMP(SCRATCH1, gpr_R(rt));
			B_CC_TO(CC_HS, subLoop);

			/* We didn't change rt.  If it was 0, then clear HI and LO. */
			zeroSkip = B();
			SetJumpTarget(skipper);
			MOVI2R(SCRATCH1, 0xFFFF);
			CMP(gpr_R(rs), SCRATCH1);
			MOVI2R(gpr_R(MIPS_REG_LO), -1);
			SetCC(CC_LS);
			MOV(gpr_R(MIPS_REG_LO), SCRATCH1);
			SetCC(CC_AL);
			SetJumpTarget(zeroSkip);
		}
		break;

	case 28: /* madd */
		gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, false);
		SMLAL(gpr_R(MIPS_REG_LO), gpr_R(MIPS_REG_HI), gpr_R(rs), gpr_R(rt));
		break;

	case 29: /* maddu */
		gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, false);
		UMLAL(gpr_R(MIPS_REG_LO), gpr_R(MIPS_REG_HI), gpr_R(rs), gpr_R(rt));
		break;

	case 46: /* msub */
		gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, false);
		SMULL(SCRATCH1, SCRATCH2, gpr_R(rs), gpr_R(rt));
		SUBS(gpr_R(MIPS_REG_LO), gpr_R(MIPS_REG_LO), SCRATCH1);
		SBC(gpr_R(MIPS_REG_HI), gpr_R(MIPS_REG_HI), SCRATCH2);
		break;

	case 47: /* msubu */
		gpr_map_dirty_dirty_in_in(MIPS_REG_LO, MIPS_REG_HI, rs, rt, false);
		UMULL(SCRATCH1, SCRATCH2, gpr_R(rs), gpr_R(rt));
		SUBS(gpr_R(MIPS_REG_LO), gpr_R(MIPS_REG_LO), SCRATCH1);
		SBC(gpr_R(MIPS_REG_HI), gpr_R(MIPS_REG_HI), SCRATCH2);
		break;

	default:
		DISABLE;
	}
}

#endif
