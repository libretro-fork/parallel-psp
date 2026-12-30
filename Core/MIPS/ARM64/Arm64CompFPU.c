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

#include <string.h>
#include "Core/ConfigC.h"
#include "Core/MIPS/ARM64/Arm64Jit.h"
#include "Core/MIPS/ARM64/Arm64RegCache.h"
#include "Core/MIPS/ARM64/Arm64RegCacheFPU.h"
#include "Core/MemMapC.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _FS MIPS_GET_FS(op)
#define _FT MIPS_GET_FT(op)
#define _FD MIPS_GET_FD(op)

/* FPCR interesting bits:
 * 24: FZ (flush-to-zero)
 * 23:22: RMode (0 = nearest, 1 = +inf, 2 = -inf, 3 = zero)
 * not much else is interesting for us, but should be preserved.
 * To access: MRS Xt, FPCR ;  MSR FPCR, Xt */

#define DISABLE \
	{ \
		COMP_GENERIC(op); \
		return; \
	}

void arm64_comp_FPU3op(void *jit, u32 op)
{
	int ft = _FT;
	int fs = _FS;
	int fd = _FD;

	fpr_map_dirty_in_in(fd, fs, ft, true);
	switch (op & 0x3f)
	{
	case 0:
		FADD(fpr_R(fd), fpr_R(fs), fpr_R(ft));
		break;
	case 1:
		FSUB(fpr_R(fd), fpr_R(fs), fpr_R(ft));
		break;
	case 2:
		FMUL(fpr_R(fd), fpr_R(fs), fpr_R(ft));
		break;
	case 3:
		FDIV(fpr_R(fd), fpr_R(fs), fpr_R(ft));
		break;
	default:
		DISABLE;
		return;
	}
}

void arm64_comp_FPULS(void *jit, u32 op)
{
	const s16 offset = (s16)(op & 0xFFFF);
	const int ft = _FT, rs = _RS;
	const bool pointer = !gpr_is_imm(rs) && config_fast_memory() && (offset & 3) == 0 && offset <= 16380 && offset >= 0;
	FixupBranch skips[ARM64_MAX_SKIPS];
	int count;

	/* TODO: Do something faster for the kernel's - but it hardly matters, currently this is VSH-only. */
	if (arm64_js.kernelMode)
		DISABLE;

	switch (op >> 26)
	{
	case 49: /* lwc1 */
		if (pointer)
		{
			gpr_map_as_pointer(rs);
			LDR_F(32, INDEX_UNSIGNED, fpr_map(ft, MAP_NOINIT), gpr_RPtr(rs), offset);
			break;
		}
		fpr_map(ft, MAP_NOINIT);
		count = arm64_float_address(rs, offset, skips);
		LDR_FR(32, fpr_R(ft), SCRATCH1_64, MEMBASEREG);
		arm64_skips_done(skips, count);
		break;

	case 57: /* swc1 */
		if (pointer)
		{
			gpr_map_as_pointer(rs);
			STR_F(32, INDEX_UNSIGNED, fpr_map(ft, 0), gpr_RPtr(rs), offset);
			break;
		}
		fpr_map(ft, 0);
		count = arm64_float_address(rs, offset, skips);
		STR_FR(32, fpr_R(ft), SCRATCH1_64, MEMBASEREG);
		arm64_skips_done(skips, count);
		break;

	default:
		COMP_GENERIC(op);
		break;
	}
}

void arm64_comp_FPUComp(void *jit, u32 op)
{
	/* 8 to 15 are aliases. */
	const int opc = op & 7;
	const int fs = _FS, ft = _FT;

	/* f, sf (signalling false) */
	if (opc == 0)
	{
		gpr_set_imm(MIPS_REG_FPCOND, 0);
		return;
	}

	gpr_map(MIPS_REG_FPCOND, MAP_DIRTY | MAP_NOINIT);
	fpr_map_in_in(fs, ft);
	FCMP(fpr_R(fs), fpr_R(ft));

	switch (opc)
	{
	case 1: /* un,  ngle (unordered) */
		CSET(gpr_R(MIPS_REG_FPCOND), CC_VS);
		break;
	case 2: /* eq,  seq (equal, ordered) */
		CSET(gpr_R(MIPS_REG_FPCOND), CC_EQ);
		break;
	case 3: /* ueq, ngl (equal, unordered) */
		CSET(gpr_R(MIPS_REG_FPCOND), CC_EQ);
		/* If ordered, use the above result.  If unordered, use ZR+1 (being 1.) */
		CSINC(gpr_R(MIPS_REG_FPCOND), gpr_R(MIPS_REG_FPCOND), WZR, CC_VC);
		return;
	case 4: /* olt, lt (less than, ordered) */
		CSET(gpr_R(MIPS_REG_FPCOND), CC_LO);
		break;
	case 5: /* ult, nge (less than, unordered) */
		CSET(gpr_R(MIPS_REG_FPCOND), CC_LT);
		break;
	case 6: /* ole, le (less equal, ordered) */
		CSET(gpr_R(MIPS_REG_FPCOND), CC_LS);
		break;
	case 7: /* ule, ngt (less equal, unordered) */
		CSET(gpr_R(MIPS_REG_FPCOND), CC_LE);
		break;
	}
}

/* A NaN is 0x7FFFFFFF. */
static void write_to_int(ARM64Reg fd, ARM64Reg fs, RoundingMode round)
{
	FixupBranch skip;

	/* fd can be fs. */
	FCMP(fs, fs);
	FCVTS(fd, fs, round);
	skip = B_CC(CC_VC);
	MOVI2R(SCRATCH1, 0x7FFFFFFF);
	FMOV(fd, SCRATCH1);
	SetJumpTarget(skip);
}

void arm64_comp_FPU2op(void *jit, u32 op)
{
	int fs = _FS;
	int fd = _FD;

	switch (op & 0x3f)
	{
	case 4: /* F(fd)	   = sqrtf(F(fs));            break; //sqrt */
		fpr_map_dirty_in(fd, fs, true);
		FSQRT(fpr_R(fd), fpr_R(fs));
		break;
	case 5: /* F(fd)    = fabsf(F(fs));            break; //abs */
		fpr_map_dirty_in(fd, fs, true);
		FABS(fpr_R(fd), fpr_R(fs));
		break;
	case 6: /* F(fd)	   = F(fs);                   break; //mov */
		fpr_map_dirty_in(fd, fs, true);
		FMOV(fpr_R(fd), fpr_R(fs));
		break;
	case 7: /* F(fd)	   = -F(fs);                  break; //neg */
		fpr_map_dirty_in(fd, fs, true);
		FNEG(fpr_R(fd), fpr_R(fs));
		break;

	case 12: /* round.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_N);
		break;
	case 13: /* trunc.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_Z);
		break;
	case 14: /* ceil.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_P);
		break;
	case 15: /* floor.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_M);
		break;

	case 32: /* F(fd)   = (float)FsI(fs);          break; //cvt.s.w */
		fpr_map_dirty_in(fd, fs, true);
		SCVTF(fpr_R(fd), fpr_R(fs));
		break;

	case 36: /* FsI(fd) = (int)  F(fs);            break; //cvt.w.s */
		fpr_map_dirty_in(fd, fs, true);
		if (arm64_js.hasSetRounding)
		{
			/* We're just going to defer to our cached func.  Here's the arg. */
			FMOV(S0, fpr_R(fs));

			MOVP2R(SCRATCH1_64, &arm64_js.currentRoundingFunc);
			LDR(INDEX_UNSIGNED, SCRATCH1_64, SCRATCH1_64, 0);

			BLR(SCRATCH1_64);

			FMOV(fpr_R(fd), S0);
		}
		else
		{
			write_to_int(fpr_R(fd), fpr_R(fs), ROUND_N);
		}
		break;

	default:
		DISABLE;
	}
}

void arm64_comp_mxc1(void *jit, u32 op)
{
	int fs = _FS;
	int rt = _RT;

	switch ((op >> 21) & 0x1f)
	{
	case 0: /* R(rt) = FI(fs); break; //mfc1 */
		if (rt == MIPS_REG_ZERO)
			return;
		gpr_map(rt, MAP_DIRTY | MAP_NOINIT);
		if (fpr_is_mapped(fs))
			FMOV(gpr_R(rt), fpr_R(fs));
		else
			LDR(INDEX_UNSIGNED, gpr_R(rt), CTXREG, fpr_offset(fs));
		return;

	case 2: /* cfc1 */
		if (rt == MIPS_REG_ZERO)
			return;
		if (fs == 31)
		{
			if (gpr_is_imm(MIPS_REG_FPCOND))
			{
				gpr_map(rt, MAP_DIRTY | MAP_NOINIT);
				LDR(INDEX_UNSIGNED, gpr_R(rt), CTXREG, (int)offsetof(MIPSState, fcr31));
				if (gpr_get_imm(MIPS_REG_FPCOND) & 1)
					ORRI2R(gpr_R(rt), gpr_R(rt), 0x1 << 23, SCRATCH2);
				else
					ANDI2R(gpr_R(rt), gpr_R(rt), ~(0x1 << 23), SCRATCH2);
			}
			else
			{
				gpr_map_dirty_in(rt, MIPS_REG_FPCOND, true);
				LDR(INDEX_UNSIGNED, gpr_R(rt), CTXREG, (int)offsetof(MIPSState, fcr31));
				BFI(gpr_R(rt), gpr_R(MIPS_REG_FPCOND), 23, 1);
			}
		}
		else if (fs == 0)
			gpr_set_imm(rt, MIPS_FCR0_VALUE);
		else
		{
			/* Unsupported regs are always 0. */
			gpr_set_imm(rt, 0);
		}
		return;

	case 4: /* FI(fs) = R(rt);	break; //mtc1 */
		if (gpr_is_imm(rt))
		{
			/* This can't be run on LO/HI. */
			u32 ival = (u32)gpr_get_imm(rt);
			float floatval;

			memcpy(&floatval, &ival, sizeof(floatval));
			/* If zero, just zero it. */
			fpr_map(fs, MAP_NOINIT | MAP_DIRTY);
			if (ival == 0)
				FMOV(fpr_R(fs), WZR); /* This is supposedly special cased in hardware to be fast. */
			else if (!TryMOVI2F(fpr_R(fs), floatval))
			{
				/* Materialize the register and do a cross move. */
				gpr_map(rt, 0);
				FMOV(fpr_R(fs), gpr_R(rt));
			}
		}
		else
		{
			gpr_map(rt, 0);
			fpr_map(fs, MAP_NOINIT | MAP_DIRTY);
			FMOV(fpr_R(fs), gpr_R(rt));
		}
		return;

	case 6: /* ctc1 */
		if (fs == 31)
		{
			const bool wasImm = gpr_is_imm(rt);
			u32 immVal = 0xFFFFFFFF;

			/* Must clear before setting, since ApplyRoundingMode() assumes it was cleared. */
			arm64_restore_rounding(false);
			if (wasImm)
			{
				immVal = (u32)gpr_get_imm(rt);
				gpr_set_imm(MIPS_REG_FPCOND, (immVal >> 23) & 1);
				gpr_map(rt, 0);
			}
			else
				gpr_map_dirty_in(MIPS_REG_FPCOND, rt, true);

			/* Update MIPS state. Only these bits can be written (pspautotests cpu/fpu/fcr). */
			ANDI2R(SCRATCH1, gpr_R(rt), 0x0181FFFF, SCRATCH2);
			STR(INDEX_UNSIGNED, SCRATCH1, CTXREG, (int)offsetof(MIPSState, fcr31));
			if (!wasImm)
			{
				UBFX(gpr_R(MIPS_REG_FPCOND), gpr_R(rt), 23, 1);
				/* TODO: We do have the fcr31 value in a register here, could use that in UpdateRoundingMode to avoid reloading it. */
				arm64_update_rounding(0xFFFFFFFF);
			}
			else
				arm64_update_rounding(immVal);
			arm64_apply_rounding(false);
		}
		else
			COMP_GENERIC(op);
		return;
	default:
		DISABLE;
	}
}

#endif
