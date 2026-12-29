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

#include <retro_miscellaneous.h>
#include "Common/BitScan.h"
#include "Common/CPUDetect.h"
#include "Common/LogC.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/RegCache.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _RD MIPS_GET_RD(op)
#define _SA MIPS_GET_SA(op)
#define _POS ((op >> 6) & 0x1F)
#define _SIZE ((op >> 11) & 0x1F)

/* Leaves it to the interpreter */
#define DISABLE \
	{ \
		COMP_GENERIC(op); \
		return; \
	}

static bool HasLowSubregister(OpArg arg)
{
#if !PPSSPP_ARCH(AMD64)
	/* Can't use ESI or EDI (which we use), no 8-bit versions.  Only these. */
	if (!op_is_this_reg(arg, EAX) && !op_is_this_reg(arg, EBX) && !op_is_this_reg(arg, ECX) && !op_is_this_reg(arg, EDX))
		return false;
#endif
	return op_is_reg(arg);
}

static void CompImmLogic(u32 op, x64_normal_t arith)
{
	u32 uimm = (u16)(op & 0xFFFF);
	int rt = _RT;
	int rs = _RS;

	gpr_lock(rt, rs, MIPS_REG_INVALID);
	gpr_map(rt, rt == rs, true);
	if (rt != rs)
		MOV(32, gpr_R(rt), gpr_R(rs));
	arith(32, gpr_R(rt), Imm32(uimm));
	gpr_unlock_all();
}

void x86_comp_IType(void *jit, u32 op)
{
	u32 uimm = op & 0xFFFF;
	s32 simm = (s16)(op & 0xFFFF);
	u32 suimm = (u32)(s16)(op & 0xFFFF);

	int rt = _RT;
	int rs = _RS;

	/* noop, won't write to ZERO. */
	if (rt == MIPS_REG_ZERO)
		return;

	switch (op >> 26)
	{
	case 8: /* same as addiu? */
	case 9: /* addiu: R(rt) = R(rs) + simm */
	{
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rt, gpr_get_imm(rs) + simm);
			break;
		}

		gpr_lock(rt, rs, MIPS_REG_INVALID);
		gpr_map(rt, rt == rs, true);
		if (rt == rs)
		{
			if (simm > 0)
				ADD(32, gpr_R(rt), UImmAuto(simm));
			else if (simm < 0)
				SUB(32, gpr_R(rt), UImmAuto(-simm));
		}
		else if (op_is_reg(gpr_R(rs)))
			LEA(32, gpr_RX(rt), MDisp(gpr_RX(rs), simm));
		else
		{
			MOV(32, gpr_R(rt), gpr_R(rs));
			if (simm > 0)
				ADD(32, gpr_R(rt), UImmAuto(simm));
			else if (simm < 0)
				SUB(32, gpr_R(rt), UImmAuto(-simm));
		}
		gpr_unlock_all();
	}
	break;

	case 10: /* slti: R(rt) = (s32)R(rs) < simm */
		if (gpr_is_imm(rs))
			gpr_set_imm(rt, (s32)gpr_get_imm(rs) < simm);
		else
		{
			bool needsTemp;

			gpr_lock(rt, rs, MIPS_REG_INVALID);
			/* This is often used before a branch.  If rs is not already mapped, let's leave it. */
			gpr_map(rt, rt == rs, true);

			needsTemp = !HasLowSubregister(gpr_R(rt)) || rt == rs;
			if (needsTemp)
			{
				CMP(32, gpr_R(rs), Imm32(suimm));
				SETcc(CC_L, R(TEMPREG));
				MOVZX(32, 8, gpr_RX(rt), R(TEMPREG));
			}
			else
			{
				XOR(32, gpr_R(rt), gpr_R(rt));
				CMP(32, gpr_R(rs), Imm32(suimm));
				SETcc(CC_L, gpr_R(rt));
			}
			gpr_unlock_all();
		}
		break;

	case 11: /* sltiu: R(rt) = R(rs) < uimm */
		if (gpr_is_imm(rs))
			gpr_set_imm(rt, gpr_get_imm(rs) < suimm);
		else
		{
			bool needsTemp;

			gpr_lock(rt, rs, MIPS_REG_INVALID);
			/* This is often used before a branch.  If rs is not already mapped, let's leave it. */
			gpr_map(rt, rt == rs, true);

			needsTemp = !HasLowSubregister(gpr_R(rt)) || rt == rs;
			if (needsTemp)
			{
				CMP(32, gpr_R(rs), Imm32(suimm));
				SETcc(CC_B, R(TEMPREG));
				MOVZX(32, 8, gpr_RX(rt), R(TEMPREG));
			}
			else
			{
				XOR(32, gpr_R(rt), gpr_R(rt));
				CMP(32, gpr_R(rs), Imm32(suimm));
				SETcc(CC_B, gpr_R(rt));
			}
			gpr_unlock_all();
		}
		break;

	case 12: /* andi: R(rt) = R(rs) & uimm */
		if (uimm == 0)
			gpr_set_imm(rt, 0);
		else if (gpr_is_imm(rs))
			gpr_set_imm(rt, gpr_get_imm(rs) & uimm);
		else
			CompImmLogic(op, AND);
		break;

	case 13: /* ori: R(rt) = R(rs) | uimm */
		if (gpr_is_imm(rs))
			gpr_set_imm(rt, gpr_get_imm(rs) | uimm);
		else
			CompImmLogic(op, OR);
		break;

	case 14: /* xori: R(rt) = R(rs) ^ uimm */
		if (gpr_is_imm(rs))
			gpr_set_imm(rt, gpr_get_imm(rs) ^ uimm);
		else
			CompImmLogic(op, XOR);
		break;

	case 15: /* lui: R(rt) = uimm << 16 */
		gpr_set_imm(rt, uimm << 16);
		break;

	default:
		COMP_GENERIC(op);
		break;
	}
}

void x86_comp_RType2(void *jit, u32 op)
{
	int rs = _RS;
	int rd = _RD;

	/* Don't change $zr. */
	if (rd == MIPS_REG_ZERO)
		return;

	switch (op & 63)
	{
	case 22: /* clz */
		if (gpr_is_imm(rs))
		{
			u32 value = gpr_get_imm(rs);
			int x = 31;
			int count = 0;

			while (x >= 0 && !(value & (1U << x)))
			{
				count++;
				x--;
			}
			gpr_set_imm(rd, count);
		}
		else
		{
			FixupBranch notFound, skip;

			gpr_lock(rd, rs, MIPS_REG_INVALID);
			gpr_map(rd, rd == rs, true);
			BSR(32, TEMPREG, gpr_R(rs));
			notFound = J_CC(CC_Z, false);

			MOV(32, gpr_R(rd), Imm32(31));
			SUB(32, gpr_R(rd), R(TEMPREG));
			skip = J(false);

			SetJumpTarget(notFound);
			MOV(32, gpr_R(rd), Imm32(32));

			SetJumpTarget(skip);
			gpr_unlock_all();
		}
		break;
	case 23: /* clo */
		if (gpr_is_imm(rs))
		{
			u32 value = gpr_get_imm(rs);
			int x = 31;
			int count = 0;

			while (x >= 0 && (value & (1U << x)))
			{
				count++;
				x--;
			}
			gpr_set_imm(rd, count);
		}
		else
		{
			FixupBranch notFound, skip;

			gpr_lock(rd, rs, MIPS_REG_INVALID);
			gpr_map(rd, rd == rs, true);
			MOV(32, R(TEMPREG), gpr_R(rs));
			NOT(32, R(TEMPREG));
			BSR(32, TEMPREG, R(TEMPREG));
			notFound = J_CC(CC_Z, false);

			MOV(32, gpr_R(rd), Imm32(31));
			SUB(32, gpr_R(rd), R(TEMPREG));
			skip = J(false);

			SetJumpTarget(notFound);
			MOV(32, gpr_R(rd), Imm32(32));

			SetJumpTarget(skip);
			gpr_unlock_all();
		}
		break;
	default:
		DISABLE;
	}
}

static u32 RType3_ImmAdd(const u32 a, const u32 b)
{
	return a + b;
}

static u32 RType3_ImmSub(const u32 a, const u32 b)
{
	return a - b;
}

static u32 RType3_ImmAnd(const u32 a, const u32 b)
{
	return a & b;
}

static u32 RType3_ImmOr(const u32 a, const u32 b)
{
	return a | b;
}

static u32 RType3_ImmXor(const u32 a, const u32 b)
{
	return a ^ b;
}

/* rd = rs X rt */
static void CompTriArith(u32 op, x64_normal_t arith, u32 (*doImm)(const u32, const u32), bool invertResult)
{
	int rt = _RT;
	int rs = _RS;
	int rd = _RD;

	/* Both sides known, we can just evaporate the instruction. */
	if (doImm && gpr_is_imm(rs) && gpr_is_imm(rt))
	{
		u32 value = doImm(gpr_get_imm(rs), gpr_get_imm(rt));

		gpr_set_imm(rd, invertResult ? (~value) : value);
		return;
	}

	/* Act like zero was used if the operand is equivalent.  This happens. */
	if (gpr_is_imm(rs) && gpr_get_imm(rs) == 0)
		rs = MIPS_REG_ZERO;
	if (gpr_is_imm(rt) && gpr_get_imm(rt) == 0)
		rt = MIPS_REG_ZERO;

	/* Special cases that translate nicely */
	if (doImm == &RType3_ImmSub && rs == MIPS_REG_ZERO && rt == rd)
	{
		gpr_map(rd, true, true);
		NEG(32, gpr_R(rd));
		if (invertResult)
			NOT(32, gpr_R(rd));
		return;
	}

	gpr_lock(rt, rs, rd);
	/* Optimize out operations against 0... and is the only one that isn't a MOV. */
	if (rt == MIPS_REG_ZERO || (rs == MIPS_REG_ZERO && doImm != &RType3_ImmSub))
	{
		if (doImm == &RType3_ImmAnd)
			gpr_set_imm(rd, invertResult ? 0xFFFFFFFF : 0);
		else
		{
			int rsource = (rt == MIPS_REG_ZERO) ? rs : rt;

			if (rsource != rd)
			{
				gpr_map(rd, false, true);
				MOV(32, gpr_R(rd), gpr_R(rsource));
				if (invertResult)
					NOT(32, gpr_R(rd));
			}
			else if (invertResult)
			{
				/* rsource == rd, but still need to invert. */
				gpr_map(rd, true, true);
				NOT(32, gpr_R(rd));
			}
		}
	}
	else if (gpr_is_imm(rt))
	{
		/* No temporary needed. */
		u32 rtval = gpr_get_imm(rt);

		gpr_map(rd, rs == rd, true);
		if (rs != rd)
			MOV(32, gpr_R(rd), gpr_R(rs));
		arith(32, gpr_R(rd), Imm32(rtval));
		if (invertResult)
			NOT(32, gpr_R(rd));
	}
	else
	{
		/* Use TEMPREG as a temporary if we'd overwrite it. */
		if (rd == rt)
			MOV(32, R(TEMPREG), gpr_R(rt));
		gpr_map(rd, rs == rd, true);
		if (rs != rd)
			MOV(32, gpr_R(rd), gpr_R(rs));
		arith(32, gpr_R(rd), rd == rt ? R(TEMPREG) : gpr_R(rt));
		if (invertResult)
			NOT(32, gpr_R(rd));
	}
	gpr_unlock_all();
}

void x86_comp_RType3(void *jit, u32 op)
{
	int rt = _RT;
	int rs = _RS;
	int rd = _RD;

	/* noop, won't write to ZERO. */
	if (rd == MIPS_REG_ZERO)
		return;

	switch (op & 63)
	{
	case 10: /* movz: if (R(rt) == 0) R(rd) = R(rs) */
		if (rd == rs)
			break;
		gpr_lock(rt, rs, rd);
		if (!gpr_is_imm(rt))
		{
			gpr_kill_imm(rs, true, false);
			/* Need to load rd in case the condition fails. */
			gpr_map(rd, true, true);
			CMP(32, gpr_R(rt), Imm32(0));
			CMOVcc(32, gpr_RX(rd), gpr_R(rs), CC_E);
		}
		else if (gpr_get_imm(rt) == 0)
		{
			if (gpr_is_imm(rs))
				gpr_set_imm(rd, gpr_get_imm(rs));
			else if (rd != rs)
			{
				gpr_map(rd, false, true);
				MOV(32, gpr_R(rd), gpr_R(rs));
			}
		}
		gpr_unlock_all();
		break;

	case 11: /* movn: if (R(rt) != 0) R(rd) = R(rs) */
		if (rd == rs)
			break;
		gpr_lock(rt, rs, rd);
		if (!gpr_is_imm(rt))
		{
			gpr_kill_imm(rs, true, false);
			/* Need to load rd in case the condition fails. */
			gpr_map(rd, true, true);
			CMP(32, gpr_R(rt), Imm32(0));
			CMOVcc(32, gpr_RX(rd), gpr_R(rs), CC_NE);
		}
		else if (gpr_get_imm(rt) != 0)
		{
			if (gpr_is_imm(rs))
				gpr_set_imm(rd, gpr_get_imm(rs));
			else if (rd != rs)
			{
				gpr_map(rd, false, true);
				MOV(32, gpr_R(rd), gpr_R(rs));
			}
		}
		gpr_unlock_all();
		break;

	case 32: /* add: R(rd) = R(rs) + R(rt) */
	case 33: /* addu: R(rd) = R(rs) + R(rt) */
		if (rd != rs && rd != rt && op_is_reg(gpr_R(rs)) && op_is_reg(gpr_R(rt)))
		{
			gpr_lock(rt, rs, rd);
			gpr_map(rd, false, true);
			LEA(32, gpr_RX(rd), MRegSum(gpr_RX(rs), gpr_RX(rt)));
			gpr_unlock_all();
		}
		else
			CompTriArith(op, ADD, &RType3_ImmAdd, false);
		break;
	case 34: /* sub: R(rd) = R(rs) - R(rt) */
	case 35: /* subu: R(rd) = R(rs) - R(rt) */
		CompTriArith(op, SUB, &RType3_ImmSub, false);
		break;
	case 36: /* and: R(rd) = R(rs) & R(rt) */
		CompTriArith(op, AND, &RType3_ImmAnd, false);
		break;
	case 37: /* or: R(rd) = R(rs) | R(rt) */
		CompTriArith(op, OR, &RType3_ImmOr, false);
		break;
	case 38: /* xor: R(rd) = R(rs) ^ R(rt) */
		CompTriArith(op, XOR, &RType3_ImmXor, false);
		break;

	case 39: /* nor: R(rd) = ~(R(rs) | R(rt)) */
		CompTriArith(op, OR, &RType3_ImmOr, true);
		break;

	case 42: /* slt: R(rd) = (int)R(rs) < (int)R(rt) */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
			gpr_set_imm(rd, (s32)gpr_get_imm(rs) < (s32)gpr_get_imm(rt));
		else if (rs == rt)
			gpr_set_imm(rd, 0);
		else
		{
			int lhs, rhs;
			CCFlags cc;
			bool needsTemp;

			gpr_lock(rd, rs, rt);
			gpr_map(rd, rd == rt || rd == rs, true);

			/* Let's try to avoid loading rs or if it's an imm, flushing it. */
			lhs = rs;
			rhs = rt;
			cc = CC_L;
			if (gpr_is_imm(lhs))
			{
				/* rhs is guaranteed not to be an imm (handled above.) */
				{
					const int t = lhs;

					lhs = rhs;
					rhs = t;
				}
				cc = x86_swap_cc(cc);
			}
			else if (!ops_go_together(gpr_R(lhs), gpr_R(rhs)))
			{
				/* Let's try to pick which makes more sense to load. */
				if (mips_is_register_used(rhs, x86_js.compilerPC + 4, 3))
				{
					{
						const int t = lhs;

						lhs = rhs;
						rhs = t;
					}
					cc = x86_swap_cc(cc);
				}
				gpr_map(lhs, true, false);
			}

			needsTemp = !HasLowSubregister(gpr_R(rd)) || rd == rt || rd == rs;
			if (needsTemp)
			{
				CMP(32, gpr_R(lhs), gpr_R(rhs));
				SETcc(cc, R(TEMPREG));
				MOVZX(32, 8, gpr_RX(rd), R(TEMPREG));
			}
			else
			{
				XOR(32, gpr_R(rd), gpr_R(rd));
				CMP(32, gpr_R(lhs), gpr_R(rhs));
				SETcc(cc, gpr_R(rd));
			}
			gpr_unlock_all();
		}
		break;

	case 43: /* sltu: R(rd) = R(rs) < R(rt) */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
			gpr_set_imm(rd, gpr_get_imm(rs) < gpr_get_imm(rt));
		else if (rs == rt)
			gpr_set_imm(rd, 0);
		else
		{
			int lhs, rhs;
			CCFlags cc;
			bool needsTemp;

			gpr_lock(rd, rs, rt);
			gpr_map(rd, rd == rt || rd == rs, true);

			/* Let's try to avoid loading rs or if it's an imm, flushing it. */
			lhs = rs;
			rhs = rt;
			cc = CC_B;
			if (gpr_is_imm(lhs))
			{
				/* rhs is guaranteed not to be an imm (handled above.) */
				{
					const int t = lhs;

					lhs = rhs;
					rhs = t;
				}
				cc = x86_swap_cc(cc);
			}
			else if (!ops_go_together(gpr_R(lhs), gpr_R(rhs)))
			{
				/* Let's try to pick which makes more sense to load. */
				if (mips_is_register_used(rhs, x86_js.compilerPC + 4, 3))
				{
					{
						const int t = lhs;

						lhs = rhs;
						rhs = t;
					}
					cc = x86_swap_cc(cc);
				}
				gpr_map(lhs, true, false);
			}

			needsTemp = !HasLowSubregister(gpr_R(rd)) || rd == rt || rd == rs;
			if (needsTemp)
			{
				CMP(32, gpr_R(lhs), gpr_R(rhs));
				SETcc(cc, R(TEMPREG));
				MOVZX(32, 8, gpr_RX(rd), R(TEMPREG));
			}
			else
			{
				XOR(32, gpr_R(rd), gpr_R(rd));
				CMP(32, gpr_R(lhs), gpr_R(rhs));
				SETcc(cc, gpr_R(rd));
			}
			gpr_unlock_all();
		}
		break;

	case 44: /* max: R(rd) = (R(rs) > R(rt)) ? R(rs) : R(rt) */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
			gpr_set_imm(rd, MAX((s32)gpr_get_imm(rt), (s32)gpr_get_imm(rs)));
		else
		{
			int rsrc = rd == rt ? rs : rt;

			gpr_lock(rd, rs, rt);
			gpr_kill_imm(rsrc, true, false);
			gpr_map(rd, rd == rs || rd == rt, true);
			if (rd != rt && rd != rs)
				MOV(32, gpr_R(rd), gpr_R(rs));
			CMP(32, gpr_R(rd), gpr_R(rsrc));
			CMOVcc(32, gpr_RX(rd), gpr_R(rsrc), CC_L);
			gpr_unlock_all();
		}
		break;

	case 45: /* min: R(rd) = (R(rs) < R(rt)) ? R(rs) : R(rt) */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
			gpr_set_imm(rd, MIN((s32)gpr_get_imm(rt), (s32)gpr_get_imm(rs)));
		else
		{
			int rsrc = rd == rt ? rs : rt;

			gpr_lock(rd, rs, rt);
			gpr_kill_imm(rsrc, true, false);
			gpr_map(rd, rd == rs || rd == rt, true);
			if (rd != rt && rd != rs)
				MOV(32, gpr_R(rd), gpr_R(rs));
			CMP(32, gpr_R(rd), gpr_R(rsrc));
			CMOVcc(32, gpr_RX(rd), gpr_R(rsrc), CC_G);
			gpr_unlock_all();
		}
		break;

	default:
		COMP_GENERIC(op);
		break;
	}
}

static u32 ShiftType_ImmLogicalLeft(const u32 a, const u32 b)
{
	return a << (b & 0x1f);
}

static u32 ShiftType_ImmLogicalRight(const u32 a, const u32 b)
{
	return a >> (b & 0x1f);
}

static u32 ShiftType_ImmArithRight(const u32 a, const u32 b)
{
	return ((s32)a) >> (b & 0x1f);
}

static u32 ShiftType_ImmRotateRight(const u32 a, const u32 b)
{
	const s8 sa = b & 0x1f;

	return (a >> sa) | (a << (32 - sa));
}

static void CompShiftImm(u32 op, x64_shift_t shift, u32 (*doImm)(const u32, const u32))
{
	int rd = _RD;
	int rt = _RT;
	int sa = _SA;

	if (doImm && gpr_is_imm(rt))
	{
		gpr_set_imm(rd, doImm(gpr_get_imm(rt), sa));
		return;
	}

	gpr_lock(rd, rt, MIPS_REG_INVALID);
	gpr_map(rd, rd == rt, true);
	if (rd != rt)
		MOV(32, gpr_R(rd), gpr_R(rt));
	shift(32, gpr_R(rd), Imm8(sa));
	gpr_unlock_all();
}

/* "over-shifts" work the same as on x86 - only bottom 5 bits are used to get the shift value */
static void CompShiftVar(u32 op, x64_shift_t shift, u32 (*doImm)(const u32, const u32))
{
	int rd = _RD;
	int rt = _RT;
	int rs = _RS;

	if (doImm && gpr_is_imm(rs) && gpr_is_imm(rt))
	{
		gpr_set_imm(rd, doImm(gpr_get_imm(rt), gpr_get_imm(rs)));
		return;
	}

	gpr_lock(rd, rt, rs);
	if (gpr_is_imm(rs))
	{
		int sa = gpr_get_imm(rs);

		gpr_map(rd, rd == rt, true);
		if (cpu_info.bBMI2 && shift == ROR)
			RORX(32, gpr_RX(rd), gpr_R(rt), sa & 0x1F);
		else
		{
			if (rd != rt)
				MOV(32, gpr_R(rd), gpr_R(rt));
			shift(32, gpr_R(rd), Imm8(sa & 0x1F));
		}
	}
	else if (cpu_info.bBMI2 && shift != ROR)
	{
		int src;

		gpr_map(rd, rd == rt || rd == rs, true);
		gpr_map(rs, true, false);
		src = rt;
		if (gpr_is_imm(rt) && rd == rs)
			gpr_map(rt, true, false);
		else if (gpr_is_imm(rt))
		{
			MOV(32, gpr_R(rd), gpr_R(rt));
			src = rd;
		}
		if (shift == SHL)
			SHLX(32, gpr_RX(rd), gpr_R(src), gpr_RX(rs));
		else if (shift == SHR)
			SHRX(32, gpr_RX(rd), gpr_R(src), gpr_RX(rs));
		else if (shift == SAR)
			SARX(32, gpr_RX(rd), gpr_R(src), gpr_RX(rs));
	}
	else
	{
		gpr_flush_lock_x(ECX, INVALID_REG);
		gpr_map(rd, rd == rt || rd == rs, true);
		MOV(32, R(ECX), gpr_R(rs)); /* Only ECX can be used for variable shifts. */
		AND(32, R(ECX), Imm32(0x1f));
		if (rd != rt)
			MOV(32, gpr_R(rd), gpr_R(rt));
		shift(32, gpr_R(rd), R(ECX));
		gpr_unlock_all_x();
	}
	gpr_unlock_all();
}

void x86_comp_ShiftType(void *jit, u32 op)
{
	int rs = (op >> 21) & 0x1F;
	int rd = _RD;
	int fd = (op >> 6) & 0x1F;

	/* noop, won't write to ZERO. */
	if (rd == MIPS_REG_ZERO)
		return;

	/* WARNING : ROTR */
	switch (op & 0x3f)
	{
	case 0: CompShiftImm(op, SHL, &ShiftType_ImmLogicalLeft); break;
	case 2: CompShiftImm(op, rs == 1 ? ROR : SHR, rs == 1 ? &ShiftType_ImmRotateRight : &ShiftType_ImmLogicalRight); break; /* srl, rotr */
	case 3: CompShiftImm(op, SAR, &ShiftType_ImmArithRight); break; /* sra */

	case 4: CompShiftVar(op, SHL, &ShiftType_ImmLogicalLeft); break; /* sllv */
	case 6: CompShiftVar(op, fd == 1 ? ROR : SHR, fd == 1 ? &ShiftType_ImmRotateRight : &ShiftType_ImmLogicalRight); break; /* srlv */
	case 7: CompShiftVar(op, SAR, &ShiftType_ImmArithRight); break; /* srav */

	default:
		COMP_GENERIC(op);
		break;
	}
}

void x86_comp_Special3(void *jit, u32 op)
{
	int rs = _RS;
	int rt = _RT;

	int pos = _POS;
	int size = _SIZE + 1;
	u32 mask = 0xFFFFFFFFUL >> (32 - size);

	/* Don't change $zr. */
	if (rt == MIPS_REG_ZERO)
		return;

	switch (op & 0x3f)
	{
	case 0x0: /* ext */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rt, (gpr_get_imm(rs) >> pos) & mask);
			return;
		}

		gpr_lock(rs, rt, MIPS_REG_INVALID);
		gpr_map(rt, rs == rt, true);
		if (rs != rt)
			MOV(32, gpr_R(rt), gpr_R(rs));
		if (pos != 0)
			SHR(32, gpr_R(rt), Imm8(pos));
		/* Might not need to AND if we used a wall anyway. */
		if ((0xFFFFFFFF >> pos) != mask)
			AND(32, gpr_R(rt), Imm32(mask));
		gpr_unlock_all();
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

			gpr_lock(rs, rt, MIPS_REG_INVALID);
			gpr_map(rt, true, true);
			AND(32, gpr_R(rt), Imm32(destmask));
			if (inserted != 0)
				OR(32, gpr_R(rt), Imm32(inserted));
			gpr_unlock_all();
		}
		else if (gpr_is_imm(rt))
		{
			u32 rtImm;

			/* This happens.  We can skip the AND and a load. */
			gpr_lock(rs, rt, MIPS_REG_INVALID);
			rtImm = gpr_get_imm(rt) & destmask;
			gpr_map(rt, false, true);
			MOV(32, gpr_R(rt), gpr_R(rs));
			AND(32, gpr_R(rt), Imm32(sourcemask));
			if (pos != 0)
				SHL(32, gpr_R(rt), Imm8(pos));
			OR(32, gpr_R(rt), Imm32(rtImm));
			gpr_unlock_all();
		}
		else
		{
			gpr_lock(rs, rt, MIPS_REG_INVALID);
			gpr_map(rt, true, true);
			MOV(32, R(TEMPREG), gpr_R(rs));
			AND(32, R(TEMPREG), Imm32(sourcemask));
			if (pos != 0)
				SHL(32, R(TEMPREG), Imm8(pos));
			AND(32, gpr_R(rt), Imm32(destmask));
			OR(32, gpr_R(rt), R(TEMPREG));
			gpr_unlock_all();
		}
	}
	break;
	}
}

void x86_comp_Allegrex(void *jit, u32 op)
{
	int rt = _RT;
	int rd = _RD;

	/* Don't change $zr. */
	if (rd == MIPS_REG_ZERO)
		return;

	switch ((op >> 6) & 31)
	{
	case 16: /* seb: R(rd) = SignExtend8ToU32(R(rt)) */
		if (gpr_is_imm(rt))
		{
			gpr_set_imm(rd, (u32)(s8)gpr_get_imm(rt));
			break;
		}

		gpr_lock(rd, rt, MIPS_REG_INVALID);
		gpr_map(rd, rd == rt, true);
		/* Work around the byte-register addressing problem. */
		if (op_is_reg(gpr_R(rt)) && !HasLowSubregister(gpr_R(rt)))
		{
			MOV(32, R(TEMPREG), gpr_R(rt));
			MOVSX(32, 8, gpr_RX(rd), R(TEMPREG));
		}
		else
		{
			gpr_kill_imm(rt, true, false);
			MOVSX(32, 8, gpr_RX(rd), gpr_R(rt));
		}
		gpr_unlock_all();
		break;

	case 20: /* bitrev */
		if (gpr_is_imm(rt))
		{
			/* http://graphics.stanford.edu/~seander/bithacks.html#ReverseParallel */
			u32 v = gpr_get_imm(rt);

			/* swap odd and even bits */
			v = ((v >> 1) & 0x55555555) | ((v & 0x55555555) << 1);
			/* swap consecutive pairs */
			v = ((v >> 2) & 0x33333333) | ((v & 0x33333333) << 2);
			/* swap nibbles ... */
			v = ((v >> 4) & 0x0F0F0F0F) | ((v & 0x0F0F0F0F) << 4);
			/* swap bytes */
			v = ((v >> 8) & 0x00FF00FF) | ((v & 0x00FF00FF) << 8);
			/* swap 2-byte long pairs */
			v = (v >> 16) | (v << 16);
			gpr_set_imm(rd, v);
			break;
		}

		gpr_lock(rd, rt, MIPS_REG_INVALID);
		gpr_map(rd, rd == rt, true);
		if (rd != rt)
			MOV(32, gpr_R(rd), gpr_R(rt));

		LEA(32, TEMPREG, MScaled(gpr_RX(rd), 2, 0));
		SHR(32, gpr_R(rd), Imm8(1));
		XOR(32, gpr_R(rd), R(TEMPREG));
		AND(32, gpr_R(rd), Imm32(0x55555555));
		XOR(32, gpr_R(rd), R(TEMPREG));

		LEA(32, TEMPREG, MScaled(gpr_RX(rd), 4, 0));
		SHR(32, gpr_R(rd), Imm8(2));
		XOR(32, gpr_R(rd), R(TEMPREG));
		AND(32, gpr_R(rd), Imm32(0x33333333));
		XOR(32, gpr_R(rd), R(TEMPREG));

		MOV(32, R(TEMPREG), gpr_R(rd));
		SHL(32, R(TEMPREG), Imm8(4));
		SHR(32, gpr_R(rd), Imm8(4));
		XOR(32, gpr_R(rd), R(TEMPREG));
		AND(32, gpr_R(rd), Imm32(0x0F0F0F0F));
		XOR(32, gpr_R(rd), R(TEMPREG));

		MOV(32, R(TEMPREG), gpr_R(rd));
		SHL(32, R(TEMPREG), Imm8(8));
		SHR(32, gpr_R(rd), Imm8(8));
		XOR(32, gpr_R(rd), R(TEMPREG));
		AND(32, gpr_R(rd), Imm32(0x00FF00FF));
		XOR(32, gpr_R(rd), R(TEMPREG));

		ROL(32, gpr_R(rd), Imm8(16));

		gpr_unlock_all();
		break;

	case 24: /* seh: R(rd) = SignExtend16ToU32(R(rt)) */
		if (gpr_is_imm(rt))
		{
			gpr_set_imm(rd, (u32)(s16)gpr_get_imm(rt));
			break;
		}

		gpr_lock(rd, rt, MIPS_REG_INVALID);
		gpr_map(rd, rd == rt, true);
		MOVSX(32, 16, gpr_RX(rd), gpr_R(rt));
		gpr_unlock_all();
		break;

	default:
		COMP_GENERIC(op);
		return;
	}
}

void x86_comp_Allegrex2(void *jit, u32 op)
{
	int rt = _RT;
	int rd = _RD;

	/* Don't change $zr. */
	if (rd == MIPS_REG_ZERO)
		return;

	switch (op & 0x3ff)
	{
	case 0xA0: /* wsbh */
		if (gpr_is_imm(rt))
		{
			u32 rtImm = gpr_get_imm(rt);

			gpr_set_imm(rd, ((rtImm & 0xFF00FF00) >> 8) | ((rtImm & 0x00FF00FF) << 8));
			break;
		}
		gpr_lock(rd, rt, MIPS_REG_INVALID);
		gpr_map(rd, rd == rt, true);
		if (rd != rt)
			MOV(32, gpr_R(rd), gpr_R(rt));
		/* Swap both 16-bit halfwords by rotating afterward. */
		BSWAP(32, gpr_RX(rd));
		ROR(32, gpr_R(rd), Imm8(16));
		gpr_unlock_all();
		break;
	case 0xE0: /* wsbw */
		if (gpr_is_imm(rt))
		{
			gpr_set_imm(rd, swap_bytes32(gpr_get_imm(rt)));
			break;
		}
		gpr_lock(rd, rt, MIPS_REG_INVALID);
		gpr_map(rd, rd == rt, true);
		if (rd != rt)
			MOV(32, gpr_R(rd), gpr_R(rt));
		BSWAP(32, gpr_RX(rd));
		gpr_unlock_all();
		break;
	default:
		COMP_GENERIC(op);
		break;
	}
}

void x86_comp_MulDivType(void *jit, u32 op)
{
	int rt = _RT;
	int rs = _RS;
	int rd = _RD;

	switch (op & 63)
	{
	case 16: /* mfhi: R(rd) = HI */
		if (rd != MIPS_REG_ZERO)
		{
			gpr_map(rd, false, true);
			MOV(32, gpr_R(rd), gpr_R(MIPS_REG_HI));
		}
		break;

	case 17: /* mthi: HI = R(rs) */
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_map(rs, true, false);
		MOV(32, gpr_R(MIPS_REG_HI), gpr_R(rs));
		break;

	case 18: /* mflo: R(rd) = LO */
		if (rd != MIPS_REG_ZERO)
		{
			gpr_map(rd, false, true);
			MOV(32, gpr_R(rd), gpr_R(MIPS_REG_LO));
		}
		break;

	case 19: /* mtlo: LO = R(rs) */
		gpr_kill_imm(MIPS_REG_LO, false, true);
		gpr_map(rs, true, false);
		MOV(32, gpr_R(MIPS_REG_LO), gpr_R(rs));
		break;

	case 24: /* mult (the most popular one). lo,hi  = signed mul (rs * rt) */
		gpr_flush_lock_x(EDX, INVALID_REG);
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_kill_imm(MIPS_REG_LO, false, true);
		gpr_kill_imm(rt, true, false);
		/* Mul, this must be EAX! */
		MOV(32, R(EAX), gpr_R(rs));
		IMUL(32, gpr_R(rt));
		MOV(32, gpr_R(MIPS_REG_HI), R(EDX));
		MOV(32, gpr_R(MIPS_REG_LO), R(EAX));
		gpr_unlock_all_x();
		break;

	case 25: /* multu (2nd) lo,hi  = unsigned mul (rs * rt) */
		gpr_flush_lock_x(EDX, INVALID_REG);
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_kill_imm(MIPS_REG_LO, false, true);
		gpr_kill_imm(rt, true, false);
		MOV(32, R(EAX), gpr_R(rs));
		MUL(32, gpr_R(rt));
		MOV(32, gpr_R(MIPS_REG_HI), R(EDX));
		MOV(32, gpr_R(MIPS_REG_LO), R(EAX));
		gpr_unlock_all_x();
		break;

	case 26: /* div */
	{
		FixupBranch divZero, notOverflow, notOverflow2, skip2, skip, positiveDivZero;

		gpr_flush_lock_x(EDX, INVALID_REG);
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_kill_imm(MIPS_REG_LO, false, true);
		/* For CMP. */
		gpr_kill_imm(rs, true, false);
		gpr_kill_imm(rt, true, false);

		MOV(32, R(EAX), gpr_R(rs));

		CMP(32, gpr_R(rt), Imm32(0));
		divZero = J_CC(CC_E, false);

		/* INT_MAX / -1 would overflow. */
		CMP(32, gpr_R(rs), Imm32(0x80000000));
		notOverflow = J_CC(CC_NE, false);
		CMP(32, gpr_R(rt), Imm32((u32)-1));
		notOverflow2 = J_CC(CC_NE, false);
		MOV(32, gpr_R(MIPS_REG_LO), Imm32(0x80000000));
		MOV(32, gpr_R(MIPS_REG_HI), Imm32(0)); /* Hardware leaves the remainder at zero. */
		skip2 = J(false);

		SetJumpTarget(notOverflow);
		SetJumpTarget(notOverflow2);

		CDQ();
		IDIV(32, gpr_R(rt));
		MOV(32, gpr_R(MIPS_REG_HI), R(EDX));
		MOV(32, gpr_R(MIPS_REG_LO), R(EAX));
		skip = J(false);

		SetJumpTarget(divZero);
		MOV(32, gpr_R(MIPS_REG_HI), R(EAX));
		MOV(32, gpr_R(MIPS_REG_LO), Imm32(-1));
		CMP(32, R(EAX), Imm32(0));
		positiveDivZero = J_CC(CC_GE, false);
		MOV(32, gpr_R(MIPS_REG_LO), Imm32(1));

		SetJumpTarget(positiveDivZero);
		SetJumpTarget(skip);
		SetJumpTarget(skip2);
		gpr_unlock_all_x();
	}
	break;

	case 27: /* divu */
	{
		FixupBranch divZero, skip, moreThan16Bit;

		gpr_flush_lock_x(EDX, INVALID_REG);
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_kill_imm(MIPS_REG_LO, false, true);
		gpr_kill_imm(rt, true, false);

		MOV(32, R(EAX), gpr_R(rs));
		MOV(32, R(EDX), Imm32(0));

		CMP(32, gpr_R(rt), Imm32(0));
		divZero = J_CC(CC_E, false);

		DIV(32, gpr_R(rt));
		MOV(32, gpr_R(MIPS_REG_HI), R(EDX));
		MOV(32, gpr_R(MIPS_REG_LO), R(EAX));
		skip = J(false);

		SetJumpTarget(divZero);
		MOV(32, gpr_R(MIPS_REG_HI), R(EAX));
		MOV(32, gpr_R(MIPS_REG_LO), Imm32(-1));
		CMP(32, R(EAX), Imm32(0xFFFF));
		moreThan16Bit = J_CC(CC_A, false);
		MOV(32, gpr_R(MIPS_REG_LO), Imm32(0xFFFF));

		SetJumpTarget(moreThan16Bit);
		SetJumpTarget(skip);
		gpr_unlock_all_x();
	}
	break;

	case 28: /* madd */
		gpr_flush_lock_x(EDX, INVALID_REG);
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_kill_imm(MIPS_REG_LO, false, true);
		gpr_kill_imm(rt, true, false);
		MOV(32, R(EAX), gpr_R(rs));
		IMUL(32, gpr_R(rt));
		ADD(32, gpr_R(MIPS_REG_LO), R(EAX));
		ADC(32, gpr_R(MIPS_REG_HI), R(EDX));
		gpr_unlock_all_x();
		break;

	case 29: /* maddu */
		gpr_flush_lock_x(EDX, INVALID_REG);
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_kill_imm(MIPS_REG_LO, false, true);
		gpr_kill_imm(rt, true, false);
		MOV(32, R(EAX), gpr_R(rs));
		MUL(32, gpr_R(rt));
		ADD(32, gpr_R(MIPS_REG_LO), R(EAX));
		ADC(32, gpr_R(MIPS_REG_HI), R(EDX));
		gpr_unlock_all_x();
		break;

	case 46: /* msub */
		gpr_flush_lock_x(EDX, INVALID_REG);
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_kill_imm(MIPS_REG_LO, false, true);
		gpr_kill_imm(rt, true, false);
		MOV(32, R(EAX), gpr_R(rs));
		IMUL(32, gpr_R(rt));
		SUB(32, gpr_R(MIPS_REG_LO), R(EAX));
		SBB(32, gpr_R(MIPS_REG_HI), R(EDX));
		gpr_unlock_all_x();
		break;

	case 47: /* msubu */
		gpr_flush_lock_x(EDX, INVALID_REG);
		gpr_kill_imm(MIPS_REG_HI, false, true);
		gpr_kill_imm(MIPS_REG_LO, false, true);
		gpr_kill_imm(rt, true, false);
		MOV(32, R(EAX), gpr_R(rs));
		MUL(32, gpr_R(rt));
		SUB(32, gpr_R(MIPS_REG_LO), R(EAX));
		SBB(32, gpr_R(MIPS_REG_HI), R(EDX));
		gpr_unlock_all_x();
		break;

	default:
		DISABLE;
	}
}

#endif
