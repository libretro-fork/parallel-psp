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

/* FPCR interesting bits:
 * 24: FZ (flush-to-zero)
 * 23:22: RMode (0 = nearest, 1 = +inf, 2 = -inf, 3 = zero)
 * not much else is interesting for us, but should be preserved.
 * To access: MRS Xt, FPCR ;  MSR FPCR, Xt */

void ir_comp_FPU3op(void *jit, u32 op)
{
	int ft = _FT;
	int fs = _FS;
	int fd = _FD;

	switch (op & 0x3f)
	{
	case 0: ir_emit(IROP_FAdd, fd, fs, ft, 0); break; /* add: F(fd) = F(fs) + F(ft) */
	case 1: ir_emit(IROP_FSub, fd, fs, ft, 0); break; /* sub: F(fd) = F(fs) - F(ft) */
	case 2: ir_emit(IROP_FMul, fd, fs, ft, 0); break; /* mul: F(fd) = F(fs) * F(ft) */
	case 3: ir_emit(IROP_FDiv, fd, fs, ft, 0); break; /* div: F(fd) = F(fs) / F(ft) */
	default:
		INVALIDOP;
	}
}

void ir_comp_FPULS(void *jit, u32 op)
{
	s32 offset = _IMM16;
	int ft = _FT;
	int rs = _RS;

	switch (op >> 26)
	{
	case 49: /* lwc1 */
		ir_emit(IROP_LoadFloat, ft, rs, 0, offset);
		break;

	case 57: /* swc1 */
		ir_emit(IROP_StoreFloat, ft, rs, 0, offset);
		break;

	default:
		INVALIDOP;
	}
}

void ir_comp_FPUComp(void *jit, u32 op)
{
	int opc = op & 0xF;
	int fs, ft, mode;

	if (opc >= 8)
		opc -= 8; /* alias */
	if (opc == 0)
	{ /* f, sf (signalling false) */
		ir_emit(IROP_FpCondFromReg, 0, MIPS_REG_ZERO, 0, 0);
		return;
	}

	fs = _FS;
	ft = _FT;
	switch (opc)
	{
	case 1: /* un,  ngle (unordered) */
		mode = IRFCMP_EitherUnordered;
		break;
	case 2: /* eq,  seq (equal, ordered) */
		mode = IRFCMP_EqualOrdered;
		break;
	case 3: /* ueq, ngl (equal, unordered) */
		mode = IRFCMP_EqualUnordered;
		break;
	case 4: /* olt, lt (less than, ordered) */
		mode = IRFCMP_LessOrdered;
		break;
	case 5: /* ult, nge (less than, unordered) */
		mode = IRFCMP_LessUnordered;
		break;
	case 6: /* ole, le (less equal, ordered) */
		mode = IRFCMP_LessEqualOrdered;
		break;
	case 7: /* ule, ngt (less equal, unordered) */
		mode = IRFCMP_LessEqualUnordered;
		break;
	default:
		INVALIDOP;
	}
	ir_emit(IROP_FCmp, (int)mode, fs, ft, 0);
}

void ir_comp_FPU2op(void *jit, u32 op)
{
	int fs = _FS;
	int fd = _FD;

	switch (op & 0x3f)
	{
	case 4: /* sqrt: F(fd)	   = sqrtf(F(fs)) */
		ir_emit(IROP_FSqrt, fd, fs, 0, 0);
		break;
	case 5: /* abs: F(fd)    = fabsf(F(fs)) */
		ir_emit(IROP_FAbs, fd, fs, 0, 0);
		break;
	case 6: /* mov: F(fd)	   = F(fs) */
		if (fd != fs)
			ir_emit(IROP_FMov, fd, fs, 0, 0);
		break;
	case 7: /* neg: F(fd)	   = -F(fs) */
		ir_emit(IROP_FNeg, fd, fs, 0, 0);
		break;

	case 12: /* round.w.s: FsI(fd) = (int)floorf(F(fs)+0.5f) */
		ir_emit(IROP_FRound, fd, fs, 0, 0);
		break;
	case 13: /* trunc.w.s: FsI(fd) = Rto0(F(fs))) */
		ir_emit(IROP_FTrunc, fd, fs, 0, 0);
		break;
	case 14: /* ceil.w.s: FsI(fd) = (int)ceilf (F(fs)) */
		ir_emit(IROP_FCeil, fd, fs, 0, 0);
		break;
	case 15: /* floor.w.s: FsI(fd) = (int)floorf(F(fs)) */
		ir_emit(IROP_FFloor, fd, fs, 0, 0);
		break;

	case 32: /* cvt.s.w: F(fd)   = (float)FsI(fs) */
		ir_emit(IROP_FCvtSW, fd, fs, 0, 0);
		break;

	case 36: /* cvt.w.s: FsI(fd) = (int)  F(fs) */
		ir_emit(IROP_FCvtWS, fd, fs, 0, 0);
		break;

	default:
		INVALIDOP;
	}
}

void ir_comp_mxc1(void *jit, u32 op)
{
	int fs = _FS;
	int rt = _RT;

	switch ((op >> 21) & 0x1f)
	{
	case 0: /* mfc1: R(rt) = FI(fs) */
		if (rt == MIPS_REG_ZERO)
			return;
		ir_emit(IROP_FMovToGPR, rt, fs, 0, 0);
		return;

	case 2: /* cfc1 */
		if (rt == MIPS_REG_ZERO)
			return;
		if (fs == 31)
		{
			/* This needs to insert fpcond. */
			ir_emit(IROP_FpCtrlToReg, rt, 0, 0, 0);
		}
		else if (fs == 0)
			ir_emit_const(rt, MIPS_FCR0_VALUE);
		else
		{
			/* Unsupported regs are always 0. */
			ir_emit_const(rt, 0);
		}
		return;

	case 4: /* mtc1: FI(fs) = R(rt) */
		ir_emit(IROP_FMovFromGPR, fs, rt, 0, 0);
		return;

	case 6: /* ctc1 */
		if (fs == 31)
		{
			/* Set rounding mode */
			ir_restore_rounding();
			ir_emit(IROP_FpCtrlFromReg, 0, rt, 0, 0);
			/* TODO: Do the UpdateRoundingMode check at runtime? */
			ir_update_rounding();
			ir_apply_rounding();
		}
		else
		{
			/* Maybe not strictly invalid?  But likely invalid. */
			INVALIDOP;
		}
		return;
	default:
		INVALIDOP;
	}
}
