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

#include "Common/BitScan.h"
#include "Core/MIPS/ARM64/Arm64Jit.h"
#include "Core/MIPS/ARM64/Arm64RegCache.h"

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

typedef void (*arith_t)(ARM64Reg dst, ARM64Reg src, ARM64Reg src2);
typedef bool (*arith_imm_t)(ARM64Reg dst, ARM64Reg src, u64 val);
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
		gpr_set_imm(rt, eval((u32)gpr_get_imm(rs), uimm));
		return;
	}
	gpr_map_dirty_in(rt, rs, true);
	if (!try_arith(gpr_R(rt), gpr_R(rs), uimm))
	{
		MOVI2R(SCRATCH1, uimm);
		arith(gpr_R(rt), gpr_R(rs), SCRATCH1);
	}
}

void arm64_comp_IType(void *jit, u32 op)
{
	u32 uimm = op & 0xFFFF;
	s32 simm = (s16)(op & 0xFFFF);
	u32 suimm = (u32)(s16)(op & 0xFFFF);
	bool shift;
	u32 val;

	int rt = _RT;
	int rs = _RS;

	/* noop, won't write to ZERO. */
	if (rt == 0)
		return;

	switch (op >> 26)
	{
	case 8: /* same as addiu? */
	case 9: /* R(rt) = R(rs) + simm; break;	//addiu */
		/* Special-case for small adjustments of pointerified registers. Commonly for SP but happens for others. */
		if (rs == rt && gpr_is_mapped_as_pointer(rs) && IsImmArithmetic(simm < 0 ? -simm : simm, &val, &shift))
		{
			const ARM64Reg r = gpr_RPtr(rs);

			gpr_mark_dirty(r);
			ADDI2R(EncodeRegTo64(r), EncodeRegTo64(r), simm, INVALID_REG);
		}
		else if (simm >= 0)
			CompImmLogic(rs, rt, simm, ADD, TryADDI2R, EvalAdd);
		else
			CompImmLogic(rs, rt, -simm, SUB, TrySUBI2R, EvalSub);
		break;

	case 12:
		CompImmLogic(rs, rt, uimm, AND, TryANDI2R, EvalAnd);
		break;
	case 13:
		CompImmLogic(rs, rt, uimm, ORR, TryORRI2R, EvalOr);
		break;
	case 14:
		CompImmLogic(rs, rt, uimm, EOR, TryEORI2R, EvalEor);
		break;

	case 10: /* R(rt) = (s32)R(rs) < simm; break; //slti */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rt, (s32)gpr_get_imm(rs) < simm ? 1 : 0);
			break;
		}
		else if (simm == 0)
		{
			gpr_map_dirty_in(rt, rs, true);
			/* Grab the sign bit (< 0) as 1/0.  Slightly faster than a shift. */
			UBFX(gpr_R(rt), gpr_R(rs), 31, 1);
			break;
		}
		gpr_map_dirty_in(rt, rs, true);
		if (!TryCMPI2R(gpr_R(rs), (u32)simm))
		{
			MOVI2R(SCRATCH1, simm);
			CMP(gpr_R(rs), SCRATCH1);
		}
		CSET(gpr_R(rt), CC_LT);
		break;

	case 11: /* R(rt) = R(rs) < suimm; break; //sltiu */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rt, gpr_get_imm(rs) < suimm ? 1 : 0);
			break;
		}
		gpr_map_dirty_in(rt, rs, true);
		if (!TryCMPI2R(gpr_R(rs), suimm))
		{
			MOVI2R(SCRATCH1, suimm);
			CMP(gpr_R(rs), SCRATCH1);
		}
		CSET(gpr_R(rt), CC_LO);
		break;

	case 15: /* R(rt) = uimm << 16;	 //lui */
		gpr_set_imm(rt, uimm << 16);
		break;

	default:
		COMP_GENERIC(op);
		break;
	}
}

void arm64_comp_RType2(void *jit, u32 op)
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
			gpr_set_imm(rd, clz32((u32)gpr_get_imm(rs)));
			break;
		}
		gpr_map_dirty_in(rd, rs, true);
		CLZ(gpr_R(rd), gpr_R(rs));
		break;
	case 23: /* clo */
		if (gpr_is_imm(rs))
		{
			gpr_set_imm(rd, clz32(~(u32)gpr_get_imm(rs)));
			break;
		}
		gpr_map_dirty_in(rd, rs, true);
		MVN(gpr_R(rd), gpr_R(rs));
		CLZ(gpr_R(rd), gpr_R(rd));
		break;
	default:
		DISABLE;
	}
}

static void CompType3(int rd, int rs, int rt, arith_t arith, arith_imm_t try_arith, eval_t eval, bool symmetric)
{
	if (gpr_is_imm(rs) && gpr_is_imm(rt))
	{
		gpr_set_imm(rd, eval((u32)gpr_get_imm(rs), (u32)gpr_get_imm(rt)));
		return;
	}

	/* Optimize anything against zero. */
	if (gpr_is_imm(rs) && gpr_get_imm(rs) == 0)
	{
		gpr_map_dirty_in(rd, rt, true);
		arith(gpr_R(rd), WZR, gpr_R(rt));
		return;
	}
	if (gpr_is_imm(rt) && gpr_get_imm(rt) == 0)
	{
		gpr_map_dirty_in(rd, rs, true);
		arith(gpr_R(rd), gpr_R(rs), WZR);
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

	/* Can't do the RSB optimization on ARM64 - no RSB! */

	/* Generic solution.  If it's an imm, better to flush at this point. */
	gpr_map_dirty_in_in(rd, rs, rt, true);
	arith(gpr_R(rd), gpr_R(rs), gpr_R(rt));
}

void arm64_comp_RType3(void *jit, u32 op)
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
		gpr_map_dirty_in_in(rd, rt, rs, false);
		CMP_I(gpr_R(rt), 0, false);
		CSEL(gpr_R(rd), gpr_R(rs), gpr_R(rd), CC_EQ);
		break;
	case 11: /* if (R(rt)) R(rd) = R(rs);		break; //movn */
		gpr_map_dirty_in_in(rd, rt, rs, false);
		CMP_I(gpr_R(rt), 0, false);
		CSEL(gpr_R(rd), gpr_R(rs), gpr_R(rd), CC_NEQ);
		break;

	case 32: /* R(rd) = R(rs) + R(rt);           break; //add */
	case 33: /* R(rd) = R(rs) + R(rt);           break; //addu */
		if (gpr_is_imm(rs) && gpr_get_imm(rs) == 0 && !gpr_is_imm(rt))
		{
			/* Special case: actually a mov, avoid arithmetic. */
			gpr_map_dirty_in(rd, rt, true);
			MOV(gpr_R(rd), gpr_R(rt));
		}
		else if (gpr_is_imm(rt) && gpr_get_imm(rt) == 0 && !gpr_is_imm(rs))
		{
			gpr_map_dirty_in(rd, rs, true);
			MOV(gpr_R(rd), gpr_R(rs));
		}
		else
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
		CompType3(rd, rs, rt, ORR, TryORRI2R, EvalOr, true);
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

			if (rhsImm == 0)
			{
				gpr_map_dirty_in(rd, lhs, true);
				MVN(gpr_R(rd), gpr_R(lhs));
			}
			else
			{
				u32 n, imm_s, imm_r;

				if (IsImmLogical(rhsImm, 32, &n, &imm_s, &imm_r))
				{
					/* Great, we can avoid flushing a reg. */
					gpr_map_dirty_in(rd, lhs, true);
					ORRI2R(gpr_R(rd), gpr_R(lhs), rhsImm, INVALID_REG);
				}
				else
				{
					gpr_map_dirty_in_in(rd, rs, rt, true);
					ORR(gpr_R(rd), gpr_R(rs), gpr_R(rt));
				}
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
			gpr_map_dirty_in_in(rd, rs, rt, true);
			CMP(gpr_R(rs), gpr_R(rt));
			CSET(gpr_R(rd), CC_LT);
		}
		break;

	case 43: /* R(rd) = R(rs) < R(rt);           break; //sltu */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
			gpr_set_imm(rd, gpr_get_imm(rs) < gpr_get_imm(rt));
		else
		{
			gpr_map_dirty_in_in(rd, rs, rt, true);
			CMP(gpr_R(rs), gpr_R(rt));
			CSET(gpr_R(rd), CC_LO);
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
		CSEL(gpr_R(rd), gpr_R(rs), gpr_R(rt), CC_GE);
		break;

	case 45: /* R(rd) = min(R(rs), R(rt));       break; //min */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
		{
			gpr_set_imm(rd, (s32)gpr_get_imm(rs) < (s32)gpr_get_imm(rt) ? gpr_get_imm(rs) : gpr_get_imm(rt));
			break;
		}
		gpr_map_dirty_in_in(rd, rs, rt, true);
		CMP(gpr_R(rs), gpr_R(rt));
		CSEL(gpr_R(rd), gpr_R(rs), gpr_R(rt), CC_LE);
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
		MOV_S(gpr_R(rd), gpr_R(rt), shiftType, sa);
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
	switch (shiftType)
	{
	case ST_LSL:
		LSLV(gpr_R(rd), gpr_R(rt), gpr_R(rs));
		break;
	case ST_LSR:
		LSRV(gpr_R(rd), gpr_R(rt), gpr_R(rs));
		break;
	case ST_ASR:
		ASRV(gpr_R(rd), gpr_R(rt), gpr_R(rs));
		break;
	case ST_ROR:
		RORV(gpr_R(rd), gpr_R(rt), gpr_R(rs));
		break;
	}
}

void arm64_comp_ShiftType(void *jit, u32 op)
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
		DISABLE;
	}
}

void arm64_comp_Special3(void *jit, u32 op)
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
		const u32 sourcemask = mask >> pos;

		if (gpr_is_imm(rs))
		{
			const u32 inserted = (gpr_get_imm(rs) & sourcemask) << pos;

			if (gpr_is_imm(rt))
			{
				const u32 destmask = ~(sourcemask << pos);

				gpr_set_imm(rt, (gpr_get_imm(rt) & destmask) | inserted);
				return;
			}

			/* It might be nice to avoid flushing rs, but it's a little slower and
			 * usually more instructions.  Not worth it. */
		}
		gpr_map_dirty_in(rt, rs, false);
		BFI(gpr_R(rt), gpr_R(rs), pos, size - pos);
	}
	break;
	}
}

void arm64_comp_Allegrex(void *jit, u32 op)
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
			gpr_set_imm(rd, reverse_bits32((u32)gpr_get_imm(rt)));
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

void arm64_comp_Allegrex2(void *jit, u32 op)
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
			gpr_set_imm(rd, swap_bytes32((u32)gpr_get_imm(rt)));
		else
		{
			gpr_map_dirty_in(rd, rt, true);
			REV32(gpr_R(rd), gpr_R(rt));
		}
		break;
	default:
		COMP_GENERIC(op);
		break;
	}
}

void arm64_comp_MulDivType(void *jit, u32 op)
{
	int rt = _RT;
	int rs = _RS;
	int rd = _RD;

	/* mfhi and mflo to the zero register */
	if (((op & 63) == 16 || (op & 63) == 18) && rd == MIPS_REG_ZERO)
		return;

	/* Note that in all cases below, LO is actually mapped to HI:LO.
	 * That is, the host reg is 64 bits and has HI at the top.
	 * HI is not mappable. */

	switch (op & 63)
	{
	case 16: /* R(rd) = HI; //mfhi */
		/* LO and HI are in the same reg. */
		if (gpr_is_imm(MIPS_REG_LO))
		{
			gpr_set_imm(rd, gpr_get_imm(MIPS_REG_LO) >> 32);
			break;
		}
		gpr_map_dirty_in(rd, MIPS_REG_LO, true);
		UBFX(EncodeRegTo64(gpr_R(rd)), EncodeRegTo64(gpr_R(MIPS_REG_LO)), 32, 32);
		break;

	case 17: /* HI = R(rs); //mthi */
		if (gpr_is_imm(rs) && gpr_is_imm(MIPS_REG_LO))
		{
			gpr_set_imm(MIPS_REG_LO, (gpr_get_imm(rs) << 32) | (gpr_get_imm(MIPS_REG_LO) & 0xFFFFFFFF));
			break;
		}
		gpr_map_dirty_in(MIPS_REG_LO, rs, false);
		BFI(EncodeRegTo64(gpr_R(MIPS_REG_LO)), EncodeRegTo64(gpr_R(rs)), 32, 32);
		break;

	case 18: /* R(rd) = LO; break; //mflo */
		if (gpr_is_imm(MIPS_REG_LO))
		{
			gpr_set_imm(rd, gpr_get_imm(MIPS_REG_LO) & 0xFFFFFFFF);
			break;
		}
		gpr_map_dirty_in(rd, MIPS_REG_LO, true);
		MOV(gpr_R(rd), gpr_R(MIPS_REG_LO));
		break;

	case 19: /* LO = R(rs); break; //mtlo */
		if (gpr_is_imm(rs) && gpr_is_imm(MIPS_REG_LO))
		{
			gpr_set_imm(MIPS_REG_LO, gpr_get_imm(rs) | (gpr_get_imm(MIPS_REG_LO) & ~(u64)0xFFFFFFFF));
			break;
		}
		gpr_map_dirty_in(MIPS_REG_LO, rs, false);
		BFI(EncodeRegTo64(gpr_R(MIPS_REG_LO)), EncodeRegTo64(gpr_R(rs)), 0, 32);
		break;

	case 24: /* mult (the most popular one). lo,hi  = signed mul (rs * rt) */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
		{
			s64 result = (s64)(s32)gpr_get_imm(rs) * (s64)(s32)gpr_get_imm(rt);

			gpr_set_imm(MIPS_REG_LO, (u64)result);
			break;
		}
		gpr_map_dirty_in_in(MIPS_REG_LO, rs, rt, true);
		SMULL(EncodeRegTo64(gpr_R(MIPS_REG_LO)), gpr_R(rs), gpr_R(rt));
		break;

	case 25: /* multu (2nd) lo,hi  = unsigned mul (rs * rt) */
		if (gpr_is_imm(rs) && gpr_is_imm(rt))
		{
			u64 resultBits = (u64)gpr_get_imm(rs) * (u64)gpr_get_imm(rt);

			gpr_set_imm(MIPS_REG_LO, resultBits);
			break;
		}
		gpr_map_dirty_in_in(MIPS_REG_LO, rs, rt, true);
		/* In case of pointerification, let's use UMULL. */
		UMULL(EncodeRegTo64(gpr_R(MIPS_REG_LO)), gpr_R(rs), gpr_R(rt));
		break;

	case 26: /* div */
	{
		FixupBranch skipZero, moreThan16Bit;

		/* TODO: Does this handle INT_MAX, 0, etc. correctly? */
		gpr_map_dirty_in_in(MIPS_REG_LO, rs, rt, true);
		SDIV(gpr_R(MIPS_REG_LO), gpr_R(rs), gpr_R(rt));
		MSUB(SCRATCH1, gpr_R(rt), gpr_R(MIPS_REG_LO), gpr_R(rs));

		CMPI2R(gpr_R(rt), 0, INVALID_REG);
		skipZero = B_CC(CC_NEQ);
		/* HI set properly already, we just need to set LO. */
		MOVI2R(gpr_R(MIPS_REG_LO), -1);
		CMPI2R(gpr_R(rs), 0, INVALID_REG);
		moreThan16Bit = B_CC(CC_GE);
		MOVI2R(gpr_R(MIPS_REG_LO), 1);
		SetJumpTarget(moreThan16Bit);
		SetJumpTarget(skipZero);

		BFI(EncodeRegTo64(gpr_R(MIPS_REG_LO)), SCRATCH1_64, 32, 32);
		break;
	}

	case 27: /* divu */
		/* Do we have a known power-of-two denominator?  Yes, this happens. */
		if (gpr_is_imm(rt) && (gpr_get_imm(rt) & (gpr_get_imm(rt) - 1)) == 0 && gpr_get_imm(rt) != 0)
		{
			u32 denominator = gpr_get_imm(rt);
			int shift;

			gpr_map_dirty_in(MIPS_REG_LO, rs, true);
			/* Remainder is just an AND, neat. */
			ANDI2R(SCRATCH1, gpr_R(rs), denominator - 1, SCRATCH1);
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
			BFI(EncodeRegTo64(gpr_R(MIPS_REG_LO)), SCRATCH1_64, 32, 32);
		}
		else
		{
			FixupBranch skipZero, moreThan16Bit;

			/* TODO: Does this handle INT_MAX, 0, etc. correctly? */
			gpr_map_dirty_in_in(MIPS_REG_LO, rs, rt, true);
			UDIV(gpr_R(MIPS_REG_LO), gpr_R(rs), gpr_R(rt));
			MSUB(SCRATCH1, gpr_R(rt), gpr_R(MIPS_REG_LO), gpr_R(rs));

			CMPI2R(gpr_R(rt), 0, INVALID_REG);
			skipZero = B_CC(CC_NEQ);
			/* HI set properly, we just need to set LO. */
			MOVI2R(SCRATCH2, 0xFFFF);
			MOVI2R(gpr_R(MIPS_REG_LO), -1);
			CMP(gpr_R(rs), SCRATCH2);
			moreThan16Bit = B_CC(CC_HI);
			MOV(gpr_R(MIPS_REG_LO), SCRATCH2);
			SetJumpTarget(moreThan16Bit);
			SetJumpTarget(skipZero);

			BFI(EncodeRegTo64(gpr_R(MIPS_REG_LO)), SCRATCH1_64, 32, 32);
		}
		break;

	case 28: /* madd */
		gpr_map_dirty_in_in(MIPS_REG_LO, rs, rt, false);
		SMADDL(EncodeRegTo64(gpr_R(MIPS_REG_LO)), gpr_R(rs), gpr_R(rt), EncodeRegTo64(gpr_R(MIPS_REG_LO)));
		break;

	case 29: /* maddu */
		gpr_map_dirty_in_in(MIPS_REG_LO, rs, rt, false);
		UMADDL(EncodeRegTo64(gpr_R(MIPS_REG_LO)), gpr_R(rs), gpr_R(rt), EncodeRegTo64(gpr_R(MIPS_REG_LO)));
		break;

	case 46: /* msub */
		gpr_map_dirty_in_in(MIPS_REG_LO, rs, rt, false);
		SMSUBL(EncodeRegTo64(gpr_R(MIPS_REG_LO)), gpr_R(rs), gpr_R(rt), EncodeRegTo64(gpr_R(MIPS_REG_LO)));
		break;

	case 47: /* msubu */
		gpr_map_dirty_in_in(MIPS_REG_LO, rs, rt, false);
		UMSUBL(EncodeRegTo64(gpr_R(MIPS_REG_LO)), gpr_R(rs), gpr_R(rt), EncodeRegTo64(gpr_R(MIPS_REG_LO)));
		break;

	default:
		DISABLE;
	}
}

#endif
