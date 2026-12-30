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

#include <stddef.h>
#include "Core/ConfigC.h"
#include "Core/MIPS/ARM/ArmJit.h"
#include "Core/MIPS/ARM/ArmRegCache.h"
#include "Core/MIPS/ARM/ArmRegCacheFPU.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _FS MIPS_GET_FS(op)
#define _FT MIPS_GET_FT(op)
#define _FD MIPS_GET_FD(op)

#define DISABLE \
	{ \
		COMP_GENERIC(op); \
		return; \
	}

void arm_comp_FPU3op(void *jit, u32 op)
{
	const int ft = _FT, fs = _FS, fd = _FD;

	fpr_map_dirty_in_in(fd, fs, ft, true);
	switch (op & 0x3f)
	{
	case 0: /* add.s */
		VADD(fpr_R(fd), fpr_R(fs), fpr_R(ft));
		break;
	case 1: /* sub.s */
		VSUB(fpr_R(fd), fpr_R(fs), fpr_R(ft));
		break;
	case 2: /* mul.s */
	{
		const u32 next = mips_instruction_at(arm_js.compilerPC + 4, false);

		/* With neg.s of the result to the same register */
		if (!arm_js.inDelaySlot && next == (0x46000007 | (u32)fd << 6 | (u32)fd << 11))
		{
			VNMUL(fpr_R(fd), fpr_R(fs), fpr_R(ft));
			arm_eat_instruction(next);
		}
		else
			VMUL(fpr_R(fd), fpr_R(fs), fpr_R(ft));
		break;
	}
	case 3: /* div.s */
		VDIV(fpr_R(fd), fpr_R(fs), fpr_R(ft));
		break;
	default:
		DISABLE;
	}
}

void arm_comp_FPULS(void *jit, u32 op)
{
	const s16 offset = (s16)(op & 0xFFFF);
	const int ft = _FT, rs = _RS;
	const bool pointer = !gpr_is_imm(rs) && config_fast_memory() && (offset & 3) == 0 && offset < 0x400 && offset > -0x400;

	/* TODO: Do something faster for the kernel's - but it hardly matters, currently this is VSH-only. */
	if (arm_js.kernelMode)
		DISABLE;

	switch (op >> 26)
	{
	case 49: /* lwc1 */
		if (pointer)
		{
			gpr_map_as_pointer(rs);
			VLDR(fpr_map(ft, MAP_NOINIT), gpr_RPtr(rs), offset);
			break;
		}
		fpr_map(ft, MAP_NOINIT);
		if (arm_float_address(rs, offset))
		{
			VLDR(fpr_R(ft), SCRATCH1, 0);
			SetCC(CC_EQ);
			MOVI2F(fpr_R(ft), 0.0f, SCRATCH1, false);
			SetCC(CC_AL);
		}
		else
			VLDR(fpr_R(ft), SCRATCH1, 0);
		break;

	case 57: /* swc1 */
		if (pointer)
		{
			gpr_map_as_pointer(rs);
			VSTR(fpr_map(ft, 0), gpr_RPtr(rs), offset);
			break;
		}
		fpr_map(ft, 0);
		arm_float_address(rs, offset);
		VSTR(fpr_R(ft), SCRATCH1, 0);
		SetCC(CC_AL);
		break;

	default:
		COMP_GENERIC(op);
		break;
	}
}

/* The condition is 1 if cc is true, else 0 or, for CC_AL, what it was. */
static void write_condition(CCFlags cc, CCFlags otherwise)
{
	SetCC(cc);
	MOVI2R(gpr_R(MIPS_REG_FPCOND), 1);
	SetCC(otherwise);
	if (otherwise != CC_AL)
		MOVI2R(gpr_R(MIPS_REG_FPCOND), 0);
	SetCC(CC_AL);
}

void arm_comp_FPUComp(void *jit, u32 op)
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
	VCMP(fpr_R(fs), fpr_R(ft));
	VMRS_APSR(); /* Move FP flags from FPSCR to APSR (regular flags). */

	switch (opc)
	{
	case 1: /* un,  ngle (unordered) */
		write_condition(CC_VS, CC_VC);
		break;
	case 2: /* eq,  seq (equal, ordered) */
		write_condition(CC_EQ, CC_NEQ);
		break;
	case 3: /* ueq, ngl (equal, unordered) */
		write_condition(CC_EQ, CC_NEQ);
		write_condition(CC_VS, CC_AL);
		break;
	case 4: /* olt, lt (less than, ordered) */
		write_condition(CC_LO, CC_HS);
		break;
	case 5: /* ult, nge (less than, unordered) */
		write_condition(CC_LT, CC_GE);
		break;
	case 6: /* ole, le (less equal, ordered) */
		write_condition(CC_LS, CC_HI);
		break;
	case 7: /* ule, ngt (less equal, unordered) */
		write_condition(CC_LE, CC_GT);
		break;
	}
}

bool arm_set_rounding(int mode)
{
	/* Unless the game sets one it's the nearest. */
	if (mode == ROUND_CURRENT || (mode == ROUND_NEAREST && !arm_js.hasSetRounding))
		return false;
	VMRS(SCRATCH2);
	if (arm_js.hasSetRounding)
		BIC(SCRATCH1, SCRATCH2, AssumeMakeOperand2(3 << 22));
	if (mode != ROUND_NEAREST)
		ORR(SCRATCH1, arm_js.hasSetRounding ? SCRATCH1 : SCRATCH2, AssumeMakeOperand2((u32)mode << 22));
	VMSR(SCRATCH1);
	return true;
}

/* flags: 0 or ROUND_TO_ZERO, which takes no mode. A NaN is 0x7FFFFFFF. */
static void write_to_int(ARMReg fd, ARMReg fs, int mode, int flags)
{
	const bool change = arm_set_rounding(mode);

	VCMP(fs, fs);
	VCVT(fd, fs, TO_INT | IS_SIGNED | flags);
	VMRS_APSR();
	SetCC(CC_VS);
	MOVIU2F(fd, 0x7FFFFFFF, SCRATCH1);
	SetCC(CC_AL);
	if (change)
		VMSR(SCRATCH2);
}

void arm_comp_FPU2op(void *jit, u32 op)
{
	int fs = _FS;
	int fd = _FD;

	switch (op & 0x3f)
	{
	case 4: /* F(fd)	   = sqrtf(F(fs));            break; //sqrt */
		fpr_map_dirty_in(fd, fs, true);
		VSQRT(fpr_R(fd), fpr_R(fs));
		break;
	case 5: /* F(fd)    = fabsf(F(fs));            break; //abs */
		fpr_map_dirty_in(fd, fs, true);
		VABS(fpr_R(fd), fpr_R(fs));
		break;
	case 6: /* F(fd)	   = F(fs);                   break; //mov */
		fpr_map_dirty_in(fd, fs, true);
		VMOV(fpr_R(fd), fpr_R(fs));
		break;
	case 7: /* F(fd)	   = -F(fs);                  break; //neg */
		fpr_map_dirty_in(fd, fs, true);
		VNEG(fpr_R(fd), fpr_R(fs));
		break;
	case 12: /* round.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_NEAREST, 0);
		break;
	case 13: /* trunc.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_CURRENT, ROUND_TO_ZERO);
		break;
	case 14: /* ceil.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_UP, 0);
		break;
	case 15: /* floor.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_DOWN, 0);
		break;
	case 32: /* F(fd)   = (float)FsI(fs);          break; //cvt.s.w */
		fpr_map_dirty_in(fd, fs, true);
		VCVT(fpr_R(fd), fpr_R(fs), TO_FLOAT | IS_SIGNED);
		break;
	case 36: /* FsI(fd) = (int)  F(fs);            break; //cvt.w.s */
		fpr_map_dirty_in(fd, fs, true);
		write_to_int(fpr_R(fd), fpr_R(fs), ROUND_CURRENT, 0);
		break;
	default:
		DISABLE;
	}
}

void arm_comp_mxc1(void *jit, u32 op)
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
			VMOV(gpr_R(rt), fpr_R(fs));
		else
			LDR(gpr_R(rt), CTXREG, fpr_offset(fs));
		return;

	case 2: /* cfc1 */
		if (rt == MIPS_REG_ZERO)
			return;
		if (fs == 31)
		{
			if (gpr_is_imm(MIPS_REG_FPCOND))
			{
				gpr_map(rt, MAP_DIRTY | MAP_NOINIT);
				LDR(gpr_R(rt), CTXREG, (int)offsetof(MIPSState, fcr31));
				if (gpr_get_imm(MIPS_REG_FPCOND) & 1)
					ORI2R(gpr_R(rt), gpr_R(rt), 0x1 << 23, SCRATCH2);
				else
					ANDI2R(gpr_R(rt), gpr_R(rt), ~(0x1 << 23), SCRATCH2);
			}
			else
			{
				gpr_map_dirty_in(rt, MIPS_REG_FPCOND, true);
				LDR(gpr_R(rt), CTXREG, (int)offsetof(MIPSState, fcr31));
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
		if (gpr_is_imm(rt) && gpr_get_imm(rt) == 0)
		{
			fpr_map(fs, MAP_NOINIT);
			MOVI2F(fpr_R(fs), 0.0f, R0, false);
		}
		else
		{
			gpr_map(rt, 0);
			fpr_map(fs, MAP_NOINIT);
			VMOV(fpr_R(fs), gpr_R(rt));
		}
		return;

	case 6: /* ctc1 */
		if (fs == 31)
		{
			const bool wasImm = gpr_is_imm(rt);
			u32 immVal = 0xFFFFFFFF;

			/* Must clear before setting, since ApplyRoundingMode() assumes it was cleared. */
			arm_restore_rounding(false);
			if (wasImm)
			{
				immVal = gpr_get_imm(rt);
				gpr_set_imm(MIPS_REG_FPCOND, (immVal >> 23) & 1);
				gpr_map(rt, 0);
			}
			else
				gpr_map_dirty_in(MIPS_REG_FPCOND, rt, true);

			/* Update MIPS state. Only these bits can be written (pspautotests cpu/fpu/fcr). */
			ANDI2R(SCRATCH1, gpr_R(rt), 0x0181FFFF, SCRATCH2);
			STR(SCRATCH1, CTXREG, (int)offsetof(MIPSState, fcr31));
			if (!wasImm)
			{
				UBFX(gpr_R(MIPS_REG_FPCOND), gpr_R(rt), 23, 1);
				arm_update_rounding(0xFFFFFFFF);
			}
			else
				arm_update_rounding(immVal);
			arm_apply_rounding(false);
		}
		else
			COMP_GENERIC(op);
		return;
	}
}

#endif
