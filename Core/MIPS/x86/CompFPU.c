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

#include "Common/LogC.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/JitSafeMem.h"
#include "Core/MIPS/x86/RegCache.h"
#include "Core/MIPS/x86/RegCacheFPU.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _FS MIPS_GET_FS(op)
#define _FT MIPS_GET_FT(op)
#define _FD MIPS_GET_FD(op)
#define _IMM16 (s16)(op & 0xFFFF)

/* Leaves it to the interpreter */
#define DISABLE \
	{ \
		COMP_GENERIC(op); \
		return; \
	}

static ALIGNED16_CONST(u32, reverseQNAN[4]) = { 0x803FFFFF, 0x803FFFFF, 0x803FFFFF, 0x803FFFFF };

static void CopyFPReg(X64Reg dst, OpArg src)
{
	if (op_is_reg(src))
		MOVAPS(dst, src);
	else
		MOVSS(dst, src);
}

static void CompFPTriArith(u32 op, x64_sse_t arith, bool orderMatters)
{
	int ft = _FT;
	int fs = _FS;
	int fd = _FD;

	fpr_lock(fd, fs, ft);

	if (fs == fd)
	{
		fpr_map(fd, true, true);
		arith(fpr_RX(fd), fpr_R(ft));
	}
	else if (ft == fd && !orderMatters)
	{
		fpr_map(fd, true, true);
		arith(fpr_RX(fd), fpr_R(fs));
	}
	else if (ft != fd)
	{
		/* fs can't be fd (handled above.) */
		fpr_map(fd, false, true);
		CopyFPReg(fpr_RX(fd), fpr_R(fs));
		arith(fpr_RX(fd), fpr_R(ft));
	}
	else
	{
		/* fd must be ft, and order must matter. */
		fpr_map(fd, true, true);
		CopyFPReg(XMM0, fpr_R(fs));
		arith(XMM0, fpr_R(ft));
		MOVAPS(fpr_RX(fd), R(XMM0));
	}
	fpr_release_all();
}

void x86_comp_FPU3op(void *jit, u32 op)
{
	switch (op & 0x3f)
	{
	case 0: CompFPTriArith(op, ADDSS, false); break; /* add: F(fd) = F(fs) + F(ft) */
	case 1: CompFPTriArith(op, SUBSS, true); break; /* sub: F(fd) = F(fs) - F(ft) */
	case 2: /* mul: F(fd) = F(fs) * F(ft) */
		/* XMM1 = !my_isnan(fs) && !my_isnan(ft) */
		MOVSS(XMM1, fpr_R(_FS));
		CMPORDSS(XMM1, fpr_R(_FT));
		CompFPTriArith(op, MULSS, false);

		/* fd must still be in a reg, save it in XMM0 for now. */
		MOVAPS(XMM0, fpr_R(_FD));
		/* fd = my_isnan(fd) && !my_isnan(fs) && !my_isnan(ft) */
		CMPUNORDSS(fpr_RX(_FD), fpr_R(_FD));
		ANDPS(fpr_RX(_FD), R(XMM1));
		/* At this point fd = FFFFFFFF if non-NAN inputs produced a NAN output.
		 * We'll AND it with the inverse QNAN bits to clear (00000000 means no change.) */
		if (RipAccessible(&reverseQNAN))
			ANDPS(fpr_RX(_FD), M(&reverseQNAN)); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&reverseQNAN));
			ANDPS(fpr_RX(_FD), MatR(TEMPREG));
		}
		/* ANDN is backwards, which is why we saved XMM0 to start.  Now put it back. */
		ANDNPS(fpr_RX(_FD), R(XMM0));
		break;
	case 3: CompFPTriArith(op, DIVSS, true); break; /* div: F(fd) = F(fs) / F(ft) */
	default:
		break;
	}
}

void x86_comp_FPULS(void *jit, u32 op)
{
	s32 offset;
	int ft, rs;

	if (x86_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only. */
		DISABLE;
	}

	offset = _IMM16;
	ft = _FT;
	rs = _RS;

	switch (op >> 26)
	{
	case 49: /* lwc1 */
	{
		safe_mem_t safe;
		OpArg src;

		gpr_lock(rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
		fpr_lock(ft, -1, -1);
		fpr_map(ft, false, true);

		safe_mem_init(&safe, rs, offset, 0xFFFFFFFF);
		if (safe_mem_read(&safe, &src, 4))
			MOVSS(fpr_RX(ft), src);
		if (safe_mem_slow_read(&safe, safe_mem.read_u32))
			MOVD_xmm(fpr_RX(ft), R(EAX));
		safe_mem_finish(&safe);

		gpr_unlock_all();
		fpr_release_all();
	}
	break;
	case 57: /* swc1 */
	{
		safe_mem_t safe;
		OpArg dest;

		gpr_lock(rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
		fpr_lock(ft, -1, -1);
		fpr_map(ft, true, false);

		safe_mem_init(&safe, rs, offset, 0xFFFFFFFF);
		if (safe_mem_write(&safe, &dest, 4))
			MOVSS_ST(dest, fpr_RX(ft));
		if (safe_mem_prepare_slow_write(&safe))
		{
			MOVSS_ST(MIPSSTATE_VAR(temp), fpr_RX(ft));
			safe_mem_slow_write(&safe, safe_mem.write_u32, MIPSSTATE_VAR(temp), 0);
		}
		safe_mem_finish(&safe);

		gpr_unlock_all();
		fpr_release_all();
	}
	break;

	default:
		break;
	}
}

static ALIGNED16_CONST(u64, ssSignBits2[2]) = { 0x8000000080000000ULL, 0x8000000080000000ULL };
static ALIGNED16_CONST(u64, ssNoSignMask[2]) = { 0x7FFFFFFF7FFFFFFFULL, 0x7FFFFFFF7FFFFFFFULL };

static void CompFPComp(int lhs, int rhs, u8 compare, bool allowNaN)
{
	gpr_map(MIPS_REG_FPCOND, false, true);

	/* This means that NaN also means true, e.g. !<> or !>, etc. */
	if (allowNaN)
	{
		CopyFPReg(XMM0, fpr_R(lhs));
		CopyFPReg(XMM1, fpr_R(lhs));
		CMPSS(XMM0, fpr_R(rhs), compare);
		CMPUNORDSS(XMM1, fpr_R(rhs));

		POR(XMM0, R(XMM1));
	}
	else
	{
		CopyFPReg(XMM0, fpr_R(lhs));
		CMPSS(XMM0, fpr_R(rhs), compare);
	}

	MOVD_xmm_ST(gpr_R(MIPS_REG_FPCOND), XMM0);
}

void x86_comp_FPUComp(void *jit, u32 op)
{
	int fs = _FS;
	int ft = _FT;

	switch (op & 0xf)
	{
	case 0: /* f */
	case 8: /* sf */
		gpr_set_imm(MIPS_REG_FPCOND, 0);
		break;

	case 1: /* un */
	case 9: /* ngle */
		CompFPComp(fs, ft, CMP_UNORD, false);
		break;

	case 2: /* eq */
	case 10: /* seq */
		CompFPComp(fs, ft, CMP_EQ, false);
		break;

	case 3: /* ueq */
	case 11: /* ngl */
		CompFPComp(fs, ft, CMP_EQ, true);
		break;

	case 4: /* olt */
	case 12: /* lt */
		CompFPComp(fs, ft, CMP_LT, false);
		break;

	case 5: /* ult */
	case 13: /* nge */
		CompFPComp(ft, fs, CMP_NLE, false);
		break;

	case 6: /* ole */
	case 14: /* le */
		CompFPComp(fs, ft, CMP_LE, false);
		break;

	case 7: /* ule */
	case 15: /* ngt */
		CompFPComp(ft, fs, CMP_NLT, false);
		break;

	default:
		DISABLE;
	}
}

static void CompRounding(int fd, int fs, x64_sse_t conv, int setMXCSR)
{
	FixupBranch skip;

	fpr_lock(fd, fs, -1);
	fpr_map(fd, fs == fd, true);

	/* Small optimization: 0 is our default mode anyway. */
	if (setMXCSR == 0 && !x86_js.hasSetRounding)
		setMXCSR = -1;
	if (setMXCSR != -1)
	{
		STMXCSR(MIPSSTATE_VAR(mxcsrTemp));
		MOV(32, R(TEMPREG), MIPSSTATE_VAR(mxcsrTemp));
		AND(32, R(TEMPREG), Imm32(~(3 << 13)));
		OR(32, R(TEMPREG), Imm32(setMXCSR << 13));
		MOV(32, MIPSSTATE_VAR(temp), R(TEMPREG));
		LDMXCSR(MIPSSTATE_VAR(temp));
	}

	conv(TEMPREG, fpr_R(fs));

	/* Did we get an indefinite integer value? */
	CMP(32, R(TEMPREG), Imm32(0x80000000));
	skip = J_CC(CC_NE, false);
	if (fd != fs)
		CopyFPReg(fpr_RX(fd), fpr_R(fs));
	XORPS(XMM1, R(XMM1));
	CMPSS(fpr_RX(fd), R(XMM1), CMP_LT);

	/* At this point, -inf = 0xffffffff, inf/nan = 0x00000000.
	 * We want -inf to be 0x80000000 inf/nan to be 0x7fffffff, so we flip those bits. */
	MOVD_xmm_ST(R(TEMPREG), fpr_RX(fd));
	XOR(32, R(TEMPREG), Imm32(0x7fffffff));

	SetJumpTarget(skip);
	MOVD_xmm(fpr_RX(fd), R(TEMPREG));

	if (setMXCSR != -1)
		LDMXCSR(MIPSSTATE_VAR(mxcsrTemp));
}

void x86_comp_FPU2op(void *jit, u32 op)
{
	int fs = _FS;
	int fd = _FD;

	switch (op & 0x3f)
	{
	case 5: /* abs: F(fd) = fabsf(F(fs)) */
		fpr_lock(fd, fs, -1);
		fpr_map(fd, fd == fs, true);
		MOV(PTRBITS, R(TEMPREG), ImmPtr(&ssNoSignMask[0]));
		if (fd != fs && fpr_is_mapped(fs))
		{
			MOVAPS(fpr_RX(fd), MatR(TEMPREG));
			ANDPS(fpr_RX(fd), fpr_R(fs));
		}
		else
		{
			if (fd != fs)
				MOVSS(fpr_RX(fd), fpr_R(fs));
			ANDPS(fpr_RX(fd), MatR(TEMPREG));
		}
		break;

	case 6: /* mov: F(fd) = F(fs) */
		if (fd != fs)
		{
			fpr_lock(fd, fs, -1);
			fpr_map(fd, fd == fs, true);
			CopyFPReg(fpr_RX(fd), fpr_R(fs));
		}
		break;

	case 7: /* neg: F(fd) = -F(fs) */
		fpr_lock(fd, fs, -1);
		fpr_map(fd, fd == fs, true);
		MOV(PTRBITS, R(TEMPREG), ImmPtr(&ssSignBits2[0]));
		if (fd != fs && fpr_is_mapped(fs))
		{
			MOVAPS(fpr_RX(fd), MatR(TEMPREG));
			XORPS(fpr_RX(fd), fpr_R(fs));
		}
		else
		{
			if (fd != fs)
				MOVSS(fpr_RX(fd), fpr_R(fs));
			XORPS(fpr_RX(fd), MatR(TEMPREG));
		}
		break;

	case 4: /* sqrt: F(fd) = sqrtf(F(fs)) */
		fpr_lock(fd, fs, -1);
		fpr_map(fd, fd == fs, true);
		/* x86 gives a negative NaN for a negative input, the PSP a positive one: clear the sign
		 * where the input was negative. -0 and NaN inputs come through as they are. */
		XORPS(XMM1, R(XMM1));
		CopyFPReg(XMM0, fpr_R(fs));
		CMPSS(XMM0, R(XMM1), CMP_LT);
		if (RipAccessible(&ssSignBits2[0]))
			ANDPS(XMM0, M(&ssSignBits2[0])); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&ssSignBits2[0]));
			ANDPS(XMM0, MatR(TEMPREG));
		}
		SQRTSS(fpr_RX(fd), fpr_R(fs));
		XORPS(fpr_RX(fd), R(XMM0));
		break;

	case 13: /* trunc.w.s: FsI(fd) = F(fs)>=0 ? (int)floorf(F(fs)) : (int)ceilf(F(fs)) */
		CompRounding(fd, fs, CVTTSS2SI, -1);
		break;

	case 32: /* cvt.s.w: F(fd) = (float)FsI(fs) */
		fpr_lock(fd, fs, -1);
		fpr_map(fd, fs == fd, true);
		if (fpr_is_mapped(fs))
			CVTDQ2PS(fpr_RX(fd), fpr_R(fs));
		else
		{
			/* If fs was fd, we'd be in the case above since we mapped fd. */
			MOVSS(fpr_RX(fd), fpr_R(fs));
			CVTDQ2PS(fpr_RX(fd), fpr_R(fd));
		}
		break;

	case 36: /* cvt.w.s: FsI(fd) = (int) F(fs) */
		/* Uses the current rounding mode. */
		CompRounding(fd, fs, CVTSS2SI, -1);
		break;

	case 12: /* round.w.s: FsI(fd) = (int)floorf(F(fs)+0.5f) */
		CompRounding(fd, fs, CVTSS2SI, 0);
		break;
	case 14: /* ceil.w.s: FsI(fd) = (int)ceilf (F(fs)) */
		CompRounding(fd, fs, CVTSS2SI, 2);
		break;
	case 15: /* floor.w.s: FsI(fd) = (int)floorf(F(fs)) */
		CompRounding(fd, fs, CVTSS2SI, 1);
		break;
	default:
		DISABLE;
	}
	fpr_release_all();
}

void x86_comp_mxc1(void *jit, u32 op)
{
	int fs = _FS;
	int rt = _RT;

	switch ((op >> 21) & 0x1f)
	{
	case 0: /* mfc1: R(rt) = FI(fs) */
		if (rt == MIPS_REG_ZERO)
			return;
		gpr_map(rt, false, true);
		/* If fs is not mapped, most likely it's being abandoned.
		 * Just load from memory in that case. */
		if (op_is_reg(fpr_R(fs)))
			MOVD_xmm_ST(gpr_R(rt), fpr_RX(fs));
		else
			MOV(32, gpr_R(rt), fpr_R(fs));
		break;

	case 2: /* cfc1: R(rt) = currentMIPS->ReadFCR(fs) */
		if (rt == MIPS_REG_ZERO)
			return;
		if (fs == 31)
		{
			bool wasImm = gpr_is_imm(MIPS_REG_FPCOND);

			if (!wasImm)
			{
				gpr_lock(rt, MIPS_REG_FPCOND, MIPS_REG_INVALID);
				gpr_map(MIPS_REG_FPCOND, true, false);
			}
			gpr_map(rt, false, true);
			MOV(32, gpr_R(rt), MIPSSTATE_VAR(fcr31));
			if (wasImm)
			{
				if (gpr_get_imm(MIPS_REG_FPCOND) & 1)
					OR(32, gpr_R(rt), Imm32(1 << 23));
				else
					AND(32, gpr_R(rt), Imm32(~(1 << 23)));
			}
			else
			{
				AND(32, gpr_R(rt), Imm32(~(1 << 23)));
				MOV(32, R(TEMPREG), gpr_R(MIPS_REG_FPCOND));
				AND(32, R(TEMPREG), Imm32(1));
				SHL(32, R(TEMPREG), Imm8(23));
				OR(32, gpr_R(rt), R(TEMPREG));
			}
			gpr_unlock_all();
		}
		else if (fs == 0)
			gpr_set_imm(rt, MIPS_FCR0_VALUE);
		else
			COMP_GENERIC(op);
		return;

	case 4: /* mtc1: FI(fs) = R(rt) */
		fpr_map(fs, false, true);
		if (gpr_is_imm(rt) && gpr_get_imm(rt) == 0)
			XORPS(fpr_RX(fs), fpr_R(fs));
		else
		{
			gpr_kill_imm(rt, true, false);
			MOVD_xmm(fpr_RX(fs), gpr_R(rt));
		}
		return;

	case 6: /* ctc1: currentMIPS->WriteFCR(fs, R(rt)) */
		if (fs == 31)
		{
			/* Must clear before setting, since x86_apply_rounding(false) assumes it was cleared. */
			x86_restore_rounding(false);
			if (gpr_is_imm(rt))
			{
				gpr_set_imm(MIPS_REG_FPCOND, (gpr_get_imm(rt) >> 23) & 1);
				MOV(32, MIPSSTATE_VAR(fcr31), Imm32(gpr_get_imm(rt) & 0x0181FFFF));
				if ((gpr_get_imm(rt) & 0x1000003) == 0)
				{
					/* Default nearest / no-flush mode, just leave it cleared. */
				}
				else
				{
					x86_update_rounding(gpr_get_imm(rt));
					x86_apply_rounding(false);
				}
			}
			else
			{
				gpr_lock(rt, MIPS_REG_FPCOND, MIPS_REG_INVALID);
				gpr_map(rt, true, false);
				gpr_map(MIPS_REG_FPCOND, false, true);
				MOV(32, gpr_R(MIPS_REG_FPCOND), gpr_R(rt));
				SHR(32, gpr_R(MIPS_REG_FPCOND), Imm8(23));
				AND(32, gpr_R(MIPS_REG_FPCOND), Imm32(1));
				MOV(32, MIPSSTATE_VAR(fcr31), gpr_R(rt));
				AND(32, MIPSSTATE_VAR(fcr31), Imm32(0x0181FFFF));
				gpr_unlock_all();
				x86_update_rounding(0xFFFFFFFF);
				x86_apply_rounding(false);
			}
		}
		else
			COMP_GENERIC(op);
		return;
	}
}

#endif
