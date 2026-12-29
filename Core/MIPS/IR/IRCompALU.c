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

#include "Core/MIPS/IR/IRFrontend.h"

void ir_comp_IType(void *jit, u32 op)
{
	u32 uimm = (u16)_IMM16;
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
		ir_emit(IROP_AddConst, rt, rs, 0, (u32)simm);
		break;

	case 12: ir_emit(IROP_AndConst, rt, rs, 0, uimm); break;
	case 13: ir_emit(IROP_OrConst, rt, rs, 0, uimm); break;
	case 14: ir_emit(IROP_XorConst, rt, rs, 0, uimm); break;

	case 10: /* slti: R(rt) = (s32)R(rs) < simm */
		ir_emit(IROP_SltConst, rt, rs, 0, (u32)simm);
		break;

	case 11: /* sltiu: R(rt) = R(rs) < suimm */
		ir_emit(IROP_SltUConst, rt, rs, 0, suimm);
		break;

	case 15: /* lui: R(rt) = uimm << 16 */
		ir_emit_const(rt, uimm << 16);
		break;

	default:
		INVALIDOP;
	}
}

void ir_comp_RType2(void *jit, u32 op)
{
	int rs = _RS;
	int rd = _RD;

	/* Don't change $zr. */
	if (rd == MIPS_REG_ZERO)
		return;

	switch (op & 63)
	{
	case 22: /* clz */
		ir_emit(IROP_Clz, rd, rs, 0, 0);
		break;
	case 23: /* clo */
		ir_emit(IROP_Not, IRTEMP_0, rs, 0, 0);
		ir_emit(IROP_Clz, rd, IRTEMP_0, 0, 0);
		break;
	default:
		INVALIDOP;
	}
}

void ir_comp_RType3(void *jit, u32 op)
{
	int rt = _RT;
	int rs = _RS;
	int rd = _RD;

	/* noop, won't write to ZERO. */
	if (rd == MIPS_REG_ZERO)
		return;

	switch (op & 63)
	{
	case 10: /* movz: if (!R(rt)) R(rd) = R(rs) */
		ir_emit(IROP_MovZ, rd, rt, rs, 0);
		break;
	case 11: /* movn: if (R(rt)) R(rd) = R(rs) */
		ir_emit(IROP_MovNZ, rd, rt, rs, 0);
		break;

	case 32: /* add: R(rd) = R(rs) + R(rt) */
	case 33: /* addu: R(rd) = R(rs) + R(rt) */
		ir_emit(IROP_Add, rd, rs, rt, 0);
		break;

	case 34: /* sub: R(rd) = R(rs) - R(rt) */
	case 35: /* subu: R(rd) = R(rs) - R(rt) */
		ir_emit(IROP_Sub, rd, rs, rt, 0);
		break;

	case 36: /* and: R(rd) = R(rs) & R(rt) */
		ir_emit(IROP_And, rd, rs, rt, 0);
		break;
	case 37: /* or: R(rd) = R(rs) | R(rt) */
		ir_emit(IROP_Or, rd, rs, rt, 0);
		break;
	case 38: /* xor/eor: R(rd) = R(rs) ^ R(rt) */
		ir_emit(IROP_Xor, rd, rs, rt, 0);
		break;

	case 39: /* nor: R(rd) = ~(R(rs) | R(rt)) */
		if (rs == 0)
			ir_emit(IROP_Not, rd, rt, 0, 0);
		else if (rt == 0)
			ir_emit(IROP_Not, rd, rs, 0, 0);
		else
		{
			ir_emit(IROP_Or, IRTEMP_0, rs, rt, 0);
			ir_emit(IROP_Not, rd, IRTEMP_0, 0, 0);
		}
		break;

	case 42: /* slt: R(rd) = (int)R(rs) < (int)R(rt) */
		ir_emit(IROP_Slt, rd, rs, rt, 0);
		break;

	case 43: /* sltu: R(rd) = R(rs) < R(rt) */
		ir_emit(IROP_SltU, rd, rs, rt, 0);
		break;

	case 44: /* max: R(rd) = max(R(rs), R(rt)) */
		ir_emit(IROP_Max, rd, rs, rt, 0);
		break;

	case 45: /* min: R(rd) = min(R(rs), R(rt)) */
		ir_emit(IROP_Min, rd, rs, rt, 0);
		break;

	default:
		INVALIDOP;
	}
}

static void CompShiftImm(u32 op, IROp shiftOpImm, int sa)
{
	int rd = _RD;
	int rt = _RT;

	ir_emit(shiftOpImm, rd, rt, sa, 0);
}

static void CompShiftVar(u32 op, IROp shiftOp)
{
	int rd = _RD;
	int rt = _RT;
	int rs = _RS;

	if (ir_opts.optimizeForInterpreter)
	{
		/* The interpreter already masks where needed, don't need to generate extra ops. */
		ir_emit(shiftOp, rd, rt, rs, 0);
	}
	else
	{
		ir_emit(IROP_AndConst, IRTEMP_0, rs, 0, (u32)31);
		ir_emit(shiftOp, rd, rt, IRTEMP_0, 0);
	}
}

void ir_comp_ShiftType(void *jit, u32 op)
{
	int rs = _RS;
	int rd = _RD;
	int sa = _SA;

	/* noop, won't write to ZERO. */
	if (rd == MIPS_REG_ZERO)
		return;

	/* WARNING: srl/rotr and srlv/rotrv share encodings (differentiated using unused bits.) */
	switch (op & 0x3f)
	{
	case 0: CompShiftImm(op, IROP_ShlImm, sa); break; /* sll */
	case 2: CompShiftImm(op, (rs == 1 ? IROP_RorImm : IROP_ShrImm), sa); break; /* srl */
	case 3: CompShiftImm(op, IROP_SarImm, sa); break; /* sra */
	case 4: CompShiftVar(op, IROP_Shl); break; /* sllv */
	case 6: CompShiftVar(op, (sa == 1 ? IROP_Ror : IROP_Shr)); break; /* srlv */
	case 7: CompShiftVar(op, IROP_Sar); break; /* srav */

	default:
		INVALIDOP;
	}
}

void ir_comp_Special3(void *jit, u32 op)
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
		if (pos != 0)
		{
			ir_emit(IROP_ShrImm, rt, rs, pos, 0);
			ir_emit(IROP_AndConst, rt, rt, 0, mask);
		}
		else
			ir_emit(IROP_AndConst, rt, rs, 0, mask);
		break;

	case 0x4: /* ins */
	{
		/* TODO: Might be good to support natively in the interpreter. Though, would have to
		 * abuse a register as a constant */
		u32 sourcemask = mask >> pos;
		u32 destmask = ~(sourcemask << pos);

		if (size != 32)
		{
			/* Need to use the sourcemask. */
			ir_emit(IROP_AndConst, IRTEMP_0, rs, 0, sourcemask);
			if (pos != 0)
				ir_emit(IROP_ShlImm, IRTEMP_0, IRTEMP_0, pos, 0);
		}
		else
		{
			/* If the shl takes care of the sourcemask, don't need to and. */
			if (pos != 0)
				ir_emit(IROP_ShlImm, IRTEMP_0, rs, pos, 0);
			else
				ir_emit(IROP_Mov, IRTEMP_0, rs, 0, 0);
		}
		ir_emit(IROP_AndConst, rt, rt, 0, destmask);
		ir_emit(IROP_Or, rt, rt, IRTEMP_0, 0);
	}
	break;

	default:
		INVALIDOP;
	}
}

void ir_comp_Allegrex(void *jit, u32 op)
{
	int rt = _RT;
	int rd = _RD;

	/* Don't change $zr. */
	if (rd == MIPS_REG_ZERO)
		return;

	switch ((op >> 6) & 31)
	{
	case 16: /* seb: R(rd) = SignExtend8ToU32(R(rt)) */
		ir_emit(IROP_Ext8to32, rd, rt, 0, 0);
		break;

	case 24: /* seh */
		ir_emit(IROP_Ext16to32, rd, rt, 0, 0);
		break;

	case 20: /* bitrev */
		ir_emit(IROP_ReverseBits, rd, rt, 0, 0);
		break;

	default:
		INVALIDOP;
	}
}

void ir_comp_Allegrex2(void *jit, u32 op)
{
	int rt = _RT;
	int rd = _RD;

	/* Don't change $zr. */
	if (rd == MIPS_REG_ZERO)
		return;

	switch (op & 0x3ff)
	{
	case 0xA0: /* wsbh */
		ir_emit(IROP_BSwap16, rd, rt, 0, 0);
		break;
	case 0xE0: /* wsbw */
		ir_emit(IROP_BSwap32, rd, rt, 0, 0);
		break;
	default:
		INVALIDOP;
	}
}

void ir_comp_MulDivType(void *jit, u32 op)
{
	int rt = _RT;
	int rs = _RS;
	int rd = _RD;

	switch (op & 63)
	{
	case 16: /* mfhi: R(rd) = HI */
		if (rd != MIPS_REG_ZERO)
			ir_emit(IROP_MfHi, rd, 0, 0, 0);
		break;

	case 17: /* mthi: HI = R(rs) */
		ir_emit(IROP_MtHi, 0, rs, 0, 0);
		break;

	case 18: /* mflo: R(rd) = LO */
		if (rd != MIPS_REG_ZERO)
			ir_emit(IROP_MfLo, rd, 0, 0, 0);
		break;

	case 19: /* mtlo: LO = R(rs) */
		ir_emit(IROP_MtLo, 0, rs, 0, 0);
		break;

	case 24: /* mult (the most popular one). lo,hi  = signed mul (rs * rt) */
		ir_emit(IROP_Mult, 0, rs, rt, 0);
		break;

	case 25: /* multu (2nd) lo,hi  = unsigned mul (rs * rt) */
		ir_emit(IROP_MultU, 0, rs, rt, 0);
		break;

	case 26: /* div */
		ir_emit(IROP_Div, 0, rs, rt, 0);
		break;

	case 27: /* divu */
		ir_emit(IROP_DivU, 0, rs, rt, 0);
		break;

	case 28: /* madd */
		ir_emit(IROP_Madd, 0, rs, rt, 0);
		break;

	case 29: /* maddu */
		ir_emit(IROP_MaddU, 0, rs, rt, 0);
		break;

	case 46: /* msub */
		ir_emit(IROP_Msub, 0, rs, rt, 0);
		break;

	case 47: /* msubu */
		ir_emit(IROP_MsubU, 0, rs, rt, 0);
		break;

	default:
		INVALIDOP;
	}
}
