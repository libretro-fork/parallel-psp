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

#include <string.h>
#include <xmmintrin.h>
#include "Common/ABI.h"
#include "Common/CPUDetect.h"
#include "Common/LogC.h"
#include "Common/Math/float_util.h"
#include "Common/Thunk.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/JitSafeMem.h"
#include "Core/MIPS/x86/RegCache.h"
#include "Core/MIPS/x86/RegCacheFPU.h"
#include "Core/MemMapC.h"

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)

/* Leaves it to the interpreter */
#define DISABLE \
	{ \
		fpr_release_all(); \
		COMP_GENERIC(op); \
		return; \
	}

static const float one = 1.0f;
static const float minus_one = -1.0f;

static ALIGNED16_CONST(u32, noSignMask[4]) = { 0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF, 0x7FFFFFFF };
static ALIGNED16_CONST(u32, signBitAll[4]) = { 0x80000000, 0x80000000, 0x80000000, 0x80000000 };
static ALIGNED16_CONST(u32, signBitLower[4]) = { 0x80000000, 0, 0, 0 };
static ALIGNED16_CONST(float, oneOneOneOne[4]) = { 1.0f, 1.0f, 1.0f, 1.0f };
static ALIGNED16_CONST(u32, fourinfnan[4]) = { 0x7F800000, 0x7F800000, 0x7F800000, 0x7F800000 };
static ALIGNED16_CONST(float, identityMatrix[4][4]) = { { 1.0f, 0, 0, 0 }, { 0, 1.0f, 0, 0 }, { 0, 0, 1.0f, 0 }, { 0, 0, 0, 1.0f } };

void x86_comp_VPFX(void *jit, u32 op)
{
	int data = op & 0xFFFFF;
	int regnum = (op >> 24) & 3;

	switch (regnum)
	{
	case 0: /* S */
		x86_js.prefixS = data;
		x86_js.prefixSFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	case 1: /* T */
		x86_js.prefixT = data;
		x86_js.prefixTFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	case 2: /* D */
		x86_js.prefixD = data & 0x00000FFF;
		x86_js.prefixDFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	}
}

static void ApplyPrefixST(u8 *vregs, u32 prefix, VectorSize sz)
{
	int n, i;
	u8 origV[4];
	static const float constantArray[8] = { 0.f, 1.f, 2.f, 0.5f, 3.f, 1.f / 3.f, 0.25f, 1.f / 6.f };

	if (prefix == 0xE4)
		return;

	n = GetNumVectorElements(sz);

	for (i = 0; i < n; i++)
		origV[i] = vregs[i];

	for (i = 0; i < n; i++)
	{
		int regnum = (prefix >> (i * 2)) & 3;
		int abs = (prefix >> (8 + i)) & 1;
		int negate = (prefix >> (16 + i)) & 1;
		int constants = (prefix >> (12 + i)) & 1;

		/* Unchanged, hurray. */
		if (!constants && regnum == i && !abs && !negate)
			continue;

		/* This puts the value into a temp reg, so we won't write the modified value back. */
		vregs[i] = fpr_temp_v();
		fpr_map_v(vregs[i], MAP_NOINIT | MAP_DIRTY);

		if (!constants)
		{
			/* Prefix may say "z, z, z, z" but if this is a pair, we force to x.
			 * TODO: But some ops seem to use const 0 instead? */
			if (regnum >= n)
			{
				ERROR_LOG(LOG_CPU, "Invalid VFPU swizzle: %08x / %d", prefix, sz);
				regnum = 0;
			}
			fpr_simple_v(origV[regnum], 0);
			MOVSS(fpr_VX(vregs[i]), fpr_V(origV[regnum]));
			if (abs)
			{
				if (RipAccessible(&noSignMask))
					ANDPS(fpr_VX(vregs[i]), M(&noSignMask)); /* rip accessible */
				else
				{
					MOV(PTRBITS, R(TEMPREG), ImmPtr(&noSignMask));
					ANDPS(fpr_VX(vregs[i]), MatR(TEMPREG));
				}
			}
		}
		else
		{
			if (RipAccessible(constantArray))
				MOVSS(fpr_VX(vregs[i]), M(&constantArray[regnum + (abs << 2)])); /* rip accessible */
			else
			{
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&constantArray[regnum + (abs << 2)]));
				MOVSS(fpr_VX(vregs[i]), MatR(TEMPREG));
			}
		}

		if (negate)
		{
			if (RipAccessible(&signBitLower))
				XORPS(fpr_VX(vregs[i]), M(&signBitLower)); /* rip accessible */
			else
			{
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&signBitLower));
				XORPS(fpr_VX(vregs[i]), MatR(TEMPREG));
			}
		}
		/* TODO: This probably means it will swap out soon, inefficiently... */
		fpr_release_v(vregs[i]);
	}
}

static void GetVectorRegsPrefixS(u8 *regs, VectorSize sz, int vectorReg)
{
	GetVectorRegs(regs, sz, vectorReg);
	ApplyPrefixST(regs, x86_js.prefixS, sz);
}

static void GetVectorRegsPrefixT(u8 *regs, VectorSize sz, int vectorReg)
{
	GetVectorRegs(regs, sz, vectorReg);
	ApplyPrefixST(regs, x86_js.prefixT, sz);
}

static void GetVectorRegsPrefixD(u8 *regs, VectorSize sz, int vectorReg)
{
	int n, i;

	GetVectorRegs(regs, sz, vectorReg);
	if (x86_js.prefixD == 0)
		return;

	n = GetNumVectorElements(sz);
	for (i = 0; i < n; i++)
	{
		/* Hopefully this is rare, we'll just write it into a reg we drop. */
		if (js_masks_lane(&x86_js, i))
			regs[i] = fpr_temp_v();
	}
}

static void ApplyPrefixD(const u8 *vregs, VectorSize sz)
{
	int n, i;

	if (!x86_js.prefixD)
		return;

	n = GetNumVectorElements(sz);
	for (i = 0; i < n; i++)
	{
		int sat;

		if (js_masks_lane(&x86_js, i))
			continue;

		sat = (x86_js.prefixD >> (i * 2)) & 3;
		if (sat == 1)
		{
			fpr_map_v(vregs[i], MAP_DIRTY);

			/* Zero out XMM0 if it was <= +0.0f (but skip NAN.) */
			MOVSS_ST(R(XMM0), fpr_VX(vregs[i]));
			XORPS(XMM1, R(XMM1));
			CMPLESS(XMM0, R(XMM1));
			ANDNPS(XMM0, fpr_V(vregs[i]));

			/* Retain a NAN in XMM0 (must be second operand.) */
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&one));
			MOVSS(fpr_VX(vregs[i]), MatR(TEMPREG));
			MINSS(fpr_VX(vregs[i]), R(XMM0));
		}
		else if (sat == 3)
		{
			fpr_map_v(vregs[i], MAP_DIRTY);

			/* Check for < -1.0f, but careful of NANs. */
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&minus_one));
			MOVSS(XMM1, MatR(TEMPREG));
			MOVSS_ST(R(XMM0), fpr_VX(vregs[i]));
			CMPLESS(XMM0, R(XMM1));
			/* If it was NOT less, the three ops below do nothing.
			 * Otherwise, they replace the value with -1.0f. */
			ANDPS(XMM1, R(XMM0));
			ANDNPS(XMM0, fpr_V(vregs[i]));
			ORPS(XMM0, R(XMM1));

			/* Retain a NAN in XMM0 (must be second operand.) */
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&one));
			MOVSS(fpr_VX(vregs[i]), MatR(TEMPREG));
			MINSS(fpr_VX(vregs[i]), R(XMM0));
		}
	}
}

/* Vector regs can overlap in all sorts of swizzled ways.
 * This does allow a single overlap in sregs[i].
 * True if the prefix only touches lanes the op has. A position past the size may only be the
 * identity, and a position within it may not name a lane past it (which zeroes the result lane
 * on hardware, see cpu/vfpu/prefix_ctrl - the interpreter handles that). */
static bool IsPrefixWithinSize(u32 prefix, VectorSize sz)
{
	int n = GetNumVectorElements(sz);
	int i;

	for (i = 0; i < 4; i++)
	{
		int regnum = (prefix >> (i * 2)) & 3;
		int abs = (prefix >> (8 + i)) & 1;
		int negate = (prefix >> (16 + i)) & 1;
		int constants = (prefix >> (12 + i)) & 1;

		if (constants)
			continue;
		if (i >= n)
		{
			if (abs || negate || regnum != i)
				return false;
		}
		else if (regnum >= n)
			return false;
	}
	return true;
}

static bool IsOverlapSafeAllowS(int dreg, int di, int sn, const u8 sregs[], int tn, const u8 tregs[])
{
	int i;

	for (i = 0; i < sn; ++i)
	{
		if (sregs[i] == dreg && i != di)
			return false;
	}
	for (i = 0; i < tn; ++i)
	{
		if (tregs[i] == dreg)
			return false;
	}

	/* Hurray, no overlap, we can write directly. */
	return true;
}

static bool IsOverlapSafe(int dreg, int di, int sn, const u8 sregs[], int tn, const u8 tregs[])
{
	return IsOverlapSafeAllowS(dreg, di, sn, sregs, tn, tregs) && sregs[di] != dreg;
}

void x86_comp_SV(void *jit, u32 op)
{
	s32 imm;
	int vt, rs;

	if (x86_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only. */
		DISABLE;
	}

	imm = (signed short)(op & 0xFFFC);
	vt = ((op >> 16) & 0x1f) | ((op & 3) << 5);
	rs = _RS;

	switch (op >> 26)
	{
	case 50: /* lv.s */
	{
		safe_mem_t safe;
		OpArg src;

		gpr_lock(rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
		fpr_map_v(vt, MAP_DIRTY | MAP_NOINIT);

		safe_mem_init(&safe, rs, imm, 0xFFFFFFFF);
		if (safe_mem_read(&safe, &src, 4))
			MOVSS(fpr_VX(vt), safe_mem_next(&safe, 0));
		if (safe_mem_slow_read(&safe, safe_mem.read_u32))
			MOVD_xmm(fpr_VX(vt), R(EAX));
		safe_mem_finish(&safe);

		gpr_unlock_all();
		fpr_release_all();
	}
	break;

	case 58: /* sv.s */
	{
		safe_mem_t safe;
		OpArg dest;

		gpr_lock(rs, MIPS_REG_INVALID, MIPS_REG_INVALID);

		fpr_map_v(vt, 0);

		safe_mem_init(&safe, rs, imm, 0xFFFFFFFF);
		if (safe_mem_write(&safe, &dest, 4))
			MOVSS_ST(safe_mem_next(&safe, 0), fpr_VX(vt));
		if (safe_mem_prepare_slow_write(&safe))
		{
			MOVSS_ST(MIPSSTATE_VAR(temp), fpr_VX(vt));
			safe_mem_slow_write(&safe, safe_mem.write_u32, MIPSSTATE_VAR(temp), 0);
		}
		safe_mem_finish(&safe);

		fpr_release_all();
		gpr_unlock_all();
	}
	break;

	default:
		DISABLE;
	}
}

void x86_comp_SVQ(void *jit, u32 op)
{
	int imm, vt, rs;

	if (x86_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only. */
		DISABLE;
	}

	imm = (signed short)(op & 0xFFFC);
	vt = (((op >> 16) & 0x1f)) | ((op & 1) << 5);
	rs = _RS;

	switch (op >> 26)
	{
	case 53: /* lvl.q/lvr.q */
	{
		DISABLE;
	}
	break;

	case 54: /* lv.q */
	{
		u8 vregs[4];
		safe_mem_t safe;
		OpArg src;

		gpr_lock(rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
		/* This must be in a reg or an immediate.
			 * Otherwise, it'll get put in EAX and we'll clobber that during NextSlowRead(). */
		if (!gpr_is_imm(rs))
			gpr_map(rs, true, false);

		GetVectorRegs(vregs, V_Quad, vt);

		if (fpr_try_map_vs(vregs, V_Quad, MAP_NOINIT | MAP_DIRTY))
		{
			safe_mem_t safe;
			OpArg src;

			safe_mem_init(&safe, rs, imm, 0xFFFFFFFF);
			if (safe_mem_read(&safe, &src, 16))
			{
				/* Should be safe, since lv.q must be aligned, but let's try to avoid crashing in safe mode. */
				if (g_Config.bFastMemory)
					MOVAPS(fpr_VSX(vregs), safe_mem_next(&safe, 0));
				else
					MOVUPS(fpr_VSX(vregs), safe_mem_next(&safe, 0));
			}
			if (safe_mem_slow_read(&safe, safe_mem.read_u32))
			{
				int i;

				for (i = 0; i < 4; i++)
				{
					safe_mem_next_slow_read(&safe, safe_mem.read_u32, i * 4);
					/* We use XMM0 as a temporary since MOVSS and MOVD would clear the higher bits. */
					MOVD_xmm(XMM0, R(EAX));
					MOVSS(fpr_VSX(vregs), R(XMM0));
					/* Rotate things so we can read in the next higher float.
						 * By the end (4 rotates), they'll all be back into place. */
					SHUFPS(fpr_VSX(vregs), fpr_VS(vregs), _MM_SHUFFLE(0, 3, 2, 1));
				}
			}
			safe_mem_finish(&safe);
			gpr_unlock_all();
			fpr_release_all();
			return;
		}

		fpr_map_v_regs(vregs, V_Quad, MAP_DIRTY | MAP_NOINIT);

		safe_mem_init(&safe, rs, imm, 0xFFFFFFFF);
		if (safe_mem_read(&safe, &src, 16))
		{
			int i;

			/* Just copy 4 words the easiest way while not wasting registers. */
			for (i = 0; i < 4; i++)
				MOVSS(fpr_VX(vregs[i]), safe_mem_next(&safe, i * 4));
		}
		if (safe_mem_slow_read(&safe, safe_mem.read_u32))
		{
			int i;

			for (i = 0; i < 4; i++)
			{
				safe_mem_next_slow_read(&safe, safe_mem.read_u32, i * 4);
				MOVD_xmm(fpr_VX(vregs[i]), R(EAX));
			}
		}
		safe_mem_finish(&safe);

		gpr_unlock_all();
		fpr_release_all();
	}
	break;

	case 62: /* sv.q */
	{
		u8 vregs[4];
		safe_mem_t safe;
		OpArg dest;

		gpr_lock(rs, MIPS_REG_INVALID, MIPS_REG_INVALID);
		/* This must be in a reg or an immediate.
			 * Otherwise, it'll get put in EAX and we'll clobber that during NextSlowRead(). */
		if (!gpr_is_imm(rs))
			gpr_map(rs, true, false);

		GetVectorRegs(vregs, V_Quad, vt);

		if (fpr_try_map_vs(vregs, V_Quad, 0))
		{
			safe_mem_t safe;
			OpArg dest;

			safe_mem_init(&safe, rs, imm, 0xFFFFFFFF);
			if (safe_mem_write(&safe, &dest, 16))
			{
				/* Should be safe, since sv.q must be aligned, but let's try to avoid crashing in safe mode. */
				if (g_Config.bFastMemory)
					MOVAPS_ST(safe_mem_next(&safe, 0), fpr_VSX(vregs));
				else
					MOVUPS_ST(safe_mem_next(&safe, 0), fpr_VSX(vregs));
			}
			if (safe_mem_prepare_slow_write(&safe))
			{
				int i;

				MOVAPS(XMM0, fpr_VS(vregs));
				for (i = 0; i < 4; i++)
				{
					MOVSS_ST(MIPSSTATE_VAR(temp), XMM0);
					SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(3, 3, 2, 1));
					safe_mem_slow_write(&safe, safe_mem.write_u32, MIPSSTATE_VAR(temp), i * 4);
				}
			}
			safe_mem_finish(&safe);
			gpr_unlock_all();
			fpr_release_all();
			return;
		}

		/* Even if we don't use real SIMD there's still 8 or 16 scalar float registers. */
		fpr_map_v_regs(vregs, V_Quad, 0);

		safe_mem_init(&safe, rs, imm, 0xFFFFFFFF);
		if (safe_mem_write(&safe, &dest, 16))
		{
			int i;

			for (i = 0; i < 4; i++)
				MOVSS_ST(safe_mem_next(&safe, i * 4), fpr_VX(vregs[i]));
		}
		if (safe_mem_prepare_slow_write(&safe))
		{
			int i;

			for (i = 0; i < 4; i++)
			{
				MOVSS_ST(MIPSSTATE_VAR(temp), fpr_VX(vregs[i]));
				safe_mem_slow_write(&safe, safe_mem.write_u32, MIPSSTATE_VAR(temp), i * 4);
			}
		}
		safe_mem_finish(&safe);

		gpr_unlock_all();
		fpr_release_all();
	}
	break;

	default:
		DISABLE;
		break;
	}
}

void x86_comp_VVectorInit(void *jit, u32 op)
{
	VectorSize sz;
	int type, n, i;
	u8 dregs[4];

	/* vzero/vone are vmov with a constant forced into the S prefix, so a pending one changes them. */
	if (js_has_unknown_prefix(&x86_js) || js_has_s_prefix(&x86_js))
		DISABLE;

	sz = GetVecSize(op);
	type = (op >> 16) & 0xF;
	GetVectorRegsPrefixD(dregs, sz, _VD);

	if (fpr_try_map_vs(dregs, sz, MAP_NOINIT | MAP_DIRTY))
	{
		if (type == 6)
			XORPS(fpr_VSX(dregs), fpr_VS(dregs));
		else if (type == 7)
		{
			if (RipAccessible(&oneOneOneOne))
				MOVAPS(fpr_VSX(dregs), M(&oneOneOneOne)); /* rip accessible */
			else
			{
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&oneOneOneOne));
				MOVAPS(fpr_VSX(dregs), MatR(TEMPREG));
			}
		}
		else
			DISABLE;
		ApplyPrefixD(dregs, sz);
		fpr_release_all();
		return;
	}

	switch (type)
	{
	case 6: /* vzero: v=zeros */
		XORPS(XMM0, R(XMM0));
		break;
	case 7: /* vone: v=ones */
		if (RipAccessible(&one))
			MOVSS(XMM0, M(&one)); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&one));
			MOVSS(XMM0, MatR(TEMPREG));
		}
		break;
	default:
		DISABLE;
		break;
	}

	n = GetNumVectorElements(sz);
	fpr_map_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);
	for (i = 0; i < n; ++i)
		MOVSS(fpr_VX(dregs[i]), R(XMM0));
	ApplyPrefixD(dregs, sz);

	fpr_release_all();
}

void x86_comp_VIdt(void *jit, u32 op)
{
	int vd, n;
	VectorSize sz;
	u8 dregs[4];

	/* Like vone, a pending S prefix changes the result. */
	if (js_has_unknown_prefix(&x86_js) || js_has_s_prefix(&x86_js))
		DISABLE;

	vd = _VD;
	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixD(dregs, sz, _VD);
	if (fpr_try_map_vs(dregs, sz, MAP_NOINIT | MAP_DIRTY))
	{
		int row = vd & (n - 1);

		if (RipAccessible(identityMatrix))
			MOVAPS(fpr_VSX(dregs), M(identityMatrix[row])); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&identityMatrix[row]));
			MOVAPS(fpr_VSX(dregs), MatR(TEMPREG));
		}
		ApplyPrefixD(dregs, sz);
		fpr_release_all();
		return;
	}

	XORPS(XMM0, R(XMM0));
	if (RipAccessible(&one))
		MOVSS(XMM1, M(&one)); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(TEMPREG), ImmPtr(&one));
		MOVSS(XMM1, MatR(TEMPREG));
	}
	fpr_map_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);
	switch (sz)
	{
	case V_Pair:
		MOVSS(fpr_VX(dregs[0]), R((vd & 1) == 0 ? XMM1 : XMM0));
		MOVSS(fpr_VX(dregs[1]), R((vd & 1) == 1 ? XMM1 : XMM0));
		break;
	case V_Quad:
		MOVSS(fpr_VX(dregs[0]), R((vd & 3) == 0 ? XMM1 : XMM0));
		MOVSS(fpr_VX(dregs[1]), R((vd & 3) == 1 ? XMM1 : XMM0));
		MOVSS(fpr_VX(dregs[2]), R((vd & 3) == 2 ? XMM1 : XMM0));
		MOVSS(fpr_VX(dregs[3]), R((vd & 3) == 3 ? XMM1 : XMM0));
		break;
	default:
		break;
	}
	ApplyPrefixD(dregs, sz);
	fpr_release_all();
}

void x86_comp_VDot(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[1];
	X64Reg tempxreg;

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(x86_js.prefixT, GetVecSize(op)))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	/* Constants of both past the size are multiplied too. */
	if (((x86_js.prefixS & x86_js.prefixT) >> 12) >> n & 15)
		DISABLE;

	/* TODO: Force read one of them into regs? probably not. */
	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, V_Single, _VD);

	/* With SSE2, these won't really give any performance benefit on their own, but may reduce
	 * conversion costs from/to SIMD form. However, the SSE4.1 DPPS may be worth it.
	 * Benchmarking will have to decide whether to enable this on < SSE4.1. Also a HADDPS version
	 * for SSE3 could be written. */
	if (fpr_try_map_dirty_in_in_vs(dregs, V_Single, sregs, sz, tregs, sz))
	{
		switch (sz)
		{
		case V_Pair:
			if (cpu_info.bSSE4_1)
			{
				if (fpr_VSX(dregs) != fpr_VSX(sregs) && fpr_VSX(dregs) != fpr_VSX(tregs))
				{
					MOVAPS(fpr_VSX(dregs), fpr_VS(sregs));
					DPPS(fpr_VSX(dregs), fpr_VS(tregs), 0x31);
				}
				else
				{
					MOVAPS(XMM0, fpr_VS(sregs));
					DPPS(XMM0, fpr_VS(tregs), 0x31);
					MOVAPS(fpr_VSX(dregs), R(XMM0));
				}
			}
			else
			{
				MOVAPS(XMM0, fpr_VS(sregs));
				MULPS(XMM0, fpr_VS(tregs));
				MOVAPS_ST(R(XMM1), XMM0);
				SHUFPS(XMM1, R(XMM0), _MM_SHUFFLE(1, 1, 1, 1));
				ADDPS(XMM1, R(XMM0));
				MOVAPS_ST(fpr_VS(dregs), XMM1);
			}
			break;
		case V_Triple:
			if (cpu_info.bSSE4_1)
			{
				if (fpr_VSX(dregs) != fpr_VSX(sregs) && fpr_VSX(dregs) != fpr_VSX(tregs))
				{
					MOVAPS(fpr_VSX(dregs), fpr_VS(sregs));
					DPPS(fpr_VSX(dregs), fpr_VS(tregs), 0x71);
				}
				else
				{
					MOVAPS(XMM0, fpr_VS(sregs));
					DPPS(XMM0, fpr_VS(tregs), 0x71);
					MOVAPS(fpr_VSX(dregs), R(XMM0));
				}
			}
			else
			{
				MOVAPS(XMM0, fpr_VS(sregs));
				MULPS(XMM0, fpr_VS(tregs));
				MOVAPS_ST(R(XMM1), XMM0);
				SHUFPS(XMM1, R(XMM0), _MM_SHUFFLE(3, 2, 1, 1));
				ADDSS(XMM1, R(XMM0));
				SHUFPS(XMM0, R(XMM1), _MM_SHUFFLE(3, 2, 2, 2));
				ADDSS(XMM1, R(XMM0));
				MOVAPS_ST(fpr_VS(dregs), XMM1);
			}
			break;
		case V_Quad:
			if (cpu_info.bSSE4_1)
			{
				if (fpr_VSX(dregs) != fpr_VSX(sregs) && fpr_VSX(dregs) != fpr_VSX(tregs))
				{
					MOVAPS(fpr_VSX(dregs), fpr_VS(sregs));
					DPPS(fpr_VSX(dregs), fpr_VS(tregs), 0xF1);
				}
				else
				{
					MOVAPS(XMM0, fpr_VS(sregs));
					DPPS(XMM0, fpr_VS(tregs), 0xF1);
					MOVAPS(fpr_VSX(dregs), R(XMM0));
				}
			} /* else if (cpu_info.bSSE3) {   // This is slower than the SSE2 solution on my Ivy!
				MOVAPS(XMM0, fpr_VS(sregs));
				MOVAPS(XMM1, fpr_VS(tregs));
				HADDPS(XMM0, R(XMM1));
				HADDPS(XMM0, R(XMM0));
				MOVAPS(fpr_VSX(dregs), R(XMM0));
			} */
			else
			{
				MOVAPS(XMM0, fpr_VS(sregs));
				MOVAPS(XMM1, fpr_VS(tregs));
				MULPS(XMM0, R(XMM1));
				MOVAPS(XMM1, R(XMM0));
				SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(2, 3, 0, 1));
				ADDPS(XMM0, R(XMM1));
				MOVAPS(XMM1, R(XMM0));
				SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(0, 1, 2, 3));
				ADDSS(XMM0, R(XMM1));
				MOVAPS(fpr_VSX(dregs), R(XMM0));
			}
			break;
		default:
			DISABLE;
		}
		ApplyPrefixD(dregs, V_Single);
		fpr_release_all();
		return;
	}

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(tregs, sz, 0);
	fpr_simple_v_regs(dregs, V_Single, MAP_DIRTY | MAP_NOINIT);

	tempxreg = XMM0;
	if (IsOverlapSafe(dregs[0], 0, n, sregs, n, tregs))
	{
		fpr_map_v_regs(dregs, V_Single, MAP_DIRTY | MAP_NOINIT);
		tempxreg = fpr_VX(dregs[0]);
	}

	/* Need to start with +0.0f so it doesn't result in -0.0f. */
	MOVSS(tempxreg, fpr_V(sregs[0]));
	MULSS(tempxreg, fpr_V(tregs[0]));
	for (i = 1; i < n; i++)
	{
		/* sum += s[i]*t[i]; */
		MOVSS(XMM1, fpr_V(sregs[i]));
		MULSS(XMM1, fpr_V(tregs[i]));
		ADDSS(tempxreg, R(XMM1));
	}

	if (!op_is_this_reg(fpr_V(dregs[0]), tempxreg))
	{
		fpr_map_v_regs(dregs, V_Single, MAP_DIRTY | MAP_NOINIT);
		MOVSS_ST(fpr_V(dregs[0]), tempxreg);
	}

	ApplyPrefixD(dregs, V_Single);

	fpr_release_all();
}

void x86_comp_VHdp(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[1];
	X64Reg tempxreg;

	if (js_has_unknown_prefix(&x86_js) || js_has_s_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixT, GetVecSize(op)))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, V_Single, _VD);

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(tregs, sz, 0);
	fpr_simple_v_regs(dregs, V_Single, MAP_DIRTY | MAP_NOINIT);

	tempxreg = XMM0;
	if (IsOverlapSafe(dregs[0], 0, n, sregs, n, tregs))
	{
		fpr_map_v_regs(dregs, V_Single, MAP_DIRTY | MAP_NOINIT);
		tempxreg = fpr_VX(dregs[0]);
	}

	/* Need to start with +0.0f so it doesn't result in -0.0f. */
	MOVSS(tempxreg, fpr_V(sregs[0]));
	MULSS(tempxreg, fpr_V(tregs[0]));
	for (i = 1; i < n; i++)
	{
		/* sum += (i == n-1) ? t[i] : s[i]*t[i]; */
		if (i == n - 1)
			ADDSS(tempxreg, fpr_V(tregs[i]));
		else
		{
			MOVSS(XMM1, fpr_V(sregs[i]));
			MULSS(XMM1, fpr_V(tregs[i]));
			ADDSS(tempxreg, R(XMM1));
		}
	}

	if (!op_is_this_reg(fpr_V(dregs[0]), tempxreg))
	{
		fpr_map_v_regs(dregs, V_Single, MAP_DIRTY | MAP_NOINIT);
		MOVSS_ST(fpr_V(dregs[0]), tempxreg);
	}

	ApplyPrefixD(dregs, V_Single);

	fpr_release_all();
}

void x86_comp_VCrossQuat(void *jit, u32 op)
{
	VectorSize sz;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[4];

	/* The prefixes apply in their own way to these (the IR frontend says "weird prefixes"). */
	if (!js_has_no_prefix(&x86_js))
		DISABLE;

	sz = GetVecSize(op);

	GetVectorRegs(sregs, sz, _VS);
	GetVectorRegs(tregs, sz, _VT);
	GetVectorRegs(dregs, sz, _VD);

	if (sz == V_Triple)
	{
		/* Cross product vcrsp.t */
		if (fpr_try_map_dirty_in_in_vs(dregs, sz, sregs, sz, tregs, sz))
		{
			MOVAPS(XMM0, fpr_VS(tregs));
			MOVAPS(XMM1, fpr_VS(sregs));
			SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(3, 0, 2, 1));
			SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(3, 0, 2, 1));
			MULPS(XMM0, fpr_VS(sregs));
			MULPS(XMM1, fpr_VS(tregs));
			SUBPS(XMM0, R(XMM1));
			SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(3, 0, 2, 1));
			MOVAPS_ST(fpr_VS(dregs), XMM0);
			fpr_release_all();
			return;
		}

		if (!IsOverlapSafe(dregs[0], 0, 3, sregs, 3, tregs) || !IsOverlapSafe(dregs[1], 1, 3, sregs, 3, tregs))
			DISABLE;

		/* Flush SIMD. */
		fpr_simple_v_regs(sregs, sz, 0);
		fpr_simple_v_regs(tregs, sz, 0);

		fpr_map_v_regs(sregs, sz, 0);
		/* Those that are mapped because of S become dirty. */
		fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

		/* Compute X */
		MOVSS(XMM0, fpr_V(sregs[1]));
		MULSS(XMM0, fpr_V(tregs[2]));
		MOVSS(XMM1, fpr_V(sregs[2]));
		MULSS(XMM1, fpr_V(tregs[1]));
		SUBSS(XMM0, R(XMM1));
		MOVSS_ST(fpr_V(dregs[0]), XMM0);

		/* Compute Y */
		MOVSS(XMM0, fpr_V(sregs[2]));
		MULSS(XMM0, fpr_V(tregs[0]));
		MOVSS(XMM1, fpr_V(sregs[0]));
		MULSS(XMM1, fpr_V(tregs[2]));
		SUBSS(XMM0, R(XMM1));
		MOVSS_ST(fpr_V(dregs[1]), XMM0);

		/* Compute Z */
		MOVSS(XMM0, fpr_V(sregs[0]));
		MULSS(XMM0, fpr_V(tregs[1]));
		MOVSS(XMM1, fpr_V(sregs[1]));
		MULSS(XMM1, fpr_V(tregs[0]));
		SUBSS(XMM0, R(XMM1));
		MOVSS_ST(fpr_V(dregs[2]), XMM0);
	}
	else
	{
		if (sz != V_Quad || !IsOverlapSafe(dregs[0], 0, 4, sregs, 4, tregs) || !IsOverlapSafe(dregs[1], 1, 4, sregs, 4, tregs)
				|| !IsOverlapSafe(dregs[2], 2, 4, sregs, 4, tregs))
			DISABLE;

		/* Flush SIMD. */
		fpr_simple_v_regs(sregs, sz, 0);
		fpr_simple_v_regs(tregs, sz, 0);

		/* Quaternion product  vqmul.q */
		fpr_map_v_regs(sregs, sz, 0);
		/* Those that are mapped because of S become dirty. */
		fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

		/* Compute X
		 * d[0] = s[0] * t[3] + s[1] * t[2] - s[2] * t[1] + s[3] * t[0]; */
		MOVSS(XMM0, fpr_V(sregs[0]));
		MULSS(XMM0, fpr_V(tregs[3]));
		MOVSS(XMM1, fpr_V(sregs[1]));
		MULSS(XMM1, fpr_V(tregs[2]));
		ADDSS(XMM0, R(XMM1));
		MOVSS(XMM1, fpr_V(sregs[2]));
		MULSS(XMM1, fpr_V(tregs[1]));
		SUBSS(XMM0, R(XMM1));
		MOVSS(XMM1, fpr_V(sregs[3]));
		MULSS(XMM1, fpr_V(tregs[0]));
		ADDSS(XMM0, R(XMM1));
		MOVSS_ST(fpr_V(dregs[0]), XMM0);

		/* Compute Y, summed in the interpreter's order
		 * d[1] = -s[0] * t[2] + s[1] * t[3] + s[2] * t[0] + s[3] * t[1]; */
		MOVSS(XMM0, fpr_V(sregs[1]));
		MULSS(XMM0, fpr_V(tregs[3]));
		MOVSS(XMM1, fpr_V(sregs[0]));
		MULSS(XMM1, fpr_V(tregs[2]));
		SUBSS(XMM0, R(XMM1));
		MOVSS(XMM1, fpr_V(sregs[2]));
		MULSS(XMM1, fpr_V(tregs[0]));
		ADDSS(XMM0, R(XMM1));
		MOVSS(XMM1, fpr_V(sregs[3]));
		MULSS(XMM1, fpr_V(tregs[1]));
		ADDSS(XMM0, R(XMM1));
		MOVSS_ST(fpr_V(dregs[1]), XMM0);

		/* Compute Z
		 * d[2] = s[0] * t[1] - s[1] * t[0] + s[2] * t[3] + s[3] * t[2]; */
		MOVSS(XMM0, fpr_V(sregs[0]));
		MULSS(XMM0, fpr_V(tregs[1]));
		MOVSS(XMM1, fpr_V(sregs[1]));
		MULSS(XMM1, fpr_V(tregs[0]));
		SUBSS(XMM0, R(XMM1));
		MOVSS(XMM1, fpr_V(sregs[2]));
		MULSS(XMM1, fpr_V(tregs[3]));
		ADDSS(XMM0, R(XMM1));
		MOVSS(XMM1, fpr_V(sregs[3]));
		MULSS(XMM1, fpr_V(tregs[2]));
		ADDSS(XMM0, R(XMM1));
		MOVSS_ST(fpr_V(dregs[2]), XMM0);

		/* Compute W, summed in the interpreter's order: s[3] * t[3] - (s[0] * t[0] + s[1] * t[1] + s[2] * t[2])
		 * d[3] = -s[0] * t[0] - s[1] * t[1] - s[2] * t[2] + s[3] * t[3]; */
		MOVSS(XMM0, fpr_V(sregs[0]));
		MULSS(XMM0, fpr_V(tregs[0]));
		MOVSS(XMM1, fpr_V(sregs[1]));
		MULSS(XMM1, fpr_V(tregs[1]));
		ADDSS(XMM0, R(XMM1));
		MOVSS(XMM1, fpr_V(sregs[2]));
		MULSS(XMM1, fpr_V(tregs[2]));
		ADDSS(XMM0, R(XMM1));
		MOVSS(XMM1, fpr_V(sregs[3]));
		MULSS(XMM1, fpr_V(tregs[3]));
		SUBSS(XMM1, R(XMM0));
		MOVSS_ST(fpr_V(dregs[3]), XMM1);
	}

	fpr_release_all();
}

void x86_comp_Vcmov(void *jit, u32 op)
{
	VectorSize sz;
	int n, tf, imm3, i;
	u8 sregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&x86_js) || js_has_d_prefix(&x86_js))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);
	tf = (op >> 19) & 1;
	imm3 = (op >> 16) & 7;

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);

	for (i = 0; i < n; ++i)
	{
		/* Simplification: Disable if overlap unsafe */
		if (!IsOverlapSafeAllowS(dregs[i], i, n, sregs, 0, NULL))
			DISABLE;
	}

	if (imm3 < 6)
	{
		FixupBranch skip;
		int i;

		gpr_map(MIPS_REG_VFPUCC, true, false);
		fpr_map_v_regs(dregs, sz, MAP_DIRTY);
		/* Test one bit of CC. This bit decides whether none or all subregisters are copied. */
		TEST(32, gpr_R(MIPS_REG_VFPUCC), Imm32(1 << imm3));
		skip = J_CC(tf ? CC_NZ : CC_Z, true);
		for (i = 0; i < n; i++)
			MOVSS(fpr_VX(dregs[i]), fpr_V(sregs[i]));
		SetJumpTarget(skip);
	}
	else
	{
		int i;

		gpr_map(MIPS_REG_VFPUCC, true, false);
		fpr_map_v_regs(dregs, sz, MAP_DIRTY);
		/* Look at the bottom four bits of CC to individually decide if the subregisters should be copied. */
		for (i = 0; i < n; i++)
		{
			FixupBranch skip;

			TEST(32, gpr_R(MIPS_REG_VFPUCC), Imm32(1 << i));
			skip = J_CC(tf ? CC_NZ : CC_Z, true);
			MOVSS(fpr_VX(dregs[i]), fpr_V(sregs[i]));
			SetJumpTarget(skip);
		}
	}

	ApplyPrefixD(dregs, sz);

	fpr_release_all();
}

static s32 DoVminSS(s32 treg)
{
	s32 sreg = currentMIPS->temp;

	/* If both are negative, we flip the comparison (not two's compliment.) */
	if (sreg < 0 && treg < 0)
	{
		/* If at least one side is NAN, we take the highest mantissa bits. */
		return treg < sreg ? sreg : treg;
	}
	else
	{
		/* Otherwise, we take the lowest value (negative or lowest mantissa.) */
		return treg > sreg ? sreg : treg;
	}
}

static s32 DoVmaxSS(s32 treg)
{
	s32 sreg = currentMIPS->temp;

	/* This is the same logic as vmin, just reversed. */
	if (sreg < 0 && treg < 0)
		return treg < sreg ? treg : sreg;
	else
		return treg > sreg ? treg : sreg;
}

void x86_comp_VecDo3(void *jit, u32 op)
{
	bool allowSIMD;
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[4];
	X64Reg tempxregs[4];

	/* The prefix rules here follow the IR frontend, which follows the interpreter and the prefix
	 * tests in pspautotests. What's not handled goes to the interpreter. */
	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(x86_js.prefixT, GetVecSize(op)))
		DISABLE;
	/* vdiv applies the prefixes to its last lane only, from position 0. */
	if ((op >> 26) == 24 && ((op >> 23) & 7) == 7 && GetVecSize(op) != V_Single && !js_has_no_prefix(&x86_js))
		DISABLE;

	/* Check that we can support the ops, and prepare temporary values for ops that need it. */
	allowSIMD = true;
	switch (op >> 26)
	{
	case 24: /* VFPU0 */
		switch ((op >> 23) & 7)
		{
		case 0: /* vadd: d[i] = s[i] + t[i] */
		case 1: /* vsub: d[i] = s[i] - t[i] */
		case 7: /* vdiv: d[i] = s[i] / t[i] */
			break;
		default:
			DISABLE;
		}
		break;
	case 25: /* VFPU1 */
		switch ((op >> 23) & 7)
		{
		case 0: /* vmul: d[i] = s[i] * t[i] */
			break;
		default:
			DISABLE;
		}
		break;
	case 27: /* VFPU3 */
		switch ((op >> 23) & 7)
		{
		case 2: /* vmin */
		case 3: /* vmax */
			allowSIMD = false;
			break;
		case 6: /* vsge */
		case 7: /* vslt */
			break;
		default:
			DISABLE;
		}
		break;
	default:
		DISABLE;
		break;
	}

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	if (allowSIMD && fpr_try_map_dirty_in_in_vs(dregs, sz, sregs, sz, tregs, sz))
	{
		x64_sse_t opFunc = NULL;
		bool symmetric = false;

		switch (op >> 26)
		{
		case 24: /* VFPU0 */
			switch ((op >> 23) & 7)
			{
			case 0: /* vadd: d[i] = s[i] + t[i] */
				opFunc = ADDPS;
				symmetric = true;
				break;
			case 1: /* vsub: d[i] = s[i] - t[i] */
				opFunc = SUBPS;
				break;
			case 7: /* vdiv: d[i] = s[i] / t[i] */
				opFunc = DIVPS;
				break;
			}
			break;
		case 25: /* VFPU1 */
			switch ((op >> 23) & 7)
			{
			case 0: /* vmul: d[i] = s[i] * t[i] */
				opFunc = MULPS;
				symmetric = true;
				break;
			}
			break;
		case 27: /* VFPU3 */
			switch ((op >> 23) & 7)
			{
			case 2: /* vmin */
				/* TODO: Mishandles NaN.  Disabled for now. */
				MOVAPS(XMM1, fpr_VS(sregs));
				MINPS(XMM1, fpr_VS(tregs));
				MOVAPS(fpr_VSX(dregs), R(XMM1));
				break;
			case 3: /* vmax */
				/* TODO: Mishandles NaN.  Disabled for now. */
				MOVAPS(XMM1, fpr_VS(sregs));
				MAXPS(XMM1, fpr_VS(tregs));
				MOVAPS(fpr_VSX(dregs), R(XMM1));
				break;
			case 6: /* vsge */
				MOVAPS(XMM0, fpr_VS(tregs));
				MOVAPS(XMM1, fpr_VS(sregs));
				CMPPS(XMM0, R(XMM1), CMP_ORD);
				CMPPS(XMM1, fpr_VS(tregs), CMP_NLT);

				ANDPS(XMM1, R(XMM0));
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&oneOneOneOne));
				ANDPS(XMM1, MatR(TEMPREG));
				MOVAPS(fpr_VSX(dregs), R(XMM1));
				break;
			case 7: /* vslt */
				MOVAPS(XMM1, fpr_VS(sregs));
				CMPPS(XMM1, fpr_VS(tregs), CMP_LT);
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&oneOneOneOne));
				ANDPS(XMM1, MatR(TEMPREG));
				MOVAPS(fpr_VSX(dregs), R(XMM1));
				break;
			}
			break;
		}

		if (opFunc != NULL)
		{
			if (fpr_VSX(dregs) != fpr_VSX(tregs))
			{
				if (fpr_VSX(dregs) != fpr_VSX(sregs))
					MOVAPS(fpr_VSX(dregs), fpr_VS(sregs));
				opFunc(fpr_VSX(dregs), fpr_VS(tregs));
			}
			else if (symmetric)
			{
				/* We already know d = t. */
				opFunc(fpr_VSX(dregs), fpr_VS(sregs));
			}
			else
			{
				MOVAPS(XMM1, fpr_VS(sregs));
				opFunc(XMM1, fpr_VS(tregs));
				MOVAPS(fpr_VSX(dregs), R(XMM1));
			}
		}

		ApplyPrefixD(dregs, sz);
		fpr_release_all();
		return;
	}

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(tregs, sz, 0);
	fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	for (i = 0; i < n; ++i)
	{
		if (!IsOverlapSafeAllowS(dregs[i], i, n, sregs, n, tregs))
		{
			/* On 32-bit we only have 6 xregs for mips regs, use XMM0/XMM1 if possible.
			 * But for vmin/vmax/vsge, we need XMM0/XMM1, so avoid. */
			if (i < 2 && (op >> 26) != 27)
				tempxregs[i] = (X64Reg)(XMM0 + i);
			else
			{
				int reg = fpr_temp_v();

				fpr_map_v(reg, MAP_NOINIT | MAP_DIRTY);
				fpr_lock_v(reg);
				tempxregs[i] = fpr_VX(reg);
			}
		}
		else
		{
			fpr_map_v(dregs[i], dregs[i] == sregs[i] ? MAP_DIRTY : MAP_NOINIT);
			fpr_lock_v(dregs[i]);
			tempxregs[i] = fpr_VX(dregs[i]);
		}
	}

	for (i = 0; i < n; ++i)
	{
		if (!op_is_this_reg(fpr_V(sregs[i]), tempxregs[i]))
			MOVSS(tempxregs[i], fpr_V(sregs[i]));
	}

	for (i = 0; i < n; ++i)
	{
		switch (op >> 26)
		{
		case 24: /* VFPU0 */
			switch ((op >> 23) & 7)
			{
			case 0: /* vadd: d[i] = s[i] + t[i] */
				ADDSS(tempxregs[i], fpr_V(tregs[i]));
				break;
			case 1: /* vsub: d[i] = s[i] - t[i] */
				SUBSS(tempxregs[i], fpr_V(tregs[i]));
				break;
			case 7: /* vdiv: d[i] = s[i] / t[i] */
				DIVSS(tempxregs[i], fpr_V(tregs[i]));
				break;
			}
			break;
		case 25: /* VFPU1 */
			switch ((op >> 23) & 7)
			{
			case 0: /* vmul: d[i] = s[i] * t[i] */
				MULSS(tempxregs[i], fpr_V(tregs[i]));
				break;
			}
			break;
		case 27: /* VFPU3 */
			switch ((op >> 23) & 7)
			{
			case 2: /* vmin */
			{
				FixupBranch skip, finish;

				MOVSS(XMM0, fpr_V(tregs[i]));
				UCOMISS(tempxregs[i], R(XMM0));
				skip = J_CC(CC_NP, true);

				MOVSS_ST(MIPSSTATE_VAR(temp), tempxregs[i]);
				MOVD_xmm_ST(R(EAX), XMM0);
				ABI_CallFunctionA(thunk_of(FN(DoVminSS), 1), R(EAX));
				MOVD_xmm(tempxregs[i], R(EAX));
				finish = J(false);

				SetJumpTarget(skip);
				MINSS(tempxregs[i], R(XMM0));
				SetJumpTarget(finish);
			}
			break;
			case 3: /* vmax */
			{
				FixupBranch skip, finish;

				MOVSS(XMM0, fpr_V(tregs[i]));
				UCOMISS(tempxregs[i], R(XMM0));
				skip = J_CC(CC_NP, true);

				MOVSS_ST(MIPSSTATE_VAR(temp), tempxregs[i]);
				MOVD_xmm_ST(R(EAX), XMM0);
				ABI_CallFunctionA(thunk_of(FN(DoVmaxSS), 1), R(EAX));
				MOVD_xmm(tempxregs[i], R(EAX));
				finish = J(false);

				SetJumpTarget(skip);
				MAXSS(tempxregs[i], R(XMM0));
				SetJumpTarget(finish);
			}
			break;
			case 6: /* vsge */
				/* We can't just reverse, because of 0/-0. */
				MOVSS(XMM0, fpr_V(tregs[i]));
				MOVSS(XMM1, R(tempxregs[i]));
				CMPORDSS(XMM1, R(XMM0));
				CMPNLTSS(tempxregs[i], R(XMM0));
				ANDPS(tempxregs[i], R(XMM1));
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&oneOneOneOne));
				ANDPS(tempxregs[i], MatR(TEMPREG));
				break;
			case 7: /* vslt */
				CMPLTSS(tempxregs[i], fpr_V(tregs[i]));
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&oneOneOneOne));
				ANDPS(tempxregs[i], MatR(TEMPREG));
				break;
			}
			break;
		}
	}

	for (i = 0; i < n; ++i)
	{
		if (!op_is_this_reg(fpr_V(dregs[i]), tempxregs[i]))
			MOVSS_ST(fpr_V(dregs[i]), tempxregs[i]);
	}

	ApplyPrefixD(dregs, sz);

	fpr_release_all();
}
static ALIGNED16_CONST(u32, vcmpMask[4][4]) = {
	{0x00000031, 0x00000000, 0x00000000, 0x00000000},
	{0x00000011, 0x00000012, 0x00000000, 0x00000000},
	{0x00000011, 0x00000012, 0x00000014, 0x00000000},
	{0x00000011, 0x00000012, 0x00000014, 0x00000018},
};

void x86_comp_Vcmp(void *jit, u32 op)
{
	VectorSize sz;
	int n, cond, affected_bits, i;
	u8 sregs[4];
	u8 tregs[4];
	static const int true_bits[4] = { 0x31, 0x33, 0x37, 0x3f };
	bool inverse;

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(x86_js.prefixT, GetVecSize(op)))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	cond = op & 0xF;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);

	/* Some, we just fall back to the interpreter. */
	switch (cond)
	{
	case VC_EI: /* c = my_isinf(s[i]) */
	case VC_NI: /* c = !my_isinf(s[i]) */
		DISABLE;
		break;
	case VC_ES: /* c = my_isnan(s[i]) || my_isinf(s[i]); break;   // Tekken Dark Resurrection */
	case VC_NS: /* c = !my_isnan(s[i]) && !my_isinf(s[i]) */
	case VC_EN: /* c = my_isnan(s[i]) */
	case VC_NN: /* c = !my_isnan(s[i]) */
		if (_VS != _VT)
			DISABLE;
		break;
	default:
		break;
	}

	/* First, let's get the trivial ones. */

	if (cond == VC_TR)
	{
		gpr_map(MIPS_REG_VFPUCC, true, true);
		OR(32, gpr_R(MIPS_REG_VFPUCC), Imm32(true_bits[n - 1]));
		return;
	}
	else if (cond == VC_FL)
	{
		gpr_map(MIPS_REG_VFPUCC, true, true);
		AND(32, gpr_R(MIPS_REG_VFPUCC), Imm32(~true_bits[n - 1]));
		return;
	}

	if (n > 1)
		gpr_flush_lock_x(ECX, INVALID_REG);

	/* Start with zero in each lane for the compare to zero. */
	if (cond == VC_EZ || cond == VC_NZ)
	{
		XORPS(XMM0, R(XMM0));
		if (n > 1)
			XORPS(XMM1, R(XMM1));
	}

	inverse = false;

	if (cond == VC_GE || cond == VC_GT)
	{
		/* We flip, and we need them in regs so we don't clear the high lanes. */
		fpr_simple_v_regs(sregs, sz, 0);
		fpr_map_v_regs(tregs, sz, 0);
	}
	else
	{
		fpr_simple_v_regs(tregs, sz, 0);
		fpr_map_v_regs(sregs, sz, 0);
	}

	/* We go backwards because it's more convenient to put things in the right lanes. */
	affected_bits = (1 << 4) | (1 << 5); /* 4 and 5 */
	for (i = n - 1; i >= 0; --i)
	{
		/* Alternate between XMM0 and XMM1 */
		X64Reg reg = i == 1 || i == 3 ? XMM1 : XMM0;
		bool compareTwo, compareToZero, flip;
		int comparison;

		if ((i == 0 || i == 1) && n > 2)
		{
			/* We need to swap lanes... this also puts them in the right place. */
			SHUFPS(reg, R(reg), _MM_SHUFFLE(3, 2, 0, 1));
		}

		/* Let's only handle the easy ones, and fall back on the interpreter for the rest. */
		compareTwo = false;
		compareToZero = false;
		comparison = -1;
		flip = false;

		switch (cond)
		{
		case VC_ES:
			comparison = -1; /* We will do the compare at the end. XMM1 will have the bits. */
			MOVSS(reg, fpr_V(sregs[i]));
			break;

		case VC_NS:
			comparison = -1; /* We will do the compare at the end. XMM1 will have the bits. */
			MOVSS(reg, fpr_V(sregs[i]));
			/* Note that we do this all at once at the end. */
			inverse = true;
			break;

		case VC_EN:
			comparison = CMP_UNORD;
			compareTwo = true;
			break;

		case VC_NN:
			comparison = CMP_UNORD;
			compareTwo = true;
			/* Note that we do this all at once at the end. */
			inverse = true;
			break;

		case VC_EQ: /* c = s[i] == t[i] */
			comparison = CMP_EQ;
			compareTwo = true;
			break;

		case VC_LT: /* c = s[i] < t[i] */
			comparison = CMP_LT;
			compareTwo = true;
			break;

		case VC_LE: /* c = s[i] <= t[i] */
			comparison = CMP_LE;
			compareTwo = true;
			break;

		case VC_NE: /* c = s[i] != t[i] */
			comparison = CMP_NEQ;
			compareTwo = true;
			break;

		case VC_GE: /* c = s[i] >= t[i] */
			comparison = CMP_LE;
			flip = true;
			compareTwo = true;
			break;

		case VC_GT: /* c = s[i] > t[i] */
			comparison = CMP_LT;
			flip = true;
			compareTwo = true;
			break;

		case VC_EZ: /* c = s[i] == 0.0f || s[i] == -0.0f */
			comparison = CMP_EQ;
			compareToZero = true;
			break;

		case VC_NZ: /* c = s[i] != 0 */
			comparison = CMP_NEQ;
			compareToZero = true;
			break;

		default:
			DISABLE;
		}

		if (comparison != -1)
		{
			if (compareTwo)
			{
				if (!flip)
				{
					MOVSS(reg, fpr_V(sregs[i]));
					CMPSS(reg, fpr_V(tregs[i]), comparison);
				}
				else
				{
					MOVSS(reg, fpr_V(tregs[i]));
					CMPSS(reg, fpr_V(sregs[i]), comparison);
				}
			}
			else if (compareToZero)
				CMPSS(reg, fpr_V(sregs[i]), comparison);
		}

		affected_bits |= 1 << i;
	}

	if (n > 1)
	{
		int i;

		XOR(32, R(ECX), R(ECX));

		/* This combines them together. */
		UNPCKLPS(XMM0, R(XMM1));

		/* Finalize the comparison for ES/NS. */
		if (cond == VC_ES || cond == VC_NS)
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&fourinfnan));
			ANDPS(XMM0, MatR(TEMPREG));
			PCMPEQD(XMM0, MatR(TEMPREG)); /* Integer comparison */
			/* It's inversed below for NS. */
		}

		if (inverse)
		{
			/* The usual way to have nothing but ones */
			PCMPEQW(XMM1, R(XMM1));
			XORPS(XMM0, R(XMM1));
		}
		MOV(PTRBITS, R(TEMPREG), ImmPtr(&vcmpMask[n - 1]));
		ANDPS(XMM0, MatR(TEMPREG));
		MOVAPS_ST(MIPSSTATE_VAR(vcmpResult), XMM0);

		MOV(32, R(TEMPREG), MIPSSTATE_VAR(vcmpResult[0]));
		for (i = 1; i < n; ++i)
			OR(32, R(TEMPREG), MIPSSTATE_VAR_ELEM32(vcmpResult[0], i));

		/* Aggregate the bits. Urgh, expensive. Can optimize for the case of one comparison,
		 * which is the most common after all. */
		CMP(32, R(TEMPREG), Imm8(affected_bits & 0x1F));
		SETcc(CC_E, R(ECX));
		SHL(32, R(ECX), Imm8(5));
		OR(32, R(TEMPREG), R(ECX));
	}
	else
	{
		/* Finalize the comparison for ES/NS. */
		if (cond == VC_ES || cond == VC_NS)
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&fourinfnan));
			ANDPS(XMM0, MatR(TEMPREG));
			PCMPEQD(XMM0, MatR(TEMPREG)); /* Integer comparison */
			/* It's inversed below for NS. */
		}

		MOVD_xmm_ST(R(TEMPREG), XMM0);
		if (inverse)
			XOR(32, R(TEMPREG), Imm32(0xFFFFFFFF));
		AND(32, R(TEMPREG), Imm32(0x31));
	}

	gpr_unlock_all_x();
	gpr_map(MIPS_REG_VFPUCC, true, true);
	AND(32, gpr_R(MIPS_REG_VFPUCC), Imm32(~affected_bits));
	OR(32, gpr_R(MIPS_REG_VFPUCC), R(TEMPREG));

	fpr_release_all();
}

/* There are no immediates for floating point, so we need to load these
 * from RAM. Might as well have a table ready. */
static const float mulTableVi2f[32] = {
	1.0f/(1UL<<0),1.0f/(1UL<<1),1.0f/(1UL<<2),1.0f/(1UL<<3),
	1.0f/(1UL<<4),1.0f/(1UL<<5),1.0f/(1UL<<6),1.0f/(1UL<<7),
	1.0f/(1UL<<8),1.0f/(1UL<<9),1.0f/(1UL<<10),1.0f/(1UL<<11),
	1.0f/(1UL<<12),1.0f/(1UL<<13),1.0f/(1UL<<14),1.0f/(1UL<<15),
	1.0f/(1UL<<16),1.0f/(1UL<<17),1.0f/(1UL<<18),1.0f/(1UL<<19),
	1.0f/(1UL<<20),1.0f/(1UL<<21),1.0f/(1UL<<22),1.0f/(1UL<<23),
	1.0f/(1UL<<24),1.0f/(1UL<<25),1.0f/(1UL<<26),1.0f/(1UL<<27),
	1.0f/(1UL<<28),1.0f/(1UL<<29),1.0f/(1UL<<30),1.0f/(1UL<<31),
};

void x86_comp_Vi2f(void *jit, u32 op)
{
	VectorSize sz;
	int n, imm, i;
	const float *mult;
	u8 sregs[4];
	u8 dregs[4];
	int tempregs[4];

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	imm = (op >> 16) & 0x1f;
	mult = &mulTableVi2f[imm];

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	for (i = 0; i < n; ++i)
	{
		if (!IsOverlapSafe(dregs[i], i, n, sregs, 0, NULL))
			tempregs[i] = fpr_temp_v();
		else
			tempregs[i] = dregs[i];
	}

	if (*mult != 1.0f)
	{
		if (RipAccessible(mult))
			MOVSS(XMM1, M(mult)); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(mult));
			MOVSS(XMM1, MatR(TEMPREG));
		}
	}
	for (i = 0; i < n; i++)
	{
		fpr_map_v(tempregs[i], sregs[i] == dregs[i] ? MAP_DIRTY : MAP_NOINIT);
		if (op_is_reg(fpr_V(sregs[i])))
			CVTDQ2PS(fpr_VX(tempregs[i]), fpr_V(sregs[i]));
		else
		{
			MOVSS(fpr_VX(tempregs[i]), fpr_V(sregs[i]));
			CVTDQ2PS(fpr_VX(tempregs[i]), R(fpr_VX(tempregs[i])));
		}
		if (*mult != 1.0f)
			MULSS(fpr_VX(tempregs[i]), R(XMM1));
	}

	for (i = 0; i < n; ++i)
	{
		if (dregs[i] != tempregs[i])
		{
			fpr_map_v(dregs[i], MAP_DIRTY | MAP_NOINIT);
			MOVSS(fpr_VX(dregs[i]), fpr_V(tempregs[i]));
		}
	}

	ApplyPrefixD(dregs, sz);
	fpr_release_all();
}

/* Planning for true SIMD */

/* Sequence for gathering sparse registers into one SIMD:
 * MOVSS(XMM0, fpr_R(sregs[0]));
 * MOVSS(XMM1, fpr_R(sregs[1]));
 * MOVSS(XMM2, fpr_R(sregs[2]));
 * MOVSS(XMM3, fpr_R(sregs[3]));
 * SHUFPS(XMM0, R(XMM1), _MM_SHUFFLE(0, 0, 0, 0));   // XMM0 = S1 S1 S0 S0
 * SHUFPS(XMM2, R(XMM3), _MM_SHUFFLE(0, 0, 0, 0));   // XMM2 = S3 S3 S2 S2
 * SHUFPS(XMM0, R(XMM2), _MM_SHUFFLE(2, 0, 2, 0));   // XMM0 = S3 S2 S1 S0
 * Some punpckwd etc would also work.
 * Alternatively, MOVSS and three PINSRD (SSE4) with mem source.
 * Why PINSRD instead of INSERTPS?
 * http://software.intel.com/en-us/blogs/2009/01/07/using-sse41-for-mp3-encoding-quantization */

/* Sequence for scattering a SIMD register to sparse registers:
 * (Very serial though, better methods may be possible)
 * MOVSS_ST(fpr_R(sregs[0]), XMM0);
 * SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(3, 3, 2, 1));
 * MOVSS_ST(fpr_R(sregs[1]), XMM0);
 * SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(3, 3, 2, 1));
 * MOVSS_ST(fpr_R(sregs[2]), XMM0);
 * SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(3, 3, 2, 1));
 * MOVSS_ST(fpr_R(sregs[3]), XMM0);
 * On SSE4 we should use EXTRACTPS. */

/* Translation of ryg's half_to_float5_SSE2 */
enum
{
	H2F_MASK_NOSIGN,
	H2F_NAN_MANTISSA,
	H2F_MAGIC,
	H2F_WAS_INFNAN,
	H2F_EXP_INFNAN,
	H2F_MAX_SUBNORMAL,
	H2F_SIGN_ONLY,
	H2F_CONSTS
};

static ALIGNED16_CONST(u32, h2f_consts[H2F_CONSTS][4]) =
{
	{ 0x7FFF, 0x7FFF, 0x7FFF, 0x7FFF },
	{ 0x800003FF, 0x800003FF, 0x800003FF, 0x800003FF },
	{ (254 - 15) << 23, (254 - 15) << 23, (254 - 15) << 23, (254 - 15) << 23 },
	{ 0x7BFF, 0x7BFF, 0x7BFF, 0x7BFF },
	{ 255U << 23, 255U << 23, 255U << 23, 255U << 23 },
	{ 0x03FF, 0x03FF, 0x03FF, 0x03FF },
	{ 0x80000000, 0x80000000, 0x80000000, 0x80000000 }
};

void x86_comp_Vh2f(void *jit, u32 op)
{
	OpArg consts[H2F_CONSTS];
	VectorSize sz, outsize;
	u8 sregs[4];
	u8 dregs[4];
	X64Reg temps[2];
	X64Reg tempR, keepMask;

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)))
		DISABLE;

	if (RipAccessible(h2f_consts))
	{
		int i;

		for (i = 0; i < H2F_CONSTS; i++)
			consts[i] = M(h2f_consts[i]);
	}
	else
	{
		int i;

		MOV(PTRBITS, R(TEMPREG), ImmPtr(h2f_consts));
		for (i = 0; i < H2F_CONSTS; i++)
			consts[i] = MDisp(TEMPREG, i * 16);
	}

	sz = GetVecSize(op);
	switch (sz)
	{
	case V_Single:
		outsize = V_Pair;
		break;
	case V_Pair:
		outsize = V_Quad;
		break;
	default:
		DISABLE;
	}

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, outsize, _VD);

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);

	/* Force ourselves two extra xregs as temp space. */
	fpr_free_x_regs(temps, 2, true);
	tempR = temps[0];
	keepMask = temps[1];

	MOVSS(XMM0, fpr_V(sregs[0]));
	if (sz != V_Single)
	{
		MOVSS(XMM1, fpr_V(sregs[1]));
		PUNPCKLDQ(XMM0, R(XMM1));
	}
	XORPS(XMM1, R(XMM1));
	PUNPCKLWD(XMM0, R(XMM1));

	/* OK, 16 bits in each word.
	 * Let's go. Deep magic here. */
	MOVAPS(XMM1, R(XMM0));
	ANDPS(XMM0, consts[H2F_MASK_NOSIGN]); /* xmm0 = expmant */
	XORPS(XMM1, R(XMM0)); /* xmm1 = justsign = expmant ^ xmm0 */
	MOVAPS(tempR, R(XMM0));
	/* The hardware flushes subnormal halves to a signed zero: keep only the sign where the
	 * exponent is zero. */
	MOVAPS(keepMask, R(XMM0));
	PCMPGTD(keepMask, consts[H2F_MAX_SUBNORMAL]); /* keepMask = exponent != 0 */
	ORPS(keepMask, consts[H2F_SIGN_ONLY]);
	PSLLD_I(XMM0, 13);
	MULPS(XMM0, consts[H2F_MAGIC]); /* xmm0 = scaled */
	PSLLD_I(XMM1, 16); /* xmm1 = sign */
	ORPS(XMM0, R(XMM1));

	/* Now create a NAN mask, adding in the sign. */
	ORPS(XMM1, R(tempR)); /* xmm1 = sign + original mantissa. */
	ANDPS(XMM1, consts[H2F_NAN_MANTISSA]); /* xmm1 = original mantissa */
	PCMPGTD(tempR, consts[H2F_WAS_INFNAN]); /* xmm2 = b_wasinfnan */
	ORPS(XMM1, consts[H2F_EXP_INFNAN]); /* xmm1 = infnan result */
	ANDPS(XMM1, R(tempR)); /* xmm1 = infnan result OR zero if not infnan */
	ANDNPS(tempR, R(XMM0)); /* tempR = result OR zero if infnan */
	ORPS(XMM1, R(tempR));
	ANDPS(XMM1, R(keepMask));

	fpr_map_v_regs(dregs, outsize, MAP_NOINIT | MAP_DIRTY);

	/* TODO: Could apply D-prefix in parallel here... */

	MOVSS_ST(fpr_V(dregs[0]), XMM1);
	SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(3, 3, 2, 1));
	MOVSS_ST(fpr_V(dregs[1]), XMM1);

	if (sz != V_Single)
	{
		SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(3, 3, 2, 1));
		MOVSS_ST(fpr_V(dregs[2]), XMM1);
		SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(3, 3, 2, 1));
		MOVSS_ST(fpr_V(dregs[3]), XMM1);
	}

	ApplyPrefixD(dregs, outsize);
	gpr_unlock_all_x();
	fpr_release_all();
}

/* The goal is to map (reversed byte order for clarity):
 * AABBCCDD -> 000000AA 000000BB 000000CC 000000DD */
static ALIGNED16_CONST(s8, vc2i_shuffle[16]) = { -1, -1, -1, 0, -1, -1, -1, 1, -1, -1, -1, 2, -1, -1, -1, 3 };
/* AABBCCDD -> AAAAAAAA BBBBBBBB CCCCCCCC DDDDDDDD */
static ALIGNED16_CONST(s8, vuc2i_shuffle[16]) = { 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3 };

void x86_comp_Vx2i(void *jit, u32 op)
{
	int bits;
	bool unsignedOp;
	VectorSize sz, outsize;
	u8 sregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&x86_js) || js_has_s_prefix(&x86_js))
		DISABLE;

	bits = ((op >> 16) & 2) == 0 ? 8 : 16; /* vuc2i/vc2i (0/1), vus2i/vs2i (2/3) */
	unsignedOp = ((op >> 16) & 1) == 0; /* vuc2i (0), vus2i (2) */

	/* vs2i or vus2i unpack pairs of 16-bit integers into 32-bit integers, with the values
	 * at the top.  vus2i shifts it an extra bit right afterward.
	 * vc2i and vuc2i unpack quads of 8-bit integers into 32-bit integers, with the values
	 * at the top too.  vuc2i is a bit special (see below.)
	 * Let's do this similarly as h2f - we do a solution that works for both singles and pairs
	 * then use it for both. */

	sz = GetVecSize(op);
	if (bits == 8)
		outsize = V_Quad;
	else
	{
		switch (sz)
		{
		case V_Single:
			outsize = V_Pair;
			break;
		case V_Pair:
			outsize = V_Quad;
			break;
		default:
			DISABLE;
		}
	}

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, outsize, _VD);

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);

	if (bits == 16)
	{
		MOVSS(XMM1, fpr_V(sregs[0]));
		if (sz != V_Single)
		{
			MOVSS(XMM0, fpr_V(sregs[1]));
			PUNPCKLDQ(XMM1, R(XMM0));
		}

		/* Unpack 16-bit words into 32-bit words, upper position, and we're done! */
		PXOR(XMM0, R(XMM0));
		PUNPCKLWD(XMM0, R(XMM1));
	}
	else if (bits == 8)
	{
		if (unsignedOp)
		{
			/* vuc2i is a bit special.  It spreads out the bits like this:
			 * s[0] = 0xDDCCBBAA -> d[0] = (0xAAAAAAAA >> 1), d[1] = (0xBBBBBBBB >> 1), etc. */
			MOVSS(XMM0, fpr_V(sregs[0]));
			if (cpu_info.bSSSE3 && RipAccessible(vuc2i_shuffle))
			{
				/* Not really different speed.  Generates a bit less code. */
				PSHUFB(XMM0, M(&vuc2i_shuffle[0])); /* rip accessible */
			}
			else
			{
				/* First, we change 0xDDCCBBAA to 0xDDDDCCCCBBBBAAAA. */
				PUNPCKLBW(XMM0, R(XMM0));
				/* Now, interleave each 16 bits so they're all 32 bits wide. */
				PUNPCKLWD(XMM0, R(XMM0));
			}
		}
		else
		{
			if (cpu_info.bSSSE3 && RipAccessible(vc2i_shuffle))
			{
				MOVSS(XMM0, fpr_V(sregs[0]));
				PSHUFB(XMM0, M(&vc2i_shuffle[0]));
			}
			else
			{
				PXOR(XMM1, R(XMM1));
				MOVSS(XMM0, fpr_V(sregs[0]));
				PUNPCKLBW(XMM1, R(XMM0));
				PXOR(XMM0, R(XMM0));
				PUNPCKLWD(XMM0, R(XMM1));
			}
		}
	}

	/* At this point we have the regs in the 4 lanes.
	 * In the "u" mode, we need to shift it out of the sign bit. */
	if (unsignedOp)
		PSRLD_I(XMM0, 1);

	if (fpr_try_map_vs(dregs, outsize, MAP_NOINIT | MAP_DIRTY))
		MOVAPS(fpr_VSX(dregs), R(XMM0));
	else
	{
		/* Done! TODO: The rest of this should be possible to extract into a function. */
		fpr_map_v_regs(dregs, outsize, MAP_NOINIT | MAP_DIRTY);

		/* TODO: Could apply D-prefix in parallel here... */

		MOVSS_ST(fpr_V(dregs[0]), XMM0);
		PSRLDQ_I(XMM0, 4);
		MOVSS_ST(fpr_V(dregs[1]), XMM0);

		if (outsize != V_Pair)
		{
			PSRLDQ_I(XMM0, 4);
			MOVSS_ST(fpr_V(dregs[2]), XMM0);
			PSRLDQ_I(XMM0, 4);
			MOVSS_ST(fpr_V(dregs[3]), XMM0);
		}
	}

	ApplyPrefixD(dregs, outsize);
	gpr_unlock_all_x();
	fpr_release_all();
}
static const double mulTableVf2i[32] = {
	(1ULL<<0),(1ULL<<1),(1ULL<<2),(1ULL<<3),
	(1ULL<<4),(1ULL<<5),(1ULL<<6),(1ULL<<7),
	(1ULL<<8),(1ULL<<9),(1ULL<<10),(1ULL<<11),
	(1ULL<<12),(1ULL<<13),(1ULL<<14),(1ULL<<15),
	(1ULL<<16),(1ULL<<17),(1ULL<<18),(1ULL<<19),
	(1ULL<<20),(1ULL<<21),(1ULL<<22),(1ULL<<23),
	(1ULL<<24),(1ULL<<25),(1ULL<<26),(1ULL<<27),
	(1ULL<<28),(1ULL<<29),(1ULL<<30),(1ULL<<31),
};

static const double maxMinIntAsDouble[2] = { (double)0x7fffffff, (double)(int)0x80000000 }; /* that's not equal to 0x80000000 */

void x86_comp_Vf2i(void *jit, u32 op)
{
	VectorSize sz;
	int n, imm, setMXCSR, rmode, i;
	const double *mult;
	u8 sregs[4];
	u8 dregs[4];
	u8 tempregs[4];

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || (x86_js.prefixD & 0xFF) != 0)
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	imm = (op >> 16) & 0x1f;
	mult = &mulTableVf2i[imm];

	setMXCSR = -1;
	rmode = (op >> 21) & 0x1f;
	switch (rmode)
	{
	case 17:
		break; /* z - truncate. Easy to support. */
	case 16:
		setMXCSR = 0;
		break;
	case 18:
		setMXCSR = 2;
		break;
	case 19:
		setMXCSR = 1;
		break;
	}

	/* Small optimization: 0 is our default mode anyway. */
	if (setMXCSR == 0 && !x86_js.hasSetRounding)
		setMXCSR = -1;
	/* Except for truncate, we need to update MXCSR to our preferred rounding mode. */
	if (setMXCSR != -1)
	{
		STMXCSR(MIPSSTATE_VAR(mxcsrTemp));
		MOV(32, R(TEMPREG), MIPSSTATE_VAR(mxcsrTemp));
		AND(32, R(TEMPREG), Imm32(~(3 << 13)));
		if (setMXCSR != 0)
			OR(32, R(TEMPREG), Imm32(setMXCSR << 13));
		MOV(32, MIPSSTATE_VAR(temp), R(TEMPREG));
		LDMXCSR(MIPSSTATE_VAR(temp));
	}

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	/* Really tricky to SIMD due to double precision requirement... */

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(dregs, sz, MAP_DIRTY | MAP_NOINIT);

	for (i = 0; i < n; ++i)
	{
		if (!IsOverlapSafe(dregs[i], i, n, sregs, 0, NULL))
			tempregs[i] = fpr_temp_v();
		else
			tempregs[i] = dregs[i];
	}

	if (*mult != 1.0f)
	{
		if (RipAccessible(mult))
			MOVSD(XMM1, M(mult)); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(mult));
			MOVSD(XMM1, MatR(TEMPREG));
		}
	}

	fpr_map_v_regs(tempregs, sz, MAP_DIRTY | MAP_NOINIT);
	for (i = 0; i < n; i++)
	{
		/* Need to do this in double precision to clamp correctly as float
		 * doesn't have enough precision to represent 0x7fffffff for example exactly. */
		MOVSS(XMM0, fpr_V(sregs[i]));
		CVTSS2SD(XMM0, R(XMM0)); /* convert to double precision */
		if (*mult != 1.0f)
			MULSD(XMM0, R(XMM1));
		MOV(PTRBITS, R(TEMPREG), ImmPtr(maxMinIntAsDouble));
		MINSD(XMM0, MDisp(TEMPREG, 0));
		MAXSD(XMM0, MDisp(TEMPREG, sizeof(double)));
		/* We've set the rounding mode above, so this part's easy. */
		switch ((op >> 21) & 0x1f)
		{
		case 16: CVTSD2SI(TEMPREG, R(XMM0)); break; /* n */
		case 17: CVTTSD2SI(TEMPREG, R(XMM0)); break; /* z - truncate */
		case 18: CVTSD2SI(TEMPREG, R(XMM0)); break; /* u */
		case 19: CVTSD2SI(TEMPREG, R(XMM0)); break; /* d */
		}
		MOVD_xmm(fpr_VX(tempregs[i]), R(TEMPREG));
	}

	for (i = 0; i < n; ++i)
	{
		if (dregs[i] != tempregs[i])
		{
			fpr_map_v(dregs[i], MAP_DIRTY | MAP_NOINIT);
			MOVSS(fpr_VX(dregs[i]), fpr_V(tempregs[i]));
			fpr_discard_v(tempregs[i]);
		}
	}

	if (setMXCSR != -1)
		LDMXCSR(MIPSSTATE_VAR(mxcsrTemp));

	ApplyPrefixD(dregs, sz);
	fpr_release_all();
}

void x86_comp_Vcst(void *jit, u32 op)
{
	int conNum, vd, n, i;
	VectorSize sz;
	u8 dregs[4];

	if (js_has_unknown_prefix(&x86_js))
		DISABLE;

	conNum = (op >> 16) & 0x1f;
	vd = _VD;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixD(dregs, sz, vd);

	if (RipAccessible(cst_constants))
		MOVSS(XMM0, M(&cst_constants[conNum])); /* rip accessible */
	else
	{
		MOV(PTRBITS, R(TEMPREG), ImmPtr(&cst_constants[conNum]));
		MOVSS(XMM0, MatR(TEMPREG));
	}

	/* The SIMD path below skips ApplyPrefixD, so only take it without a D prefix. */
	if (!js_has_d_prefix(&x86_js) && fpr_try_map_vs(dregs, sz, MAP_NOINIT | MAP_DIRTY))
	{
		SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(0, 0, 0, 0));
		MOVAPS_ST(fpr_VS(dregs), XMM0);
		fpr_release_all();
		return;
	}

	fpr_map_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);
	for (i = 0; i < n; i++)
		MOVSS_ST(fpr_V(dregs[i]), XMM0);
	ApplyPrefixD(dregs, sz);
	fpr_release_all();
}

void x86_comp_Vsgn(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 dregs[4];
	X64Reg tempxregs[4];

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&x86_js))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	for (i = 0; i < n; ++i)
	{
		if (!IsOverlapSafeAllowS(dregs[i], i, n, sregs, 0, NULL))
		{
			int reg = fpr_temp_v();

			fpr_map_v(reg, MAP_NOINIT | MAP_DIRTY);
			fpr_lock_v(reg);
			tempxregs[i] = fpr_VX(reg);
		}
		else
		{
			fpr_map_v(dregs[i], dregs[i] == sregs[i] ? MAP_DIRTY : MAP_NOINIT);
			fpr_lock_v(dregs[i]);
			tempxregs[i] = fpr_VX(dregs[i]);
		}
	}

	/* Would be nice with more temp regs here so we could put signBitLower and oneOneOneOne into regs... */
	for (i = 0; i < n; ++i)
	{
		/* A denormal signs as zero like on the hardware, so test the exponent field, not the value. */
		MOVSS(XMM1, fpr_V(sregs[i]));
		MOVAPS(tempxregs[i], R(XMM1));
		if (RipAccessible(fourinfnan))
			ANDPS(tempxregs[i], M(&fourinfnan)); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&fourinfnan));
			ANDPS(tempxregs[i], MatR(TEMPREG));
		}
		XORPS(XMM0, R(XMM0));
		CMPEQSS(XMM0, R(tempxregs[i])); /* XMM0 = exponent of s[i] == 0 */
		/* Preserve sign bit, replace rest with ones */
		if (RipAccessible(signBitLower))
		{
			ANDPS(XMM1, M(&signBitLower)); /* rip accessible */
			ORPS(XMM1, M(&oneOneOneOne)); /* rip accessible */
		}
		else
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&signBitLower));
			ANDPS(XMM1, MatR(TEMPREG));
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&oneOneOneOne));
			ORPS(XMM1, MatR(TEMPREG));
		}
		/* If really was equal to zero, zap. Note that ANDN negates the destination. */
		ANDNPS(XMM0, R(XMM1));
		MOVAPS(tempxregs[i], R(XMM0));
	}

	for (i = 0; i < n; ++i)
	{
		if (!op_is_this_reg(fpr_V(dregs[i]), tempxregs[i]))
			MOVSS_ST(fpr_V(dregs[i]), tempxregs[i]);
	}

	ApplyPrefixD(dregs, sz);

	fpr_release_all();
}

void x86_comp_Vocp(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 dregs[4];
	X64Reg tempxregs[4];

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&x86_js) || (x86_js.prefixS & VFPU_NEGATE(1, 1, 1, 1)) != 0)
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	/* This is a hack that modifies prefixes.  We eat them later, so just overwrite.
	 * S prefix forces the negate flags, T prefix the constant 1. */
	x86_js.prefixS |= 0x000F0000;
	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	for (i = 0; i < n; ++i)
	{
		if (!IsOverlapSafeAllowS(dregs[i], i, n, sregs, 0, NULL))
		{
			int reg = fpr_temp_v();

			fpr_map_v(reg, MAP_NOINIT | MAP_DIRTY);
			fpr_lock_v(reg);
			tempxregs[i] = fpr_VX(reg);
		}
		else
		{
			fpr_map_v(dregs[i], dregs[i] == sregs[i] ? MAP_DIRTY : MAP_NOINIT);
			fpr_lock_v(dregs[i]);
			tempxregs[i] = fpr_VX(dregs[i]);
		}
	}

	MOV(PTRBITS, R(TEMPREG), ImmPtr(&one));
	MOVSS(XMM1, MatR(TEMPREG));
	for (i = 0; i < n; ++i)
	{
		MOVSS(XMM0, R(XMM1));
		ADDSS(XMM0, fpr_V(sregs[i]));
		MOVSS(tempxregs[i], R(XMM0));
	}

	for (i = 0; i < n; ++i)
	{
		if (!op_is_this_reg(fpr_V(dregs[i]), tempxregs[i]))
			MOVSS_ST(fpr_V(dregs[i]), tempxregs[i]);
	}

	ApplyPrefixD(dregs, sz);

	fpr_release_all();
}

void x86_comp_Vbfy(void *jit, u32 op)
{
	VectorSize sz;
	int n, i, subop;
	u8 sregs[4];
	u8 dregs[4];
	X64Reg tempxregs[4];

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&x86_js) || (x86_js.prefixS & VFPU_NEGATE(1, 1, 1, 1)) != 0)
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	subop = (op >> 16) & 0x1F;
	/* vbfy1 of two or four, vbfy2 of four */
	if (!(subop == 2 && (n == 2 || n == 4)) && !(subop == 3 && n == 4))
		DISABLE;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);
	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	for (i = 0; i < n; ++i)
	{
		if (!IsOverlapSafe(dregs[i], i, n, sregs, 0, NULL))
		{
			int reg = fpr_temp_v();

			fpr_map_v(reg, MAP_NOINIT | MAP_DIRTY);
			fpr_lock_v(reg);
			tempxregs[i] = fpr_VX(reg);
		}
		else
		{
			fpr_map_v(dregs[i], dregs[i] == sregs[i] ? MAP_DIRTY : MAP_NOINIT);
			fpr_lock_v(dregs[i]);
			tempxregs[i] = fpr_VX(dregs[i]);
		}
	}

	if (subop == 3)
	{
		/* vbfy2 */
		MOVSS(tempxregs[0], fpr_V(sregs[0]));
		MOVSS(tempxregs[1], fpr_V(sregs[1]));
		MOVSS(tempxregs[2], fpr_V(sregs[0]));
		MOVSS(tempxregs[3], fpr_V(sregs[1]));
		ADDSS(tempxregs[0], fpr_V(sregs[2]));
		ADDSS(tempxregs[1], fpr_V(sregs[3]));
		SUBSS(tempxregs[2], fpr_V(sregs[2]));
		SUBSS(tempxregs[3], fpr_V(sregs[3]));
	}
	else
	{
		/* vbfy1 */
		MOVSS(tempxregs[0], fpr_V(sregs[0]));
		MOVSS(tempxregs[1], fpr_V(sregs[0]));
		ADDSS(tempxregs[0], fpr_V(sregs[1]));
		SUBSS(tempxregs[1], fpr_V(sregs[1]));
		if (n == 4)
		{
			MOVSS(tempxregs[2], fpr_V(sregs[2]));
			MOVSS(tempxregs[3], fpr_V(sregs[2]));
			ADDSS(tempxregs[2], fpr_V(sregs[3]));
			SUBSS(tempxregs[3], fpr_V(sregs[3]));
		}
	}

	for (i = 0; i < n; ++i)
	{
		if (!op_is_this_reg(fpr_V(dregs[i]), tempxregs[i]))
			MOVSS_ST(fpr_V(dregs[i]), tempxregs[i]);
	}

	ApplyPrefixD(dregs, sz);

	fpr_release_all();
}

static float NegRcp(float x) { return -vfpu_rcp(x); }
static float NegSin(float x) { return -vfpu_sin(x); }

/* Those of vv2op that are done by functions */
#define MATH_FUNCS(X) \
	X(16, vfpu_rcp) \
	X(17, vfpu_rsqrt) \
	X(18, vfpu_sin) \
	X(19, vfpu_cos) \
	X(20, vfpu_exp2) \
	X(21, vfpu_log2) \
	X(22, vfpu_sqrt) \
	X(23, vfpu_asin) \
	X(24, NegRcp) \
	X(26, NegSin) \
	X(28, vfpu_rexp2)

#if PPSSPP_ARCH(AMD64)

#define X(optype, func) case optype: return FN(func);

static void CallMath(const void *func, X64Reg dest, u8 sreg)
{
	MOVSS(XMM0, fpr_V(sreg));
	x86_call_leaf(func);
	MOVSS(dest, R(XMM0));
}

#else

/* Floats are returned on the stack of the x87, so these write them to memory. */
#define X(optype, func) static void func##_to(float x, float *result) { *result = func(x); }
MATH_FUNCS(X)
#undef X
#define X(optype, func) case optype: return FN(func##_to);

static void CallMath(const void *func, X64Reg dest, u8 sreg)
{
	if (op_is_reg(fpr_V(sreg)))
		MOVD_xmm_ST(R(EAX), fpr_VX(sreg));
	else
		MOV(32, R(EAX), fpr_V(sreg));
	ABI_CallFunctionAC(thunk_of(func, 2), R(EAX), (u32)(uintptr_t)&currentMIPS->sincostemp[0]);
	MOVSS(dest, MIPSSTATE_VAR(sincostemp[0]));
}

#endif

/* NULL if it's none of them */
static const void *MathFunc(int optype)
{
	switch (optype)
	{
	MATH_FUNCS(X)
	default: return NULL;
	}
}
#undef X

static void SinCos(float angle, float *output)
{
	vfpu_sincos(angle, &output[0], &output[1]);
}

static void SinCosNegSin(float angle, float *output)
{
	vfpu_sincos(angle, &output[0], &output[1]);
	output[0] = -output[0];
}

void x86_comp_VV2Op(void *jit, u32 op)
{
	VectorSize sz;
	int n, i, optype;
	u8 sregs[4];
	u8 dregs[4];
	bool canSIMD;
	X64Reg tempxregs[4];
	const void *mathFunc;

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)))
		DISABLE;
	optype = (op >> 16) & 0x1F;
	if (optype == 1 || optype == 2)
	{
		/* vabs and vneg are vmov with the abs/negate bit forced, so a negate in the S prefix
		 * doesn't negate twice. D prefix is fine for these, and used sometimes. */
		if (js_has_s_prefix(&x86_js))
			DISABLE;
	}
	else if (optype == 5 && js_has_d_prefix(&x86_js))
	{
		/* vsat1 doesn't apply the D saturation. */
		DISABLE;
	}
	if (optype >= 16 && !js_has_no_prefix(&x86_js))
	{
		/* These apply the S and D prefixes to their last lane only, from prefix position 0.
		 * That's the whole vector for a single, so only that case is handled here. */
		if (GetVecSize(op) != V_Single)
			DISABLE;
		/* The negative ones seem to use negate flags as a prefix hack. */
		if (optype >= 24 && (x86_js.prefixS & 0x000F0000) != 0)
			DISABLE;
	}

	/* Pre-processing: Eliminate silly no-op VMOVs, common in Wipeout Pure */
	if (optype == 0 && _VS == _VD && js_has_no_prefix(&x86_js))
		return;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	canSIMD = false;
	/* Some can be SIMD'd. */
	switch (optype)
	{
	case 0: /* vmov */
	case 1: /* vabs */
	case 2: /* vneg */
		canSIMD = true;
		break;
	}

	if (canSIMD && fpr_try_map_dirty_in_vs(dregs, sz, sregs, sz))
	{
		switch (optype)
		{
		case 0: /* vmov */
			MOVAPS(fpr_VSX(dregs), fpr_VS(sregs));
			break;
		case 1: /* vabs */
			if (dregs[0] != sregs[0])
				MOVAPS(fpr_VSX(dregs), fpr_VS(sregs));
			if (RipAccessible(&noSignMask))
				ANDPS(fpr_VSX(dregs), M(&noSignMask)); /* rip accessible */
			else
			{
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&noSignMask));
				ANDPS(fpr_VSX(dregs), MatR(TEMPREG));
			}
			break;
		case 2: /* vneg */
			if (dregs[0] != sregs[0])
				MOVAPS(fpr_VSX(dregs), fpr_VS(sregs));
			if (RipAccessible(&signBitAll))
				XORPS(fpr_VSX(dregs), M(&signBitAll)); /* rip accessible */
			else
			{
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&signBitAll));
				XORPS(fpr_VSX(dregs), MatR(TEMPREG));
			}
			break;
		}
		ApplyPrefixD(dregs, sz);
		fpr_release_all();
		return;
	}

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	for (i = 0; i < n; ++i)
	{
		if (!IsOverlapSafeAllowS(dregs[i], i, n, sregs, 0, NULL))
		{
			int reg = fpr_temp_v();

			fpr_map_v(reg, MAP_NOINIT | MAP_DIRTY);
			fpr_lock_v(reg);
			tempxregs[i] = fpr_VX(reg);
		}
		else
		{
			fpr_map_v(dregs[i], dregs[i] == sregs[i] ? MAP_DIRTY : MAP_NOINIT);
			fpr_lock_v(dregs[i]);
			tempxregs[i] = fpr_VX(dregs[i]);
		}
	}

	mathFunc = MathFunc(optype);

	/* Warning: sregs[i] and tempxregs[i] may be the same reg.
	 * Helps for vmov, hurts for vrcp, etc. */
	for (i = 0; i < n; ++i)
	{
		if (mathFunc)
		{
			CallMath(mathFunc, tempxregs[i], sregs[i]);
			continue;
		}
		switch (optype)
		{
		case 0: /* vmov: d[i] = s[i] */
			/* Probably for swizzle. */
			if (!op_is_this_reg(fpr_V(sregs[i]), tempxregs[i]))
				MOVSS(tempxregs[i], fpr_V(sregs[i]));
			break;
		case 1: /* vabs: d[i] = fabsf(s[i]) */
			if (!op_is_this_reg(fpr_V(sregs[i]), tempxregs[i]))
				MOVSS(tempxregs[i], fpr_V(sregs[i]));
			if (RipAccessible(&noSignMask))
				ANDPS(tempxregs[i], M(&noSignMask)); /* rip accessible */
			else
			{
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&noSignMask));
				ANDPS(tempxregs[i], MatR(TEMPREG));
			}
			break;
		case 2: /* vneg: d[i] = -s[i] */
			if (!op_is_this_reg(fpr_V(sregs[i]), tempxregs[i]))
				MOVSS(tempxregs[i], fpr_V(sregs[i]));
			if (RipAccessible(&signBitLower))
				XORPS(tempxregs[i], M(&signBitLower)); /* rip accessible */
			else
			{
				MOV(PTRBITS, R(TEMPREG), ImmPtr(&signBitLower));
				XORPS(tempxregs[i], MatR(TEMPREG));
			}
			break;
		case 4: /* vsat0: if (s[i] < 0) d[i] = 0; else {if(s[i] > 1.0f) d[i] = 1.0f; else d[i] = s[i];} */
			if (!op_is_this_reg(fpr_V(sregs[i]), tempxregs[i]))
				MOVSS(tempxregs[i], fpr_V(sregs[i]));

			/* Zero out XMM0 if it was <= +0.0f (but skip NAN.) */
			MOVSS_ST(R(XMM0), tempxregs[i]);
			XORPS(XMM1, R(XMM1));
			CMPLESS(XMM0, R(XMM1));
			ANDNPS(XMM0, R(tempxregs[i]));

			/* Retain a NAN in XMM0 (must be second operand.) */
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&one));
			MOVSS(tempxregs[i], MatR(TEMPREG));
			MINSS(tempxregs[i], R(XMM0));
			break;
		case 5: /* vsat1: if (s[i] < -1.0f) d[i] = -1.0f; else {if(s[i] > 1.0f) d[i] = 1.0f; else d[i] = s[i];} */
			if (!op_is_this_reg(fpr_V(sregs[i]), tempxregs[i]))
				MOVSS(tempxregs[i], fpr_V(sregs[i]));

			/* Check for < -1.0f, but careful of NANs. */
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&minus_one));
			MOVSS(XMM1, MatR(TEMPREG));
			MOVSS_ST(R(XMM0), tempxregs[i]);
			CMPLESS(XMM0, R(XMM1));
			/* If it was NOT less, the three ops below do nothing.
			 * Otherwise, they replace the value with -1.0f. */
			ANDPS(XMM1, R(XMM0));
			ANDNPS(XMM0, R(tempxregs[i]));
			ORPS(XMM0, R(XMM1));

			/* Retain a NAN in XMM0 (must be second operand.) */
			MOV(PTRBITS, R(TEMPREG), ImmPtr(&one));
			MOVSS(tempxregs[i], MatR(TEMPREG));
			MINSS(tempxregs[i], R(XMM0));
			break;
		}
	}
	for (i = 0; i < n; ++i)
	{
		if (!op_is_this_reg(fpr_V(dregs[i]), tempxregs[i]))
			MOVSS_ST(fpr_V(dregs[i]), tempxregs[i]);
	}

	ApplyPrefixD(dregs, sz);

	fpr_release_all();
}

void x86_comp_Mftv(void *jit, u32 op)
{
	int imm = op & 0xFF;
	int rt = _RT;

	switch ((op >> 21) & 0x1f)
	{
	case 3: /* mfv / mfvc */
		/* rt = 0, imm = 255 appears to be used as a CPU interlock by some games. */
		if (rt != MIPS_REG_ZERO)
		{
			if (imm < 128)
			{ /* R(rt) = VI(imm); */
				fpr_simple_v(imm, 0);
				if (op_is_reg(fpr_V(imm)))
				{
					fpr_map_v(imm, 0);
					gpr_map(rt, false, true);
					MOVD_xmm_ST(gpr_R(rt), fpr_VX(imm));
				}
				else
				{
					/* Let's not bother mapping the vreg. */
					gpr_map(rt, false, true);
					MOV(32, gpr_R(rt), fpr_V(imm));
				}
			}
			else if (imm < 128 + VFPU_CTRL_MAX)
			{ /* mfvc */
				if (imm - 128 == VFPU_CTRL_CC)
				{
					if (gpr_is_imm(MIPS_REG_VFPUCC))
						gpr_set_imm(rt, gpr_get_imm(MIPS_REG_VFPUCC));
					else
					{
						gpr_lock(rt, MIPS_REG_VFPUCC, MIPS_REG_INVALID);
						gpr_map(rt, false, true);
						gpr_map(MIPS_REG_VFPUCC, true, false);
						MOV(32, gpr_R(rt), gpr_R(MIPS_REG_VFPUCC));
						gpr_unlock_all();
					}
				}
				else
				{
					/* In case we have a saved prefix. */
					x86_flush_prefixes();
					gpr_map(rt, false, true);
					MOV(32, gpr_R(rt), MIPSSTATE_VAR_ELEM32(vfpuCtrl[0], imm - 128));
				}
			}
			else
			{
				/* ERROR - maybe need to make this value too an "interlock" value? */
			}
		}
		break;

	case 7: /* mtv */
		if (imm < 128)
		{ /* VI(imm) = R(rt); */
			fpr_map_v(imm, MAP_DIRTY | MAP_NOINIT);
			/* Let's not bother mapping rt if we don't have to. */
			if (gpr_is_imm(rt) && gpr_get_imm(rt) == 0)
				XORPS(fpr_VX(imm), fpr_V(imm));
			else
			{
				gpr_kill_imm(rt, true, false);
				MOVD_xmm(fpr_VX(imm), gpr_R(rt));
			}
		}
		else if (imm < 128 + VFPU_CTRL_MAX)
		{ /* mtvc: currentMIPS->vfpuCtrl[imm - 128] = R(rt) */
			/* Only some of the bits stick: six for CC, the low 20 of a prefix, and the RNG state
			 * keeps 0x3F8 on top (cpu/vfpu/prefix_ctrl, cpu/vfpu/vrnd). Same as the IR does it. */
			u32 mask;
			u32 setBits = GetVFPUCtrlSetBits(imm - 128);
			if (imm - 128 == VFPU_CTRL_CC)
			{
				if (gpr_is_imm(rt))
					gpr_set_imm(MIPS_REG_VFPUCC, gpr_get_imm(rt) & 0x3F);
				else
				{
					gpr_lock(rt, MIPS_REG_VFPUCC, MIPS_REG_INVALID);
					gpr_map(rt, true, false);
					gpr_map(MIPS_REG_VFPUCC, false, true);
					MOV(32, gpr_R(MIPS_REG_VFPUCC), gpr_R(rt));
					AND(32, gpr_R(MIPS_REG_VFPUCC), Imm32(0x3F));
					gpr_unlock_all();
				}
			}
			else if (!GetVFPUCtrlMask(imm - 128, &mask))
			{
				/* Read-only or unknown register: nothing is written. */
			}
			else
			{
				gpr_map(rt, true, false);
				MOV(32, MIPSSTATE_VAR_ELEM32(vfpuCtrl[0], imm - 128), gpr_R(rt));
				if (mask != 0xFFFFFFFF)
					AND(32, MIPSSTATE_VAR_ELEM32(vfpuCtrl[0], imm - 128), Imm32(mask));
				if (setBits != 0)
					OR(32, MIPSSTATE_VAR_ELEM32(vfpuCtrl[0], imm - 128), Imm32(setBits));
			}

			/* TODO: Optimization if rt is Imm? */
			if (imm - 128 == VFPU_CTRL_SPREFIX)
			{
				x86_js.prefixSFlag = JIT_PREFIX_UNKNOWN;
				x86_js.blockWrotePrefixes = true;
			}
			else if (imm - 128 == VFPU_CTRL_TPREFIX)
			{
				x86_js.prefixTFlag = JIT_PREFIX_UNKNOWN;
				x86_js.blockWrotePrefixes = true;
			}
			else if (imm - 128 == VFPU_CTRL_DPREFIX)
			{
				x86_js.prefixDFlag = JIT_PREFIX_UNKNOWN;
				x86_js.blockWrotePrefixes = true;
			}
		}
		else
		{
			/* ERROR */
		}
		break;

	default:
		DISABLE;
	}
}

void x86_comp_Vmfvc(void *jit, u32 op)
{
	int vd = _VD;
	int imm = (op >> 8) & 0x7F;

	if (imm < VFPU_CTRL_MAX)
	{
		fpr_map_v(vd, MAP_DIRTY | MAP_NOINIT);
		if (imm == VFPU_CTRL_CC)
		{
			gpr_map(MIPS_REG_VFPUCC, true, false);
			MOVD_xmm(fpr_VX(vd), gpr_R(MIPS_REG_VFPUCC));
		}
		else
		{
			/* In case we have a saved prefix. */
			x86_flush_prefixes();
			MOVSS(fpr_VX(vd), MIPSSTATE_VAR_ELEM32(vfpuCtrl[0], imm));
		}
		fpr_release_all();
	}
	else
	{
		fpr_map_v(vd, MAP_DIRTY | MAP_NOINIT);
		XORPS(fpr_VX(vd), fpr_V(vd));
		fpr_release_all();
	}
}

void x86_comp_Vmtvc(void *jit, u32 op)
{
	int vs = _VS;
	int imm = op & 0x7F;

	if (imm < VFPU_CTRL_MAX)
	{
		u32 mask;
		u32 setBits = GetVFPUCtrlSetBits(imm);

		fpr_map_v(vs, 0);
		if (imm == VFPU_CTRL_CC)
		{
			gpr_map(MIPS_REG_VFPUCC, false, true);
			MOVD_xmm_ST(gpr_R(MIPS_REG_VFPUCC), fpr_VX(vs));
			AND(32, gpr_R(MIPS_REG_VFPUCC), Imm32(0x3F));
		}
		else if (GetVFPUCtrlMask(imm, &mask))
		{
			MOVSS_ST(MIPSSTATE_VAR_ELEM32(vfpuCtrl[0], imm), fpr_VX(vs));
			if (mask != 0xFFFFFFFF)
				AND(32, MIPSSTATE_VAR_ELEM32(vfpuCtrl[0], imm), Imm32(mask));
			if (setBits != 0)
				OR(32, MIPSSTATE_VAR_ELEM32(vfpuCtrl[0], imm), Imm32(setBits));
		}
		fpr_release_all();

		if (imm == VFPU_CTRL_SPREFIX)
		{
			x86_js.prefixSFlag = JIT_PREFIX_UNKNOWN;
			x86_js.blockWrotePrefixes = true;
		}
		else if (imm == VFPU_CTRL_TPREFIX)
		{
			x86_js.prefixTFlag = JIT_PREFIX_UNKNOWN;
			x86_js.blockWrotePrefixes = true;
		}
		else if (imm == VFPU_CTRL_DPREFIX)
		{
			x86_js.prefixDFlag = JIT_PREFIX_UNKNOWN;
			x86_js.blockWrotePrefixes = true;
		}
	}
}

void x86_comp_VMatrixInit(void *jit, u32 op)
{
	MatrixSize sz;
	int n, i;
	VectorSize vsz;
	u8 vecs[4];

	if (!js_has_no_prefix(&x86_js))
		DISABLE;

	sz = GetMtxSize(op);
	if (!IsWholeMatrix(_VD, sz))
		DISABLE;
	n = GetMatrixSide(sz);

	/* Not really about trying here, it will work if enabled. */
	vsz = GetVectorSize(sz);
	GetMatrixColumns(_VD, sz, vecs);
	switch ((op >> 16) & 0xF)
	{
	case 3:
		MOV(PTRBITS, R(TEMPREG), ImmPtr(&identityMatrix[0]));
		break;
	case 7:
		MOV(PTRBITS, R(TEMPREG), ImmPtr(&oneOneOneOne));
		MOVAPS(XMM0, MatR(TEMPREG));
		break;
	}

	for (i = 0; i < n; i++)
	{
		u8 vec[4];

		GetVectorRegs(vec, vsz, vecs[i]);
		fpr_map_vs(vec, vsz, MAP_NOINIT | MAP_DIRTY);
		switch ((op >> 16) & 0xF)
		{
		case 3:
			MOVAPS(fpr_VSX(vec), MDisp(TEMPREG, 16 * i));
			break;
		case 6:
			XORPS(fpr_VSX(vec), fpr_VS(vec));
			break;
		case 7:
			MOVAPS(fpr_VSX(vec), R(XMM0));
			break;
		}
	}
	fpr_release_all();
}

void x86_comp_Vmmov(void *jit, u32 op)
{
	MatrixSize sz;
	int n, i;
	VectorSize vsz;
	u8 dest[4][4];
	MatrixOverlapType overlap;
	u8 vecs[4];

	/* TODO: This probably ignores prefixes? */
	if (!js_has_no_prefix(&x86_js))
		DISABLE;

	sz = GetMtxSize(op);
	if (!IsWholeMatrix(_VS, sz) || !IsWholeMatrix(_VD, sz))
		DISABLE;
	n = GetMatrixSide(sz);

	vsz = GetVectorSize(sz);
	overlap = GetMatrixOverlap(_VD, _VS, sz);

	if (overlap == OVERLAP_NONE)
	{
		int i;

		GetMatrixColumns(_VD, sz, vecs);
		for (i = 0; i < n; ++i)
			GetVectorRegs(dest[i], vsz, vecs[i]);
	}
	else
	{
		int i;

		for (i = 0; i < n; ++i)
			fpr_temp_vs(dest[i], vsz);
	}

	GetMatrixColumns(_VS, sz, vecs);
	for (i = 0; i < n; i++)
	{
		u8 vec[4];

		GetVectorRegs(vec, vsz, vecs[i]);
		fpr_map_vs(vec, vsz, 0);
		fpr_map_vs(dest[i], vsz, MAP_NOINIT);
		MOVAPS(fpr_VSX(dest[i]), fpr_VS(vec));
		/* Not all: the temps are still needed. */
		fpr_release_v_regs(vec, vsz);
		fpr_release_v_regs(dest[i], vsz);
	}

	if (overlap != OVERLAP_NONE)
	{
		int i;

		/* Okay, move from the temps to VD now. */
		GetMatrixColumns(_VD, sz, vecs);
		for (i = 0; i < n; i++)
		{
			u8 vec[4];

			GetVectorRegs(vec, vsz, vecs[i]);
			fpr_map_vs(vec, vsz, MAP_NOINIT);
			fpr_map_vs(dest[i], vsz, 0);
			MOVAPS(fpr_VSX(vec), fpr_VS(dest[i]));
			fpr_release_v_regs(vec, vsz);
			fpr_release_v_regs(dest[i], vsz);
		}
	}

	fpr_release_all();
}

void x86_comp_VScl(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 dregs[4];
	u8 scale;
	X64Reg tempxregs[4];

	/* The T prefix is applied oddly here, the interpreter knows how. */
	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&x86_js))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(&scale, V_Single, _VT);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	if (fpr_try_map_dirty_in_in_vs(dregs, sz, sregs, sz, &scale, V_Single))
	{
		MOVSS(XMM0, fpr_VS(&scale));
		if (sz != V_Single)
			SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(0, 0, 0, 0));
		if (dregs[0] != sregs[0])
			MOVAPS(fpr_VSX(dregs), fpr_VS(sregs));
		MULPS(fpr_VSX(dregs), R(XMM0));
		ApplyPrefixD(dregs, sz);
		fpr_release_all();
		return;
	}

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(&scale, V_Single, 0);
	fpr_simple_v_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	/* Move to XMM0 early, so we don't have to worry about overlap with scale. */
	MOVSS(XMM0, fpr_V(scale));

	for (i = 0; i < n; ++i)
	{
		if (dregs[i] != scale || !IsOverlapSafeAllowS(dregs[i], i, n, sregs, 0, NULL))
		{
			int reg = fpr_temp_v();

			fpr_map_v(reg, MAP_NOINIT | MAP_DIRTY);
			fpr_lock_v(reg);
			tempxregs[i] = fpr_VX(reg);
		}
		else
		{
			fpr_map_v(dregs[i], dregs[i] == sregs[i] ? MAP_DIRTY : MAP_NOINIT);
			fpr_lock_v(dregs[i]);
			tempxregs[i] = fpr_VX(dregs[i]);
		}
	}
	for (i = 0; i < n; ++i)
	{
		if (!op_is_this_reg(fpr_V(sregs[i]), tempxregs[i]))
			MOVSS(tempxregs[i], fpr_V(sregs[i]));
		MULSS(tempxregs[i], R(XMM0));
	}
	for (i = 0; i < n; ++i)
	{
		if (!op_is_this_reg(fpr_V(dregs[i]), tempxregs[i]))
			MOVSS_ST(fpr_V(dregs[i]), tempxregs[i]);
	}
	ApplyPrefixD(dregs, sz);

	fpr_release_all();
}

static void TransposeInPlace(u8 col[4][4])
{
	MOVAPS(XMM0, fpr_VS(col[0]));
	UNPCKLPS(fpr_VSX(col[0]), fpr_VS(col[2]));
	UNPCKHPS(XMM0, fpr_VS(col[2]));

	MOVAPS(fpr_VSX(col[2]), fpr_VS(col[1]));
	UNPCKLPS(fpr_VSX(col[1]), fpr_VS(col[3]));
	UNPCKHPS(fpr_VSX(col[2]), fpr_VS(col[3]));

	MOVAPS(fpr_VSX(col[3]), fpr_VS(col[0]));
	UNPCKLPS(fpr_VSX(col[0]), fpr_VS(col[1]));
	UNPCKHPS(fpr_VSX(col[3]), fpr_VS(col[1]));

	MOVAPS(fpr_VSX(col[1]), R(XMM0));
	UNPCKLPS(fpr_VSX(col[1]), fpr_VS(col[2]));
	UNPCKHPS(XMM0, fpr_VS(col[2]));

	MOVAPS(fpr_VSX(col[2]), fpr_VS(col[1]));
	MOVAPS(fpr_VSX(col[1]), fpr_VS(col[3]));
	MOVAPS(fpr_VSX(col[3]), R(XMM0));
}

void x86_comp_Vmmul(void *jit, u32 op)
{
	MatrixSize sz;
	VectorSize vsz;
	int n;
	MatrixOverlapType soverlap, toverlap, stoverlap;
	u8 sregs[16];
	u8 tregs[16];
	u8 dregs[16];
	bool overlap;

	if (!js_has_no_prefix(&x86_js))
		DISABLE;

	if (psp_compat_flags()->MoreAccurateVMMUL)
	{
		/* Fall back to interpreter, which has the accurate implementation.
		 * Later we might do something more optimized here. */
		DISABLE;
	}

	sz = GetMtxSize(op);
	if (!IsWholeMatrix(_VS, sz) || !IsWholeMatrix(_VD, sz) || !IsWholeMatrix(_VT, sz))
		DISABLE;
	vsz = GetVectorSize(sz);
	n = GetMatrixSide(sz);

	soverlap = GetMatrixOverlap(_VS, _VD, sz);
	toverlap = GetMatrixOverlap(_VT, _VD, sz);
	/* If these overlap, we won't be able to map T as singles. */
	stoverlap = GetMatrixOverlap(_VS, _VT, sz);

	if (!soverlap && !toverlap && !stoverlap)
	{
		u8 scols[4], dcols[4], tregs[16];

		int vs = _VS;
		int vd = _VD;
		int vt = _VT;

		bool transposeDest = false;
		bool transposeS = false;
		int i;
		u8 scol[4][4];

		if ((vd & 0x20) && sz == M_4x4)
		{
			vd ^= 0x20;
			transposeDest = true;
		}

		/* Our algorithm needs a transposed S (which is the usual). */
		if (!(vs & 0x20) && sz == M_4x4)
		{
			vs ^= 0x20;
			transposeS = true;
		}

		/* The T matrix we will address individually. */
		GetMatrixColumns(vd, sz, dcols);
		GetMatrixRows(vs, sz, scols);
		memset(tregs, 255, sizeof(tregs));
		GetMatrixRegs(tregs, sz, vt);
		for (i = 0; i < 16; i++)
		{
			if (tregs[i] != 255)
				fpr_store_v(tregs[i]);
		}

		/* Map all of S's columns into registers. */
		for (i = 0; i < n; i++)
		{
			if (transposeS)
				fpr_store_v(scols[i]);
			GetVectorRegs(scol[i], vsz, scols[i]);
			fpr_map_vs(scol[i], vsz, 0);
		}

		/* Shorter than manually stuffing the registers. But it feels like ther'es room for optimization here... */

		/* Some games pass in S as an E matrix (transposed). Let's just transpose the data before we do the multiplication instead.
		 * This is shorter than trying to combine a discontinous matrix with lots of shufps. */
		if (transposeS)
			TransposeInPlace(scol);

		/* Now, work our way through the matrix, loading things as we go.
		 * TODO: With more temp registers, can generate much more efficient code. */
		for (i = 0; i < n; i++)
		{
			int j;
			u8 dcol[4];

			MOVSS(XMM1, fpr_V(tregs[4 * i])); /* TODO: AVX broadcastss to replace this and the SHUFPS */
			MOVSS(XMM0, fpr_V(tregs[4 * i + 1]));
			SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(0, 0, 0, 0));
			SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(0, 0, 0, 0));
			MULPS(XMM1, fpr_VS(scol[0]));
			MULPS(XMM0, fpr_VS(scol[1]));
			ADDPS(XMM1, R(XMM0));
			for (j = 2; j < n; j++)
			{
				MOVSS(XMM0, fpr_V(tregs[4 * i + j]));
				SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(0, 0, 0, 0));
				MULPS(XMM0, fpr_VS(scol[j]));
				ADDPS(XMM1, R(XMM0));
			}
			/* Map the D column. */
			GetVectorRegs(dcol, vsz, dcols[i]);
#if !PPSSPP_ARCH(AMD64)
			fpr_map_vs(dcol, vsz, MAP_DIRTY | MAP_NOINIT | MAP_NOLOCK);
#else
			fpr_map_vs(dcol, vsz, MAP_DIRTY | MAP_NOINIT);
#endif
			MOVAPS_ST(fpr_VS(dcol), XMM1);
		}
		if (transposeS)
		{
			int i;

			for (i = 0; i < n; i++)
				fpr_discard_vs(scols[i]);
		}

#if !PPSSPP_ARCH(AMD64)
		fpr_release_all();
#endif
		if (transposeDest)
		{
			u8 dcol[4][4];
			int i;

			for (i = 0; i < n; i++)
			{
				GetVectorRegs(dcol[i], vsz, dcols[i]);
				fpr_map_vs(dcol[i], vsz, MAP_DIRTY);
			}
			TransposeInPlace(dcol);
		}
		fpr_release_all();
		return;
	}

	GetMatrixRegs(sregs, sz, _VS);
	GetMatrixRegs(tregs, sz, _VT);
	GetMatrixRegs(dregs, sz, _VD);

	/* Flush SIMD. */
	fpr_simple_m_regs(sregs, sz, 0);
	fpr_simple_m_regs(tregs, sz, 0);
	fpr_simple_m_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	/* Rough overlap check. */
	overlap = false;
	if (GetMtx(_VS) == GetMtx(_VD) || GetMtx(_VT) == GetMtx(_VD))
	{
		/* Potential overlap (guaranteed for 3x3 or more). */
		overlap = true;
	}

	if (overlap)
	{
		u8 tempregs[16];
		int a;

		for (a = 0; a < n; a++)
		{
			int b;

			for (b = 0; b < n; b++)
			{
				int c;
				u8 temp;

				MOVSS(XMM0, fpr_V(sregs[b * 4]));
				MULSS(XMM0, fpr_V(tregs[a * 4]));
				for (c = 1; c < n; c++)
				{
					MOVSS(XMM1, fpr_V(sregs[b * 4 + c]));
					MULSS(XMM1, fpr_V(tregs[a * 4 + c]));
					ADDSS(XMM0, R(XMM1));
				}
				temp = (u8)fpr_temp_v();
				fpr_map_v(temp, MAP_NOINIT | MAP_DIRTY);
				MOVSS(fpr_VX(temp), R(XMM0));
				fpr_store_v(temp);
				tempregs[a * 4 + b] = temp;
			}
		}
		for (a = 0; a < n; a++)
		{
			int b;

			for (b = 0; b < n; b++)
			{
				u8 temp = tempregs[a * 4 + b];

				fpr_map_v(temp, 0);
				MOVSS_ST(fpr_V(dregs[a * 4 + b]), fpr_VX(temp));
			}
		}
	}
	else
	{
		int a;

		for (a = 0; a < n; a++)
		{
			int b;

			for (b = 0; b < n; b++)
			{
				int c;

				MOVSS(XMM0, fpr_V(sregs[b * 4]));
				MULSS(XMM0, fpr_V(tregs[a * 4]));
				for (c = 1; c < n; c++)
				{
					MOVSS(XMM1, fpr_V(sregs[b * 4 + c]));
					MULSS(XMM1, fpr_V(tregs[a * 4 + c]));
					ADDSS(XMM0, R(XMM1));
				}
				MOVSS_ST(fpr_V(dregs[a * 4 + b]), XMM0);
			}
		}
	}
	fpr_release_all();
}

void x86_comp_Vmscl(void *jit, u32 op)
{
	MatrixSize sz;
	int n, a;
	u8 sregs[16];
	u8 dregs[16];
	u8 scale;
	u8 tempregs[16];

	/* TODO: This op probably ignores prefixes? */
	if (!js_has_no_prefix(&x86_js))
		DISABLE;

	sz = GetMtxSize(op);
	if (!IsWholeMatrix(_VS, sz) || !IsWholeMatrix(_VD, sz))
		DISABLE;
	n = GetMatrixSide(sz);

	GetMatrixRegs(sregs, sz, _VS);
	GetVectorRegs(&scale, V_Single, _VT);
	GetMatrixRegs(dregs, sz, _VD);

	/* Flush SIMD. */
	fpr_simple_m_regs(sregs, sz, 0);
	fpr_simple_v_regs(&scale, V_Single, 0);
	fpr_simple_m_regs(dregs, sz, MAP_NOINIT | MAP_DIRTY);

	/* Move to XMM0 early, so we don't have to worry about overlap with scale. */
	MOVSS(XMM0, fpr_V(scale));

	/* TODO: test overlap, optimize. */
	for (a = 0; a < n; a++)
	{
		int b;

		for (b = 0; b < n; b++)
		{
			u8 temp = (u8)fpr_temp_v();

			fpr_map_v(temp, MAP_NOINIT | MAP_DIRTY);
			MOVSS(fpr_VX(temp), fpr_V(sregs[a * 4 + b]));
			MULSS(fpr_VX(temp), R(XMM0));
			fpr_store_v(temp);
			tempregs[a * 4 + b] = temp;
		}
	}
	for (a = 0; a < n; a++)
	{
		int b;

		for (b = 0; b < n; b++)
		{
			u8 temp = tempregs[a * 4 + b];

			fpr_map_v(temp, 0);
			MOVSS_ST(fpr_V(dregs[a * 4 + b]), fpr_VX(temp));
		}
	}

	fpr_release_all();
}

static void FlushConflictingTRegs(const u8 regs[4], u8 tregs[4], int n)
{
	int i;

	for (i = 0; i < n; ++i)
	{
		int j;

		for (j = 0; j < n; ++j)
		{
			if (regs[i] != tregs[j])
				continue;

			/* They match.  Let's replace this treg with a temp reg.
			 * Note that it will spill if there's contention, unfortunately... */
			tregs[j] = fpr_temp_v();
			fpr_map_v(tregs[j], MAP_NOINIT);
			MOVSS(fpr_VX(tregs[j]), fpr_V(regs[i]));
		}
	}
}

void x86_comp_Vtfm(void *jit, u32 op)
{
	VectorSize sz;
	MatrixSize msz;
	int n, ins, vs, vd, vt, i, j;
	bool homogenous;
	u8 scols[4];
	u8 dcol[4];
	u8 tregs[4];
	u8 scol[4][4];

	/* TODO: This probably ignores prefixes?  Or maybe uses D?
	 * Vertex transform, "weird prefixes" per the IR frontend, which hands them to the interpreter too. */
	if (!js_has_no_prefix(&x86_js))
		DISABLE;

	sz = GetVecSize(op);
	msz = GetMtxSize(op);
	n = GetNumVectorElements(sz);
	ins = (op >> 23) & 7;

	homogenous = false;
	if (n == ins)
	{
		n++;
		sz = (VectorSize)((int)sz + 1);
		msz = (MatrixSize)((int)msz + 1);
		homogenous = true;
	}
	/* Otherwise, n should already be ins + 1. */
	else if (n != ins + 1)
		DISABLE;
	if (ins > 3 || !IsWholeMatrix(_VS, msz))
		DISABLE;

	vs = _VS;
	vd = _VD;
	vt = _VT; /* vector! */

	/* The T matrix we will address individually. */
	GetVectorRegs(dcol, sz, vd);
	GetMatrixRows(vs, msz, scols);
	GetVectorRegs(tregs, sz, vt);
	for (i = 0; i < n; i++)
		fpr_store_v(tregs[i]);

	/* We need the T regs in individual regs, but they could overlap with S regs.
	 * If that happens, we copy the T reg to a temp. */

	/* Map all of S's columns into registers. */
	for (i = 0; i < n; i++)
	{
		GetVectorRegs(scol[i], sz, scols[i]);
		FlushConflictingTRegs(scol[i], tregs, n);
		fpr_map_vs(scol[i], sz, 0);
	}

	/* Now, work our way through the matrix, loading things as we go.
	 * TODO: With more temp registers, can generate much more efficient code. */
	MOVSS(XMM1, fpr_V(tregs[0])); /* TODO: AVX broadcastss to replace this and the SHUFPS (but take care of temps, unless we force store them.) */
	SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(0, 0, 0, 0));
	MULPS(XMM1, fpr_VS(scol[0]));
	for (j = 1; j < n; j++)
	{
		if (!homogenous || j != n - 1)
		{
			MOVSS(XMM0, fpr_V(tregs[j]));
			SHUFPS(XMM0, R(XMM0), _MM_SHUFFLE(0, 0, 0, 0));
			MULPS(XMM0, fpr_VS(scol[j]));
			ADDPS(XMM1, R(XMM0));
		}
		else
			ADDPS(XMM1, fpr_VS(scol[j]));
	}
	/* Map the D column.  Release first in case of overlap. */
	for (i = 0; i < n; i++)
		fpr_release_v_regs(scol[i], sz);
	fpr_map_vs(dcol, sz, MAP_DIRTY | MAP_NOINIT);
	MOVAPS_ST(fpr_VS(dcol), XMM1);
	fpr_release_all();
}

void x86_comp_VCrs(void *jit, u32 op)
{
	DISABLE;
}

void x86_comp_VDet(void *jit, u32 op)
{
	DISABLE;
}

/* The goal is to map (reversed byte order for clarity):
 * 000000AA 000000BB 000000CC 000000DD -> AABBCCDD */
static ALIGNED16_CONST(s8, vi2xc_shuffle[16]) = { 3, 7, 11, 15, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1, -1 };
/* 0000AAAA 0000BBBB 0000CCCC 0000DDDD -> AAAABBBB CCCCDDDD */
static ALIGNED16_CONST(s8, vi2xs_shuffle[16]) = { 2, 3, 6, 7, 10, 11, 14, 15, -1, -1, -1, -1, -1, -1, -1, -1 };

void x86_comp_Vi2x(void *jit, u32 op)
{
	int bits;
	bool unsignedOp;
	VectorSize sz, outsize;
	u8 sregs[4];
	u8 dregs[4];
	X64Reg dst0;

	if (js_has_unknown_prefix(&x86_js) || js_has_s_prefix(&x86_js))
		DISABLE;

	bits = ((op >> 16) & 2) == 0 ? 8 : 16; /* vi2uc/vi2c (0/1), vi2us/vi2s (2/3) */
	unsignedOp = ((op >> 16) & 1) == 0; /* vi2uc (0), vi2us (2) */

	/* These instructions pack pairs or quads of integers into 32 bits.
	 * The unsigned (u) versions skip the sign bit when packing. */

	sz = GetVecSize(op);
	if (bits == 8)
	{
		outsize = V_Single;
		if (sz != V_Quad)
			DISABLE;
	}
	else
	{
		switch (sz)
		{
		case V_Pair:
			outsize = V_Single;
			break;
		case V_Quad:
			outsize = V_Pair;
			break;
		default:
			DISABLE;
		}
	}

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, outsize, _VD);

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(dregs, outsize, MAP_NOINIT | MAP_DIRTY);

	/* First, let's assemble the sregs into lanes of a single xmm reg.
	 * For quad inputs, we need somewhere for the bottom regs.  Ideally dregs[0]. */
	dst0 = XMM0;
	if (sz == V_Quad)
	{
		int vreg = dregs[0];

		if (!IsOverlapSafeAllowS(dregs[0], 0, 4, sregs, 0, NULL))
		{
			/* Will be discarded on release. */
			vreg = fpr_temp_v();
		}
		fpr_map_v(vreg, vreg == sregs[0] ? MAP_DIRTY : MAP_NOINIT);
		fpr_lock_v(vreg);
		dst0 = fpr_VX(vreg);
	}
	else
	{
		/* Pair, let's check if we should use dregs[0] directly.  No temp needed. */
		int vreg = dregs[0];

		if (IsOverlapSafeAllowS(dregs[0], 0, 2, sregs, 0, NULL))
		{
			fpr_map_v(vreg, vreg == sregs[0] ? MAP_DIRTY : MAP_NOINIT);
			fpr_lock_v(vreg);
			dst0 = fpr_VX(vreg);
		}
	}

	if (!op_is_this_reg(fpr_V(sregs[0]), dst0))
		MOVSS(dst0, fpr_V(sregs[0]));
	MOVSS(XMM1, fpr_V(sregs[1]));
	/* With this, we have the lower half in dst0. */
	PUNPCKLDQ(dst0, R(XMM1));
	if (sz == V_Quad)
	{
		MOVSS(XMM0, fpr_V(sregs[2]));
		MOVSS(XMM1, fpr_V(sregs[3]));
		PUNPCKLDQ(XMM0, R(XMM1));
		/* Now we need to combine XMM0 into dst0. */
		PUNPCKLQDQ(dst0, R(XMM0));
	}
	else
	{
		/* Otherwise, we need to zero out the top 2.
		 * We expect XMM1 to be zero below. */
		PXOR(XMM1, R(XMM1));
		PUNPCKLQDQ(dst0, R(XMM1));
	}

	/* For "u" type ops, we clamp to zero and shift off the sign bit first. */
	if (unsignedOp)
	{
		if (cpu_info.bSSE4_1)
		{
			if (sz == V_Quad)
			{
				/* Zeroed in the other case above. */
				PXOR(XMM1, R(XMM1));
			}
			PMAXSD(dst0, R(XMM1));
			PSLLD_I(dst0, 1);
		}
		else
		{
			/* Get a mask of the sign bit in dst0, then and in the values.  This clamps to 0. */
			MOVDQA(XMM1, R(dst0));
			PSRAD_I(dst0, 31);
			PSLLD_I(XMM1, 1);
			PANDN(dst0, R(XMM1));
		}
	}

	/* At this point, everything is aligned in the high bits of our lanes. */
	if (cpu_info.bSSSE3)
	{
		if (RipAccessible(vi2xc_shuffle))
			PSHUFB(dst0, bits == 8 ? M(vi2xc_shuffle) : M(vi2xs_shuffle)); /* rip accessible */
		else
		{
			MOV(PTRBITS, R(TEMPREG), bits == 8 ? ImmPtr(vi2xc_shuffle) : ImmPtr(vi2xs_shuffle));
			PSHUFB(dst0, MatR(TEMPREG));
		}
	}
	else
	{
		/* Let's *arithmetically* shift in the sign so we can use saturating packs. */
		PSRAD_I(dst0, 32 - bits);
		/* XMM1 used for the high part just so there's no dependency.  It contains garbage or 0. */
		PACKSSDW(dst0, R(XMM1));
		if (bits == 8)
			PACKSSWB(dst0, R(XMM1));
	}

	if (!op_is_this_reg(fpr_V(dregs[0]), dst0))
		MOVSS_ST(fpr_V(dregs[0]), dst0);
	if (outsize == V_Pair)
	{
		fpr_map_v(dregs[1], MAP_NOINIT | MAP_DIRTY);
		MOVDQA_ST(fpr_V(dregs[1]), dst0);
		/* Shift out the lower result to get the result we want. */
		PSRLDQ_I(fpr_VX(dregs[1]), 4);
	}

	ApplyPrefixD(dregs, outsize);
	fpr_release_all();
}

/* vavg multiplies each before it adds them up. */
static ALIGNED16_CONST(float, vavg_table[4][4]) =
{
	{ 1.0f, 1.0f, 1.0f, 1.0f },
	{ 1.0f / 2.0f, 1.0f / 2.0f, 1.0f / 2.0f, 1.0f / 2.0f },
	{ 1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f, 1.0f / 3.0f },
	{ 1.0f / 4.0f, 1.0f / 4.0f, 1.0f / 4.0f, 1.0f / 4.0f }
};

void x86_comp_Vhoriz(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 dregs[1];
	X64Reg reg;
	bool average;

	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&x86_js))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	average = ((op >> 16) & 31) == 7;
	/* Constants past the size are added too. */
	if (((x86_js.prefixS >> 12) & 15) >> n)
		DISABLE;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, V_Single, _VD);
	if (fpr_try_map_dirty_in_vs(dregs, V_Single, sregs, sz))
	{
		if (cpu_info.bSSE4_1)
		{
			MOV(PTRBITS, R(TEMPREG), ImmPtr(average ? vavg_table[n - 1] : oneOneOneOne));
			switch (sz)
			{
			case V_Pair:
				MOVAPS(XMM0, fpr_VS(sregs));
				DPPS(XMM0, MatR(TEMPREG), 0x31);
				MOVAPS(fpr_VSX(dregs), R(XMM0));
				break;
			case V_Triple:
				MOVAPS(XMM0, fpr_VS(sregs));
				DPPS(XMM0, MatR(TEMPREG), 0x71);
				MOVAPS(fpr_VSX(dregs), R(XMM0));
				break;
			case V_Quad:
				XORPS(XMM1, R(XMM1));
				MOVAPS(XMM0, fpr_VS(sregs));
				DPPS(XMM0, MatR(TEMPREG), 0xF1);
				/* In every other case, +0.0 is selected by the mask and added.
				 * But, here we need to manually add it to the result. */
				ADDPS(XMM0, R(XMM1));
				MOVAPS(fpr_VSX(dregs), R(XMM0));
				break;
			default:
				DISABLE;
			}
		}
		else
		{
			if (average)
				MOV(PTRBITS, R(TEMPREG), ImmPtr(vavg_table[n - 1]));
			switch (sz)
			{
			case V_Pair:
				XORPS(XMM1, R(XMM1));
				MOVAPS(XMM0, fpr_VS(sregs));
				if (average)
					MULPS(XMM0, MatR(TEMPREG));
				ADDPS(XMM1, R(XMM0));
				SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(3, 2, 1, 1));
				ADDPS(XMM0, R(XMM1));
				MOVAPS(fpr_VSX(dregs), R(XMM0));
				break;
			case V_Triple:
				XORPS(XMM1, R(XMM1));
				MOVAPS(XMM0, fpr_VS(sregs));
				if (average)
					MULPS(XMM0, MatR(TEMPREG));
				ADDPS(XMM1, R(XMM0));
				SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(3, 2, 1, 1));
				ADDPS(XMM0, R(XMM1));
				SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(3, 2, 1, 2));
				ADDPS(XMM0, R(XMM1));
				MOVAPS(fpr_VSX(dregs), R(XMM0));
				break;
			case V_Quad:
				XORPS(XMM1, R(XMM1));
				MOVAPS(XMM0, fpr_VS(sregs));
				if (average)
					MULPS(XMM0, MatR(TEMPREG));
				/* This flips the sign of any -0.000. */
				ADDPS(XMM0, R(XMM1));
				MOVHLPS(XMM1, XMM0);
				ADDPS(XMM0, R(XMM1));
				MOVAPS(XMM1, R(XMM0));
				SHUFPS(XMM1, R(XMM1), _MM_SHUFFLE(1, 1, 1, 1));
				ADDPS(XMM0, R(XMM1));
				MOVAPS(fpr_VSX(dregs), R(XMM0));
				break;
			default:
				DISABLE;
			}
		}
		ApplyPrefixD(dregs, V_Single);
		fpr_release_all();
		return;
	}

	/* Flush SIMD. */
	fpr_simple_v_regs(sregs, sz, 0);
	fpr_simple_v_regs(dregs, V_Single, MAP_NOINIT | MAP_DIRTY);

	reg = XMM0;
	if (IsOverlapSafe(dregs[0], 0, n, sregs, 0, NULL))
	{
		fpr_map_v(dregs[0], dregs[0] == sregs[0] ? MAP_DIRTY : MAP_NOINIT);
		fpr_lock_v(dregs[0]);
		reg = fpr_VX(dregs[0]);
	}

	/* We have to start at +0.000 in case any values are -0.000. */
	XORPS(reg, R(reg));
	if (average)
		MOV(PTRBITS, R(TEMPREG), ImmPtr(vavg_table[n - 1]));
	for (i = 0; i < n; ++i)
	{
		if (average)
		{
			MOVSS(XMM1, fpr_V(sregs[i]));
			MULSS(XMM1, MatR(TEMPREG));
			ADDSS(reg, R(XMM1));
		}
		else
			ADDSS(reg, fpr_V(sregs[i]));
	}

	if (reg == XMM0)
		MOVSS_ST(fpr_V(dregs[0]), XMM0);

	ApplyPrefixD(dregs, V_Single);
	fpr_release_all();
}

void x86_comp_Viim(void *jit, u32 op)
{
	u8 dreg;
	s32 imm;

	if (js_has_unknown_prefix(&x86_js))
		DISABLE;

	GetVectorRegsPrefixD(&dreg, V_Single, _VT);

	/* Flush SIMD. */
	fpr_simple_v_regs(&dreg, V_Single, MAP_NOINIT | MAP_DIRTY);

	imm = (s16)(op & 0xFFFF);
	MOV(32, R(TEMPREG), Imm32(float_to_bits((float)imm)));
	fpr_map_v(dreg, MAP_DIRTY | MAP_NOINIT);
	MOVD_xmm(fpr_VX(dreg), R(TEMPREG));

	ApplyPrefixD(&dreg, V_Single);
	fpr_release_all();
}

void x86_comp_Vfim(void *jit, u32 op)
{
	u8 dreg;

	if (js_has_unknown_prefix(&x86_js))
		DISABLE;

	GetVectorRegsPrefixD(&dreg, V_Single, _VT);

	/* Flush SIMD. */
	fpr_simple_v_regs(&dreg, V_Single, MAP_NOINIT | MAP_DIRTY);

	MOV(32, R(TEMPREG), Imm32(float_to_bits(Float16ToFloat32((u16)(op & 0xFFFF)))));
	fpr_map_v(dreg, MAP_DIRTY | MAP_NOINIT);
	MOVD_xmm(fpr_VX(dreg), R(TEMPREG));

	ApplyPrefixD(&dreg, V_Single);
	fpr_release_all();
}

static void CompVrotShuffle(u8 *dregs, int imm, int n, bool negSin)
{
	char what[4] = { '0', '0', '0', '0' };
	int i;

	if (((imm >> 2) & 3) == (imm & 3))
	{
		int i;

		for (i = 0; i < 4; i++)
			what[i] = 'S';
	}
	what[(imm >> 2) & 3] = 'S';
	what[imm & 3] = 'C';

	/* TODO: shufps SIMD version */

	for (i = 0; i < n; i++)
	{
		fpr_map_v(dregs[i], MAP_DIRTY | MAP_NOINIT);
		switch (what[i])
		{
		case 'C': MOVSS_ST(fpr_V(dregs[i]), XMM1); break;
		case 'S':
			MOVSS_ST(fpr_V(dregs[i]), XMM0);
			if (negSin)
			{
				if (RipAccessible(&signBitLower))
					XORPS(fpr_VX(dregs[i]), M(&signBitLower)); /* rip accessible */
				else
				{
					MOV(PTRBITS, R(TEMPREG), ImmPtr(&signBitLower));
					XORPS(fpr_VX(dregs[i]), MatR(TEMPREG));
				}
			}
			break;
		case '0':
		{
			XORPS(fpr_VX(dregs[i]), fpr_V(dregs[i]));
			break;
		}
		default:
			ERROR_LOG(LOG_JIT, "Bad what in vrot");
			break;
		}
	}
}

/* Very heavily used by FF:CC */
void x86_comp_VRot(void *jit, u32 op)
{
	int vd, vs, n, vd2, imm2, i, imm;
	VectorSize sz;
	u8 dregs[4];
	u8 dregs2[4];
	u32 nextOp;
	u8 sreg;
	bool negSin1;

	/* The prefixes apply to the sine but never to the cosine; leave that to the interpreter. */
	if (!js_has_no_prefix(&x86_js))
		DISABLE;

	vd = _VD;
	vs = _VS;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	nextOp = mips_instruction_at(x86_js.compilerPC + 4, false);
	vd2 = -1;
	imm2 = -1;
	if ((nextOp >> 26) == 60 && ((nextOp >> 21) & 0x1F) == 29 && _VS == MIPS_GET_VS(nextOp))
	{
		/* Pair of vrot with the same angle argument. Let's join them (can share sin/cos results). */
		vd2 = MIPS_GET_VD(nextOp);
		imm2 = (nextOp >> 16) & 0x1f;
		/* NOTICE_LOG(LOG_JIT, "Joint VFPU at %08x", x86_js.blockStart); */
	}

	GetVectorRegs(dregs, sz, vd);
	if (vd2 >= 0)
		GetVectorRegs(dregs2, sz, vd2);
	GetVectorRegs(&sreg, V_Single, vs);
	/* With the angle in a destination lane, the cosine is taken of what was written there.
	 * The assembler refuses that, so leave it to the interpreter, and don't pair such a vrot. */
	for (i = 0; i < n; i++)
	{
		if (dregs[i] == sreg)
			DISABLE;
		if (vd2 >= 0 && dregs2[i] == sreg)
			vd2 = -1;
	}

	/* Flush SIMD. */
	fpr_simple_v_regs(&sreg, V_Single, 0);

	imm = (op >> 16) & 0x1f;

	negSin1 = (imm & 0x10) ? true : false;

#if PPSSPP_ARCH(AMD64)
#ifdef _WIN32
	LEA(64, RDX, MIPSSTATE_VAR(sincostemp));
#else
	LEA(64, RDI, MIPSSTATE_VAR(sincostemp));
#endif
	MOVSS(XMM0, fpr_V(sreg));
	x86_call_leaf(negSin1 ? FN(SinCosNegSin) : FN(SinCos));
#else
	gpr_flush();
	fpr_flush();

	/* Sigh, passing floats with cdecl isn't pretty, ends up on the stack. */
	ABI_CallFunctionAC(negSin1 ? FN(SinCosNegSin) : FN(SinCos), fpr_V(sreg), (uintptr_t)currentMIPS->sincostemp);
#endif

	MOVSS(XMM0, MIPSSTATE_VAR(sincostemp[0]));
	MOVSS(XMM1, MIPSSTATE_VAR(sincostemp[1]));

	CompVrotShuffle(dregs, imm, n, false);
	if (vd2 != -1)
	{
		/* If the negsin setting differs between the two joint invocations, we need to flip the second one. */
		bool negSin2 = (imm2 & 0x10) ? true : false;

		CompVrotShuffle(dregs2, imm2, n, negSin1 != negSin2);
		x86_eat_instruction(nextOp);
	}
	fpr_release_all();
}

void x86_comp_ColorConv(void *jit, u32 op)
{
	if (js_has_unknown_prefix(&x86_js) || !IsPrefixWithinSize(x86_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&x86_js))
		DISABLE;

	DISABLE;
}

#endif
