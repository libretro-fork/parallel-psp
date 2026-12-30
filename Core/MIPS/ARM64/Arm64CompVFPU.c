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

#include <float.h>
#include <string.h>
#include "Common/LogC.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/MIPS/ARM64/Arm64Jit.h"
#include "Core/MIPS/ARM64/Arm64RegCache.h"
#include "Core/MIPS/ARM64/Arm64RegCacheFPU.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MemMapC.h"

#define DISABLE \
	{ \
		fpr_release_locks(); \
		COMP_GENERIC(op); \
		return; \
	}

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)

/* Where the results of n lanes go for now: temporaries if they would overwrite what another lane still reads */
static void choose_temps(u8 *temps, const u8 *dregs, const u8 *sregs, const u8 *tregs, int n)
{
	int i;

	for (i = 0; i < n; i++)
		temps[i] = IsOverlapSafe(dregs[i], i, n, sregs, tregs ? n : 0, tregs) ? dregs[i] : (u8)fpr_temp_V();
}

static void write_back(const u8 *dregs, const u8 *temps, int n)
{
	int i;

	for (i = 0; i < n; i++)
	{
		if (dregs[i] != temps[i])
		{
			fpr_map_dirty_in_V(dregs[i], temps[i], true);
			FMOV(fpr_V(dregs[i]), fpr_V(temps[i]));
		}
	}
}

void arm64_comp_VPFX(void *jit, u32 op)
{
	int data = op & 0xFFFFF;
	int regnum = (op >> 24) & 3;

	switch (regnum)
	{
	case 0: /* S */
		arm64_js.prefixS = data;
		arm64_js.prefixSFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	case 1: /* T */
		arm64_js.prefixT = data;
		arm64_js.prefixTFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	case 2: /* D */
		arm64_js.prefixD = data & 0x00000FFF;
		arm64_js.prefixDFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	default:
		ERROR_LOG(LOG_CPU, "VPFX - bad regnum %i : data=%08x", regnum, data);
		break;
	}
}

static void ApplyPrefixST(u8 *vregs, u32 prefix, VectorSize sz)
{
	static const float constantArray[8] = { 0.f, 1.f, 2.f, 0.5f, 3.f, 1.f / 3.f, 0.25f, 1.f / 6.f };
	int n;
	u8 origV[4];
	int i;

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
		vregs[i] = fpr_temp_V();
		if (!constants)
		{
			fpr_map_dirty_in_V(vregs[i], origV[regnum], true);
			fpr_spill_lock_V(vregs[i]);

			if (abs)
			{
				FABS(fpr_V(vregs[i]), fpr_V(origV[regnum]));
				if (negate)
					FNEG(fpr_V(vregs[i]), fpr_V(vregs[i]));
			}
			else
			{
				if (negate)
					FNEG(fpr_V(vregs[i]), fpr_V(origV[regnum]));
				else
					FMOV(fpr_V(vregs[i]), fpr_V(origV[regnum]));
			}
		}
		else
		{
			fpr_map_V(vregs[i], MAP_NOINIT);
			fpr_spill_lock_V(vregs[i]);
			MOVI2F(fpr_V(vregs[i]), constantArray[regnum + (abs << 2)], SCRATCH1, (bool)negate);
		}
	}
}

static void GetVectorRegsPrefixS(u8 *regs, VectorSize sz, int vectorReg)
{
	GetVectorRegs(regs, sz, vectorReg);
	ApplyPrefixST(regs, arm64_js.prefixS, sz);
}

static void GetVectorRegsPrefixT(u8 *regs, VectorSize sz, int vectorReg)
{
	GetVectorRegs(regs, sz, vectorReg);
	ApplyPrefixST(regs, arm64_js.prefixT, sz);
}

static void GetVectorRegsPrefixD(u8 *regs, VectorSize sz, int vectorReg)
{
	int n, i;

	GetVectorRegs(regs, sz, vectorReg);
	if (arm64_js.prefixD == 0)
		return;

	n = GetNumVectorElements(sz);
	for (i = 0; i < n; i++)
	{
		/* Hopefully this is rare, we'll just write it into a reg we drop. */
		if (js_masks_lane(&arm64_js, i))
			regs[i] = fpr_temp_V();
	}
}

static void ApplyPrefixD(const u8 *vregs, VectorSize sz)
{
	int n, i;

	if (!arm64_js.prefixD)
		return;

	n = GetNumVectorElements(sz);
	for (i = 0; i < n; i++)
	{
		int sat;

		if (js_masks_lane(&arm64_js, i))
			continue;

		sat = (arm64_js.prefixD >> (i * 2)) & 3;
		if (sat == 1)
		{
			/* clamped = x < 0 ? (x > 1 ? 1 : x) : x [0, 1] */
			fpr_map_V(vregs[i], MAP_DIRTY);

			MOVI2F(S0, 0.0f, SCRATCH1, false);
			MOVI2F(S1, 1.0f, SCRATCH1, false);
			FMIN(fpr_V(vregs[i]), fpr_V(vregs[i]), S1);
			FMAX(fpr_V(vregs[i]), fpr_V(vregs[i]), S0);
		}
		else if (sat == 3)
		{
			/* clamped = x < -1 ? (x > 1 ? 1 : x) : x [-1, 1] */
			fpr_map_V(vregs[i], MAP_DIRTY);

			MOVI2F(S0, -1.0f, SCRATCH1, false);
			MOVI2F(S1, 1.0f, SCRATCH1, false);
			FMIN(fpr_V(vregs[i]), fpr_V(vregs[i]), S1);
			FMAX(fpr_V(vregs[i]), fpr_V(vregs[i]), S0);
		}
	}
}

/* lv.s and sv.s */
void arm64_comp_SV(void *jit, u32 op)
{
	const s16 offset = (s16)(op & 0xFFFC);
	const int vt = ((op >> 16) & 0x1F) | ((op & 3) << 5);
	const int rs = _RS;
	const bool load = op >> 26 == 50;
	FixupBranch skips[ARM64_MAX_SKIPS];
	int count;

	/* TODO: Do something faster for the kernel's - but it hardly matters, currently this is VSH-only. */
	if (arm64_js.kernelMode)
		DISABLE;

	if (!gpr_is_imm(rs) && config_fast_memory() && offset >= 0 && offset < 16384)
	{
		gpr_map_as_pointer(rs);
		fpr_map_V(vt, load ? MAP_NOINIT : 0);
		if (load)
			LDR_F(32, INDEX_UNSIGNED, fpr_V(vt), gpr_RPtr(rs), offset);
		else
			STR_F(32, INDEX_UNSIGNED, fpr_V(vt), gpr_RPtr(rs), offset);
		return;
	}

	/* The check of the address branches, so it has to be there before that. */
	fpr_map_V(vt, load ? MAP_NOINIT : 0);
	count = arm64_float_address(rs, offset, skips);
	if (load)
		LDR_FR(32, fpr_V(vt), SCRATCH1_64, MEMBASEREG);
	else
		STR_FR(32, fpr_V(vt), SCRATCH1_64, MEMBASEREG);
	arm64_skips_done(skips, count);
}

void arm64_comp_SVQ(void *jit, u32 op)
{
	const s16 offset = (s16)(op & 0xFFFC);
	const int vt = ((op >> 16) & 0x1F) | ((op & 1) << 5);
	const int rs = _RS;
	const bool load = op >> 26 == 54;
	FixupBranch skips[ARM64_MAX_SKIPS];
	u8 vregs[4];
	int count = 0;

	/* TODO: Do something faster for the kernel's - but it hardly matters, currently this is VSH-only. */
	if (arm64_js.kernelMode || (!load && op >> 26 != 62))
		DISABLE;

	/* The check of the address branches, so they have to be there before that. */
	GetVectorRegs(vregs, V_Quad, vt);
	fpr_map_lock_V(vregs, V_Quad, load ? MAP_NOINIT : 0);

	if (gpr_is_imm(rs))
	{
		u32 addr = offset + (u32)gpr_get_imm(rs);

#ifdef MASKED_PSP_MEMORY
		addr &= 0x3FFFFFFF;
#endif
		MOVI2R(SCRATCH1_64, addr + (uintptr_t)g_memBase);
	}
	else
	{
		count = arm64_float_address(rs, offset, skips);
		if (arm64_pointerify)
			MOVK(SCRATCH1_64, (u32)((u64)(uintptr_t)g_memBase >> 32), 32);
		else
			ADD(SCRATCH1_64, SCRATCH1_64, MEMBASEREG);
	}

	if (load)
	{
		LDP_F(32, INDEX_SIGNED, fpr_V(vregs[0]), fpr_V(vregs[1]), SCRATCH1_64, 0);
		LDP_F(32, INDEX_SIGNED, fpr_V(vregs[2]), fpr_V(vregs[3]), SCRATCH1_64, 8);
	}
	else
	{
		STP_F(32, INDEX_SIGNED, fpr_V(vregs[0]), fpr_V(vregs[1]), SCRATCH1_64, 0);
		STP_F(32, INDEX_SIGNED, fpr_V(vregs[2]), fpr_V(vregs[3]), SCRATCH1_64, 8);
	}
	arm64_skips_done(skips, count);
	fpr_release_locks();
}

void arm64_comp_VVectorInit(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 dregs[4];
	int i;

	/* vzero/vone are vmov with a constant forced into the S prefix, so a pending one changes them. */
	if (js_has_unknown_prefix(&arm64_js) || js_has_s_prefix(&arm64_js))
		DISABLE;

	switch ((op >> 16) & 0xF)
	{
	case 6: /* v=zeros; break;  //vzero */
		MOVI2F(S0, 0.0f, SCRATCH1, false);
		break;
	case 7: /* v=ones; break;   //vone */
		MOVI2F(S0, 1.0f, SCRATCH1, false);
		break;
	default:
		DISABLE;
	}

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixD(dregs, sz, _VD);
	fpr_map_lock_V(dregs, sz, MAP_NOINIT);

	for (i = 0; i < n; ++i)
		FMOV(fpr_V(dregs[i]), S0);

	ApplyPrefixD(dregs, sz);

	fpr_release_locks();
}

void arm64_comp_VIdt(void *jit, u32 op)
{
	int vd;
	VectorSize sz;
	u8 dregs[4];

	/* Like vone, a pending S prefix changes the result. */
	if (js_has_unknown_prefix(&arm64_js) || js_has_s_prefix(&arm64_js))
		DISABLE;

	vd = _VD;
	sz = GetVecSize(op);
	MOVI2F(S0, 0.0f, SCRATCH1, false);
	MOVI2F(S1, 1.0f, SCRATCH1, false);
	GetVectorRegsPrefixD(dregs, sz, _VD);
	fpr_map_lock_V(dregs, sz, MAP_NOINIT);
	switch (sz)
	{
	case V_Pair:
		FMOV(fpr_V(dregs[0]), (vd & 1) == 0 ? S1 : S0);
		FMOV(fpr_V(dregs[1]), (vd & 1) == 1 ? S1 : S0);
		break;
	case V_Quad:
		FMOV(fpr_V(dregs[0]), (vd & 3) == 0 ? S1 : S0);
		FMOV(fpr_V(dregs[1]), (vd & 3) == 1 ? S1 : S0);
		FMOV(fpr_V(dregs[2]), (vd & 3) == 2 ? S1 : S0);
		FMOV(fpr_V(dregs[3]), (vd & 3) == 3 ? S1 : S0);
		break;
	default:
		break;
	}

	ApplyPrefixD(dregs, sz);

	fpr_release_locks();
}

/* vmidt, vmzero and vmone, which don't seem to care about prefixes */
void arm64_comp_VMatrixInit(void *jit, u32 op)
{
	const MatrixSize sz = GetMtxSize(op);
	const int n = GetMatrixSide(sz), what = (op >> 16) & 0xF;
	u8 dregs[16];
	int a, b;

	/* A prefix changes the last column. */
	if (!js_has_no_prefix(&arm64_js))
		DISABLE;

	GetMatrixRegs(dregs, sz, _VD);
	if (what != 7)
		MOVI2F(S0, 0.0f, SCRATCH1, false);
	if (what != 6)
		MOVI2F(S1, 1.0f, SCRATCH1, false);
	for (a = 0; a < n; a++)
	{
		for (b = 0; b < n; b++)
		{
			fpr_map_V(dregs[a * 4 + b], MAP_NOINIT);
			FMOV(fpr_V(dregs[a * 4 + b]), what == 7 || (what == 3 && a == b) ? S1 : S0);
		}
	}
	fpr_release_locks();
}

void arm64_comp_VHdp(void *jit, u32 op)
{
	int vd, vs, vt;
	VectorSize sz;
	int n, i;
	u8 sregs[4], tregs[4], dregs[1];

	if (js_has_unknown_prefix(&arm64_js) || js_has_s_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixT, GetVecSize(op)))
		DISABLE;

	vd = _VD;
	vs = _VS;
	vt = _VT;
	sz = GetVecSize(op);

	/* TODO: Force read one of them into regs? probably not. */
	GetVectorRegsPrefixS(sregs, sz, vs);
	GetVectorRegsPrefixT(tregs, sz, vt);
	GetVectorRegsPrefixD(dregs, V_Single, vd);

	/* TODO: applyprefixST here somehow (shuffle, etc...) */
	fpr_map_lock_V(sregs, sz, 0);
	fpr_map_lock_V(tregs, sz, 0);
	FMUL(S0, fpr_V(sregs[0]), fpr_V(tregs[0]));

	n = GetNumVectorElements(sz);
	for (i = 1; i < n; i++)
	{
		/* sum += s[i]*t[i]; */
		if (i == n - 1)
			FADD(S0, S0, fpr_V(tregs[i]));
		else
			FMADD(S0, fpr_V(sregs[i]), fpr_V(tregs[i]), S0);
	}
	fpr_release_locks();

	fpr_map_V(dregs[0], MAP_NOINIT);

	FMOV(fpr_V(dregs[0]), S0);
	ApplyPrefixD(dregs, V_Single);
	fpr_release_locks();
}

static const float vavg_table[4] = { 1.0f, 1.0f / 2.0f, 1.0f / 3.0f, 1.0f / 4.0f };

void arm64_comp_Vhoriz(void *jit, u32 op)
{
	int vd, vs;
	VectorSize sz;
	int n;
	bool is_vavg;
	int i;
	u8 sregs[4], dregs[1];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&arm64_js))
		DISABLE;

	vd = _VD;
	vs = _VS;
	sz = GetVecSize(op);

	/* TODO: Force read one of them into regs? probably not. */
	GetVectorRegsPrefixS(sregs, sz, vs);
	GetVectorRegsPrefixD(dregs, V_Single, vd);

	/* TODO: applyprefixST here somehow (shuffle, etc...) */
	fpr_map_lock_V(sregs, sz, 0);

	n = GetNumVectorElements(sz);

	is_vavg = ((op >> 16) & 0x1f) == 7;
	if (is_vavg)
		MOVI2F(S1, vavg_table[n - 1], SCRATCH1, false);
	/* Have to start at +0.000 for the correct sign. */
	MOVI2F(S0, 0.0f, SCRATCH1, false);
	for (i = 0; i < n; i++)
	{
		/* sum += s[i], or for vavg a part of it */
		if (is_vavg)
			FMADD(S0, fpr_V(sregs[i]), S1, S0);
		else
			FADD(S0, S0, fpr_V(sregs[i]));
	}

	fpr_map_V(dregs[0], MAP_NOINIT);
	FMOV(fpr_V(dregs[0]), S0);
	ApplyPrefixD(dregs, V_Single);
	fpr_release_locks();
}

void arm64_comp_VDot(void *jit, u32 op)
{
	int vd, vs, vt;
	VectorSize sz;
	int n, i;
	u8 sregs[4], tregs[4], dregs[1];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(arm64_js.prefixT, GetVecSize(op)))
		DISABLE;

	vd = _VD;
	vs = _VS;
	vt = _VT;
	sz = GetVecSize(op);

	/* TODO: Force read one of them into regs? probably not. */
	GetVectorRegsPrefixS(sregs, sz, vs);
	GetVectorRegsPrefixT(tregs, sz, vt);
	GetVectorRegsPrefixD(dregs, V_Single, vd);

	/* TODO: applyprefixST here somehow (shuffle, etc...) */
	fpr_map_lock_V(sregs, sz, 0);
	fpr_map_lock_V(tregs, sz, 0);
	FMUL(S0, fpr_V(sregs[0]), fpr_V(tregs[0]));

	n = GetNumVectorElements(sz);
	for (i = 1; i < n; i++)
	{
		/* sum += s[i]*t[i]; */
		FMADD(S0, fpr_V(sregs[i]), fpr_V(tregs[i]), S0);
	}
	fpr_release_locks();

	fpr_map_V(dregs[0], MAP_NOINIT);

	FMOV(fpr_V(dregs[0]), S0);
	ApplyPrefixD(dregs, V_Single);
	fpr_release_locks();
}

/* Not FMIN and FMAX: of two zeroes the second is taken, whatever its sign. If one of them is a NaN they are compared as
 * integers, for which order is the condition to take s. */
static void write_min_max(ARM64Reg d, ARM64Reg s, ARM64Reg t, CCFlags cc, CCFlags order)
{
	FixupBranch unordered, positive, done, done_negative;

	FCMP(s, t);
	unordered = B_CC(CC_VS);
	FCSEL(d, s, t, cc);
	done = B();

	SetJumpTarget(unordered);
	FMOV(SCRATCH1, s);
	FMOV(SCRATCH2, t);
	TST(SCRATCH1, SCRATCH2);
	positive = B_CC(CC_PL);
	/* Of two negative ones the larger integer is the lower float. */
	CMP(SCRATCH1, SCRATCH2);
	CSEL(SCRATCH1, SCRATCH1, SCRATCH2, order == CC_LE ? CC_GE : CC_LE);
	done_negative = B();
	SetJumpTarget(positive);
	CMP(SCRATCH1, SCRATCH2);
	CSEL(SCRATCH1, SCRATCH1, SCRATCH2, order);
	SetJumpTarget(done_negative);
	FMOV(d, SCRATCH1);
	SetJumpTarget(done);
}

void arm64_comp_VecDo3(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 tempregs[4];
	int i;
	u8 sregs[4], tregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(arm64_js.prefixT, GetVecSize(op)))
		DISABLE;
	/* vdiv applies the prefixes to its last lane only, from position 0. */
	if (op >> 26 == 24 && ((op >> 23) & 7) == 7 && GetVecSize(op) != V_Single && !js_has_no_prefix(&arm64_js))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	choose_temps(tempregs, dregs, sregs, tregs, n);

	/* Map first, then work. This will allow us to use VLDMIA more often
	 * (when we add the appropriate map function) and the instruction ordering
	 * will improve.
	 * Note that mapping like this (instead of first all sregs, first all tregs etc)
	 * reduces the amount of continuous registers a lot :( */
	for (i = 0; i < n; i++)
	{
		fpr_map_dirty_in_in_V(tempregs[i], sregs[i], tregs[i], true);
		fpr_spill_lock_V(tempregs[i]);
		fpr_spill_lock_V(sregs[i]);
		fpr_spill_lock_V(tregs[i]);
	}

	for (i = 0; i < n; i++)
	{
		switch (op >> 26)
		{
		case 24: /* VFPU0 */
			switch ((op >> 23) & 7)
			{
			case 0: /* d[i] = s[i] + t[i]; break; //vadd */
				FADD(fpr_V(tempregs[i]), fpr_V(sregs[i]), fpr_V(tregs[i]));
				break;
			case 1: /* d[i] = s[i] - t[i]; break; //vsub */
				FSUB(fpr_V(tempregs[i]), fpr_V(sregs[i]), fpr_V(tregs[i]));
				break;
			case 7: /* d[i] = s[i] / t[i]; break; //vdiv */
				FDIV(fpr_V(tempregs[i]), fpr_V(sregs[i]), fpr_V(tregs[i]));
				break;
			default:
				DISABLE;
			}
			break;
		case 25: /* VFPU1 */
			switch ((op >> 23) & 7)
			{
			case 0: /* d[i] = s[i] * t[i]; break; //vmul */
				FMUL(fpr_V(tempregs[i]), fpr_V(sregs[i]), fpr_V(tregs[i]));
				break;
			default:
				DISABLE;
			}
			break;
		case 27: /* VFPU3 */
			switch ((op >> 23) & 7)
			{
			case 2: /* vmin */
				write_min_max(fpr_V(tempregs[i]), fpr_V(sregs[i]), fpr_V(tregs[i]), CC_MI, CC_LE);
				break;
			case 3: /* vmax */
				write_min_max(fpr_V(tempregs[i]), fpr_V(sregs[i]), fpr_V(tregs[i]), CC_GT, CC_GE);
				break;
			case 6: /* vsge */
			case 7: /* vslt */
				if (i == 0)
				{
					MOVI2F(S0, 1.0f, SCRATCH1, false);
					MOVI2F(S1, 0.0f, SCRATCH1, false);
				}
				/* GE and MI are both false for unordered, so NaN gives 0 either way. */
				FCMP(fpr_V(sregs[i]), fpr_V(tregs[i]));
				FCSEL(fpr_V(tempregs[i]), S0, S1, ((op >> 23) & 7) == 6 ? CC_GE : CC_MI);
				break;
			}
			break;

		default:
			DISABLE;
		}
	}

	write_back(dregs, tempregs, n);
	ApplyPrefixD(dregs, sz);

	fpr_release_locks();
}

/* After fpr_flush_before_call, a VFPU register is either still mapped (in S8-S15) or its value is
 * in memory. Loads it into dest either way. */
static void LoadVAfterCallFlush(ARM64Reg dest, u8 vreg)
{
	if (fpr_is_mapped_V(vreg))
		FMOV(dest, fpr_V(vreg));
	else
		LDR_F(32, INDEX_UNSIGNED, dest, CTXREG, fpr_offset_V(vreg));
}

/* The VFPU special functions call the exact C versions. The lanes stay in S8-S11 across the
 * calls, which are callee-saved. */
static void CompVV2OpCall(u32 op)
{
	int optype;
	bool negate;
	VectorSize sz;
	int n, i;
	float (*func)(float) = NULL;
	u8 sregs[4], dregs[4];

	if (js_has_s_prefix(&arm64_js))
		DISABLE;

	optype = (op >> 16) & 0x1f;
	/* vnrcp and vnsin negate the result. */
	negate = optype == 24 || optype == 26;
	switch (optype)
	{
	case 16:
	case 24: func = vfpu_rcp; break;
	case 17: func = vfpu_rsqrt; break;
	case 18:
	case 26: func = vfpu_sin; break;
	case 19: func = vfpu_cos; break;
	case 20: func = vfpu_exp2; break;
	case 21: func = vfpu_log2; break;
	case 22: func = vfpu_sqrt; break;
	case 23: func = vfpu_asin; break;
	case 28: func = vfpu_rexp2; break;
	default:
		DISABLE;
	}

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	GetVectorRegs(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	/* Values in S8-S15 survive the calls, so only the rest is flushed. */
	gpr_flush_before_call();
	fpr_flush_before_call();

	if (n == 1)
	{
		LoadVAfterCallFlush(S0, sregs[0]);
		QuickCallFunction(SCRATCH2_64, FN(func));
	}
	else
	{
		/* The lanes wait in S8 and up between the calls, so free those too. */
		for (i = 0; i < n; i++)
			fpr_flush_arm_reg(S8 + i);
		for (i = 0; i < n; i++)
			LoadVAfterCallFlush(S8 + i, sregs[i]);
		for (i = 0; i < n; i++)
		{
			FMOV(S0, S8 + i);
			QuickCallFunction(SCRATCH2_64, FN(func));
			FMOV(S8 + i, S0);
		}
		/* Into S0-S3, which the cache never allocates, before mapping the destinations. */
		for (i = 0; i < n; i++)
			FMOV(S0 + i, S8 + i);
	}

	for (i = 0; i < n; i++)
	{
		fpr_map_V(dregs[i], MAP_NOINIT);
		if (negate)
			FNEG(fpr_V(dregs[i]), S0 + i);
		else
			FMOV(fpr_V(dregs[i]), S0 + i);
	}

	ApplyPrefixD(dregs, sz);
	fpr_release_locks();
}

void arm64_comp_VV2Op(void *jit, u32 op)
{
	int optype;
	VectorSize sz;
	int n;
	u8 tempregs[4];
	int i;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)))
		DISABLE;

	/* The prefix rules here follow the IR frontend, which follows the interpreter and the
	 * prefix tests in pspautotests. What's not handled goes to the interpreter. */
	optype = (op >> 16) & 0x1f;
	if (optype == 1 || optype == 2)
	{
		/* vabs and vneg are vmov with the abs/negate bit forced on, so a negate in the S prefix
		 * doesn't negate twice. D prefix is fine for these, and used sometimes. */
		if (js_has_s_prefix(&arm64_js))
			DISABLE;
	}
	else if (optype == 5 && js_has_d_prefix(&arm64_js))
	{
		/* vsat1 doesn't apply the D saturation. */
		DISABLE;
	}
	if (optype >= 16 && !js_has_no_prefix(&arm64_js))
	{
		/* These apply the S and D prefixes to their last lane only, from prefix position 0.
		 * That's the whole vector for a single, so only that case is handled here. */
		if (GetVecSize(op) != V_Single)
			DISABLE;
		/* The negative ones seem to use negate flags as a prefix hack. */
		if (optype >= 24 && (arm64_js.prefixS & 0x000F0000) != 0)
			DISABLE;
	}

	/* Pre-processing: Eliminate silly no-op VMOVs, common in Wipeout Pure */
	if (optype == 0 && _VS == _VD && js_has_no_prefix(&arm64_js))
		return;

	/* The special functions call the exact C versions. */
	switch ((op >> 16) & 0x1f)
	{
	case 16: /* vrcp */
	case 17: /* vrsq */
	case 18: /* vsin */
	case 19: /* vcos */
	case 20: /* vexp2 */
	case 21: /* vlog2 */
	case 22: /* vsqrt */
	case 23: /* vasin */
	case 24: /* vnrcp */
	case 26: /* vnsin */
	case 28: /* vrexp2 */
		CompVV2OpCall(op);
		return;
	}

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	choose_temps(tempregs, dregs, sregs, NULL, n);

	/* Pre map the registers to get better instruction ordering.
	 * Note that mapping like this (instead of first all sregs, first all tempregs etc)
	 * reduces the amount of continuous registers a lot :( */
	for (i = 0; i < n; i++)
	{
		fpr_map_dirty_in_V(tempregs[i], sregs[i], true);
		fpr_spill_lock_V(tempregs[i]);
		fpr_spill_lock_V(sregs[i]);
	}

	/* Warning: sregs[i] and tempxregs[i] may be the same reg.
	 * Helps for vmov, hurts for vrcp, etc. */
	for (i = 0; i < n; i++)
	{
		switch ((op >> 16) & 0x1f)
		{
		case 0: /* d[i] = s[i]; break; //vmov */
			/* Probably for swizzle. */
			FMOV(fpr_V(tempregs[i]), fpr_V(sregs[i]));
			break;
		case 1: /* d[i] = fabsf(s[i]); break; //vabs */
			FABS(fpr_V(tempregs[i]), fpr_V(sregs[i]));
			break;
		case 2: /* d[i] = -s[i]; break; //vneg */
			FNEG(fpr_V(tempregs[i]), fpr_V(sregs[i]));
			break;
		case 4: /* if (s[i] < 0) d[i] = 0; else {if(s[i] > 1.0f) d[i] = 1.0f; else d[i] = s[i];} break;    // vsat0 */
			if (i == 0)
			{
				MOVI2F(S0, 0.0f, SCRATCH1, false);
				MOVI2F(S1, 1.0f, SCRATCH1, false);
			}
			FMAX(fpr_V(tempregs[i]), fpr_V(sregs[i]), S0);
			FMIN(fpr_V(tempregs[i]), fpr_V(tempregs[i]), S1);
			break;
		case 5: /* if (s[i] < -1.0f) d[i] = -1.0f; else {if(s[i] > 1.0f) d[i] = 1.0f; else d[i] = s[i];} break;  // vsat1 */
			if (i == 0)
			{
				MOVI2F(S0, -1.0f, SCRATCH1, false);
				MOVI2F(S1, 1.0f, SCRATCH1, false);
			}
			FMAX(fpr_V(tempregs[i]), fpr_V(sregs[i]), S0);
			FMIN(fpr_V(tempregs[i]), fpr_V(tempregs[i]), S1);
			break;
		default:
			ERROR_LOG(LOG_JIT, "case missing in vfpu vv2op");
			DISABLE;
		}
	}

	write_back(dregs, tempregs, n);

	ApplyPrefixD(dregs, sz);

	fpr_release_locks();
}

void arm64_comp_Vi2f(void *jit, u32 op)
{
	VectorSize sz;
	int n, imm;
	float mult;
	u8 tempregs[4];
	int i;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	imm = (op >> 16) & 0x1f;
	mult = 1.0f / (float)(1U << imm);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	choose_temps(tempregs, dregs, sregs, NULL, n);

	if (mult != 1.0f)
		MOVI2F(S0, mult, SCRATCH1, false);

	/* TODO: Use the SCVTF with builtin scaling where possible. */
	for (i = 0; i < n; i++)
	{
		fpr_map_dirty_in_V(tempregs[i], sregs[i], true);
		SCVTF(fpr_V(tempregs[i]), fpr_V(sregs[i]));
		if (mult != 1.0f)
			FMUL(fpr_V(tempregs[i]), fpr_V(tempregs[i]), S0);
	}

	write_back(dregs, tempregs, n);

	ApplyPrefixD(dregs, sz);
	fpr_release_locks();
}

void arm64_comp_Vh2f(void *jit, u32 op)
{
	VectorSize sz;
	int nIn, nOut;
	VectorSize outSz;
	int i;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || js_has_s_prefix(&arm64_js))
		DISABLE;

	/* Half to float, by calling vfpu_h2f: FCVTL neither flushes subnormal halves nor keeps inf/NaN
	 * mantissa bits unshifted. Sizes above pair act like pair. */
	sz = GetVecSize(op);
	nIn = sz == V_Single ? 1 : 2;
	nOut = nIn * 2;
	outSz = sz == V_Single ? V_Pair : V_Quad;

	GetVectorRegs(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, outSz, _VD);

	/* The inputs wait in S8-S9 and the results in S10-S13 between the calls (callee-saved), so
	 * those are flushed along with the registers a call clobbers. */
	gpr_flush_before_call();
	fpr_flush_before_call();
	for (i = 0; i < 6; i++)
		fpr_flush_arm_reg(S8 + i);
	for (i = 0; i < nIn; i++)
		LoadVAfterCallFlush(S8 + i, sregs[i]);
	for (i = 0; i < nOut; i++)
	{
		FMOV(S0, S8 + i / 2);
		QuickCallFunction(SCRATCH2_64, i & 1 ? FN(vfpu_h2f_upper) : FN(vfpu_h2f_lower));
		FMOV(S10 + i, S0);
	}
	/* Into S0-S3, which the cache never allocates, before mapping the destinations. */
	for (i = 0; i < nOut; i++)
		FMOV(S0 + i, S10 + i);
	for (i = 0; i < nOut; i++)
	{
		fpr_map_V(dregs[i], MAP_NOINIT);
		FMOV(fpr_V(dregs[i]), S0 + i);
	}

	ApplyPrefixD(dregs, outSz);
	fpr_release_locks();
}

void arm64_comp_Vf2i(void *jit, u32 op)
{
	static const RoundingMode modes[4] = { ROUND_N, ROUND_Z, ROUND_P, ROUND_M };
	VectorSize sz;
	int n, imm;
	RoundingMode rm;
	u8 tempregs[4];
	int i;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || (arm64_js.prefixD & 0xFF) != 0)
		DISABLE;
	if (((op >> 21) & 0x1C) != 0x10)
		DISABLE;

	/* Vector float to integer, d[N] = int(s[N] * 2^imm) in the rounding mode from the opcode.
	 * FCVT saturates like the PSP, but gives 0 for NaN where the PSP gives 0x7FFFFFFF. */
	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	imm = (op >> 16) & 0x1f;
	rm = modes[(op >> 21) & 3];

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	choose_temps(tempregs, dregs, sregs, NULL, n);

	/* Invert 0x80000000 -> 0x7FFFFFFF for the NaN result. */
	MVNI(EncodeRegToDouble(S1), 0x80, 24);
	/* Only the truncating conversion takes a scale, the others multiply first (exact). */
	if (imm != 0 && rm != ROUND_Z)
		MOVI2F(S2, (float)(1U << imm), SCRATCH1, false);

	for (i = 0; i < n; i++)
	{
		fpr_map_dirty_in_V(tempregs[i], sregs[i], true);
		FCMP(fpr_V(sregs[i]), fpr_V(sregs[i]));
		if (imm == 0)
			FCVTS(fpr_V(tempregs[i]), fpr_V(sregs[i]), rm);
		else if (rm == ROUND_Z)
			FCVTZS_I(fpr_V(tempregs[i]), fpr_V(sregs[i]), imm);
		else
		{
			FMUL(S0, fpr_V(sregs[i]), S2);
			FCVTS(fpr_V(tempregs[i]), S0, rm);
		}
		FCSEL(fpr_V(tempregs[i]), fpr_V(tempregs[i]), S1, CC_VC);
	}

	write_back(dregs, tempregs, n);

	ApplyPrefixD(dregs, sz);
	fpr_release_locks();
}

static int ctrl_offset(int reg)
{
	return (int)offsetof(MIPSState, vfpuCtrl) + 4 * reg;
}

/* A control register, not that of the conditions. Only some of the bits stick, the low 20 of a prefix, say. */
static void write_ctrl(int reg, ARM64Reg value)
{
	const u32 set_bits = GetVFPUCtrlSetBits(reg);
	u32 mask;

	if (GetVFPUCtrlMask(reg, &mask))
	{
		if (mask != 0xFFFFFFFF || set_bits != 0)
		{
			ANDI2R(SCRATCH1, value, mask, SCRATCH2);
			if (set_bits != 0)
				ORRI2R(SCRATCH1, SCRATCH1, set_bits, SCRATCH2);
			value = SCRATCH1;
		}
		STR(INDEX_UNSIGNED, value, CTXREG, ctrl_offset(reg));
	}

	if (reg > VFPU_CTRL_DPREFIX)
		return;
	if (reg == VFPU_CTRL_SPREFIX)
		arm64_js.prefixSFlag = JIT_PREFIX_UNKNOWN;
	else if (reg == VFPU_CTRL_TPREFIX)
		arm64_js.prefixTFlag = JIT_PREFIX_UNKNOWN;
	else
		arm64_js.prefixDFlag = JIT_PREFIX_UNKNOWN;
	arm64_js.blockWrotePrefixes = true;
}

static void CompMfv(int rt, int imm)
{
	if (fpr_is_mapped_V(imm))
		FMOV(gpr_map(rt, MAP_NOINIT), fpr_V(imm));
	else
		LDR(INDEX_UNSIGNED, gpr_map(rt, MAP_NOINIT), CTXREG, fpr_offset_V(imm));
}

static void CompMfvc(int rt, int reg)
{
	if (reg != VFPU_CTRL_CC)
	{
		/* In case we have a saved prefix. */
		arm64_flush_prefixes();
		LDR(INDEX_UNSIGNED, gpr_map(rt, MAP_NOINIT), CTXREG, ctrl_offset(reg));
	}
	else if (gpr_is_imm(MIPS_REG_VFPUCC))
		gpr_set_imm(rt, gpr_get_imm(MIPS_REG_VFPUCC));
	else
	{
		gpr_map_dirty_in(rt, MIPS_REG_VFPUCC, true);
		MOV(gpr_R(rt), gpr_R(MIPS_REG_VFPUCC));
	}
}

static void CompMtv(int rt, int imm)
{
	if (rt == MIPS_REG_ZERO)
	{
		fpr_map_V(imm, MAP_NOINIT);
		MOVI2F(fpr_V(imm), 0.0f, SCRATCH1, false);
	}
	else if (!gpr_is_in_ram(rt))
	{
		gpr_map(rt, 0);
		fpr_map_V(imm, MAP_NOINIT);
		FMOV(fpr_V(imm), gpr_R(rt));
	}
	else
	{
		fpr_map_V(imm, MAP_NOINIT);
		LDR_F(32, INDEX_UNSIGNED, fpr_V(imm), CTXREG, gpr_offset(rt));
	}
}

static void CompMtvc(int rt, int reg)
{
	u32 mask;

	/* Six condition bits, the rest don't stick (cpu/vfpu/vbranch). */
	if (reg == VFPU_CTRL_CC && gpr_is_imm(rt))
		gpr_set_imm(MIPS_REG_VFPUCC, gpr_get_imm(rt) & 0x3F);
	else if (reg == VFPU_CTRL_CC)
	{
		gpr_map_dirty_in(MIPS_REG_VFPUCC, rt, true);
		ANDI2R(gpr_R(MIPS_REG_VFPUCC), gpr_R(rt), 0x3F, INVALID_REG);
	}
	else if (GetVFPUCtrlMask(reg, &mask))
		write_ctrl(reg, gpr_map(rt, 0));
}

void arm64_comp_Mftv(void *jit, u32 op)
{
	const int imm = op & 0xFF, rt = _RT;

	switch ((op >> 21) & 0x1F)
	{
	case 3: /* mfv / mfvc */
		/* rt = 0, imm = 255 appears to be used as a CPU interlock by some games. */
		if (rt == MIPS_REG_ZERO)
			break;
		if (imm < 128)
			CompMfv(rt, imm);
		else if (imm < 128 + VFPU_CTRL_MAX)
			CompMfvc(rt, imm - 128);
		else
			ERROR_LOG(LOG_CPU, "mfv - invalid register %i", imm);
		break;

	case 7: /* mtv / mtvc */
		if (imm < 128)
			CompMtv(rt, imm);
		else if (imm < 128 + VFPU_CTRL_MAX)
			CompMtvc(rt, imm - 128);
		break;

	default:
		DISABLE;
	}

	fpr_release_locks();
}

void arm64_comp_Vmfvc(void *jit, u32 op)
{
	const int vd = _VD, imm = (op >> 8) & 0x7F;

	fpr_map_V(vd, MAP_NOINIT);
	if (imm >= VFPU_CTRL_MAX)
		MOVI2F(fpr_V(vd), 0.0f, SCRATCH1, false);
	else if (imm == VFPU_CTRL_CC)
		FMOV(fpr_V(vd), gpr_map(MIPS_REG_VFPUCC, 0));
	else
	{
		/* In case we have a saved prefix. */
		arm64_flush_prefixes();
		LDR_F(32, INDEX_UNSIGNED, fpr_V(vd), CTXREG, ctrl_offset(imm));
	}
}

void arm64_comp_Vmtvc(void *jit, u32 op)
{
	const int vs = _VS, imm = op & 0x7F;

	if (imm >= VFPU_CTRL_MAX)
		return;
	fpr_map_V(vs, 0);
	FMOV(SCRATCH1, fpr_V(vs));
	if (imm == VFPU_CTRL_CC)
		ANDI2R(gpr_map(MIPS_REG_VFPUCC, MAP_NOINIT), SCRATCH1, 0x3F, INVALID_REG);
	else
		write_ctrl(imm, SCRATCH1);
}

void arm64_comp_Vmmov(void *jit, u32 op)
{
	MatrixSize sz;
	int n, a, b;
	u8 sregs[16], dregs[16];

	if (!js_has_no_prefix(&arm64_js))
		DISABLE;

	if (_VS == _VD)
	{
		/* A lot of these no-op matrix moves in Wipeout... Just drop the instruction entirely. */
		return;
	}

	sz = GetMtxSize(op);
	n = GetMatrixSide(sz);

	GetMatrixRegs(sregs, sz, _VS);
	GetMatrixRegs(dregs, sz, _VD);

	switch (GetMatrixOverlap(_VS, _VD, sz))
	{
	case OVERLAP_EQUAL:
		/* In-place transpose */
		DISABLE;
	case OVERLAP_PARTIAL:
		DISABLE;
	case OVERLAP_NONE:
	default:
		break;
	}

	for (a = 0; a < n; a++)
	{
		for (b = 0; b < n; b++)
		{
			fpr_map_dirty_in_V(dregs[a * 4 + b], sregs[a * 4 + b], true);
			FMOV(fpr_V(dregs[a * 4 + b]), fpr_V(sregs[a * 4 + b]));
		}
	}
	fpr_release_locks();
}

void arm64_comp_VScl(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 tempregs[4];
	int i;
	u8 sregs[4], dregs[4], treg;

	/* The T prefix is applied oddly here, the interpreter knows how. */
	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&arm64_js))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	/* TODO: Prefixes seem strange... */
	GetVectorRegsPrefixT(&treg, V_Single, _VT);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	/* Move to S0 early, so we don't have to worry about overlap with scale. */
	fpr_load_V(S0, treg);

	/* For prefixes to work, we just have to ensure that none of the output registers spill
	 * and that there's no overlap. */
	choose_temps(tempregs, dregs, sregs, NULL, n);

	/* The meat of the function! */
	for (i = 0; i < n; i++)
	{
		fpr_map_dirty_in_V(tempregs[i], sregs[i], true);
		FMUL(fpr_V(tempregs[i]), fpr_V(sregs[i]), S0);
	}

	write_back(dregs, tempregs, n);

	ApplyPrefixD(dregs, sz);

	fpr_release_locks();
}

void arm64_comp_Vmmul(void *jit, u32 op)
{
	MatrixSize sz;
	int n, a, b, c;
	MatrixOverlapType soverlap, toverlap;
	u8 sregs[16], tregs[16], dregs[16];

	if (!js_has_no_prefix(&arm64_js))
		DISABLE;

	/* Later we might do something more optimized here. */
	if (psp_compat_flags()->MoreAccurateVMMUL)
		DISABLE;

	sz = GetMtxSize(op);
	n = GetMatrixSide(sz);

	GetMatrixRegs(sregs, sz, _VS);
	GetMatrixRegs(tregs, sz, _VT);
	GetMatrixRegs(dregs, sz, _VD);

	soverlap = GetMatrixOverlap(_VS, _VD, sz);
	toverlap = GetMatrixOverlap(_VT, _VD, sz);

	if (soverlap || toverlap)
		DISABLE;
	for (a = 0; a < n; a++)
	{
		for (b = 0; b < n; b++)
		{
			fpr_map_dirty_in_in_V(dregs[a * 4 + b], sregs[b * 4], tregs[a * 4], true);
			FMUL(fpr_V(dregs[a * 4 + b]), fpr_V(sregs[b * 4]), fpr_V(tregs[a * 4]));
			for (c = 1; c < n; c++)
			{
				fpr_map_dirty_in_in_V(dregs[a * 4 + b], sregs[b * 4 + c], tregs[a * 4 + c], false);
				FMUL(S0, fpr_V(sregs[b * 4 + c]), fpr_V(tregs[a * 4 + c]));
				FADD(fpr_V(dregs[a * 4 + b]), fpr_V(dregs[a * 4 + b]), S0);
			}
		}
	}
	fpr_release_locks();
}

void arm64_comp_Vmscl(void *jit, u32 op)
{
	MatrixSize sz;
	int n, a, b;
	u8 sregs[16], dregs[16], treg;

	if (!js_has_no_prefix(&arm64_js))
		DISABLE;

	/* Matrix scale: d[N,M] = s[N,M] * t[0]. Element-wise, so transposition doesn't matter, but a
	 * source that partly overlaps the destination would be read after it's written. */
	sz = GetMtxSize(op);
	n = GetMatrixSide(sz);
	if (_VS != _VD && GetMatrixOverlap(_VS, _VD, sz) != OVERLAP_NONE)
		DISABLE;

	GetMatrixRegs(sregs, sz, _VS);
	GetMatrixRegs(dregs, sz, _VD);
	GetVectorRegs(&treg, V_Single, _VT);

	/* The scale can be part of the destination, so keep a copy. */
	fpr_map_V(treg, 0);
	FMOV(S0, fpr_V(treg));
	for (a = 0; a < n; a++)
	{
		for (b = 0; b < n; b++)
		{
			fpr_map_dirty_in_V(dregs[a * 4 + b], sregs[a * 4 + b], true);
			FMUL(fpr_V(dregs[a * 4 + b]), fpr_V(sregs[a * 4 + b]), S0);
		}
	}
	fpr_release_locks();
}

void arm64_comp_Vtfm(void *jit, u32 op)
{
	VectorSize sz;
	MatrixSize msz;
	int n, ins, k;
	bool homogenous;
	MatrixOverlapType soverlap, toverlap;
	u8 tempregs[4];
	int i;
	u8 sregs[16], dregs[4], tregs[4];

	if (!js_has_no_prefix(&arm64_js))
		DISABLE;

	sz = GetVecSize(op);
	msz = GetMtxSize(op);
	n = GetNumVectorElements(sz);
	ins = (op >> 23) & 7;

	homogenous = false;
	if (n == ins)
	{
		n++;
		sz = (VectorSize)((int)(sz) + 1);
		msz = (MatrixSize)((int)(msz) + 1);
		homogenous = true;
	}
	/* Otherwise, n should already be ins + 1. */
	else if (n != ins + 1)
		DISABLE;

	GetMatrixRegs(sregs, msz, _VS);
	GetVectorRegs(tregs, sz, _VT);
	GetVectorRegs(dregs, sz, _VD);

	soverlap = GetMatrixOverlap(_VS, _VD, msz);
	toverlap = GetMatrixOverlap(_VT, _VD, msz);

	for (i = 0; i < n; i++)
	{
		if (soverlap || toverlap)
			tempregs[i] = fpr_temp_V();
		else
			tempregs[i] = dregs[i];
		fpr_spill_lock_V(tempregs[i]);
	}
	for (i = 0; i < n; i++)
	{
		fpr_map_V(tempregs[i], MAP_NOINIT);
		fpr_map_in_in_V(sregs[i * 4], tregs[0]);
		FMUL(fpr_V(tempregs[i]), fpr_V(sregs[i * 4]), fpr_V(tregs[0]));
		for (k = 1; k < n; k++)
		{
			if (!homogenous || k != n - 1)
			{
				fpr_map_in_in_V(sregs[i * 4 + k], tregs[k]);
				FMADD(fpr_V(tempregs[i]), fpr_V(sregs[i * 4 + k]), fpr_V(tregs[k]), fpr_V(tempregs[i]));
			}
			else
			{
				fpr_map_V(sregs[i * 4 + k], 0);
				FADD(fpr_V(tempregs[i]), fpr_V(tempregs[i]), fpr_V(sregs[i * 4 + k]));
			}
		}
	}
	for (i = 0; i < n; i++)
	{
		u8 temp = tempregs[i];

		if (temp != dregs[i])
		{
			fpr_map_dirty_in_V(dregs[i], temp, true);
			FMOV(fpr_V(dregs[i]), fpr_V(temp));
		}
	}

	fpr_release_locks();
}

void arm64_comp_VCrs(void *jit, u32 op)
{
	VectorSize sz;
	int i;
	u8 sregs[4], tregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || js_has_s_prefix(&arm64_js) || js_has_t_prefix(&arm64_js))
		DISABLE;

	/* Half a cross product: d[0] = s[y]*t[z], d[1] = s[z]*t[x], d[2] = s[x]*t[y]. */
	sz = GetVecSize(op);
	if (sz != V_Triple)
		DISABLE;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	/* Into S0-S2 first, since d may overlap s or t. */
	fpr_map_lock_V(sregs, sz, 0);
	fpr_map_lock_V(tregs, sz, 0);
	FMUL(S0, fpr_V(sregs[1]), fpr_V(tregs[2]));
	FMUL(S1, fpr_V(sregs[2]), fpr_V(tregs[0]));
	FMUL(S2, fpr_V(sregs[0]), fpr_V(tregs[1]));

	fpr_map_lock_V(dregs, sz, MAP_NOINIT);
	for (i = 0; i < 3; i++)
		FMOV(fpr_V(dregs[i]), S0 + i);

	ApplyPrefixD(dregs, sz);
	fpr_release_locks();
}

void arm64_comp_VDet(void *jit, u32 op)
{
	VectorSize sz;
	u8 sregs[4], tregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&arm64_js))
		DISABLE;

	/* 2D determinant of two vectors: d[0] = s[0]*t[1] - s[1]*t[0]. */
	sz = GetVecSize(op);
	if (sz != V_Pair)
		DISABLE;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, V_Single, _VD);

	fpr_map_lock_V(sregs, sz, 0);
	fpr_map_lock_V(tregs, sz, 0);
	FMUL(S1, fpr_V(sregs[1]), fpr_V(tregs[0]));
	FMUL(S0, fpr_V(sregs[0]), fpr_V(tregs[1]));
	FSUB(S0, S0, S1);

	fpr_map_V(dregs[0], MAP_NOINIT);
	FMOV(fpr_V(dregs[0]), S0);

	ApplyPrefixD(dregs, V_Single);
	fpr_release_locks();
}

void arm64_comp_Vi2x(void *jit, u32 op)
{
	int bits;
	bool unsignedOp;
	VectorSize sz, outsize;
	int n, nOut, i;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || js_has_s_prefix(&arm64_js))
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

	n = GetNumVectorElements(sz);
	nOut = GetNumVectorElements(outsize);

	/* Take the single registers and combine them to a D or Q register. */
	for (i = 0; i < n; i++)
	{
		fpr_map_V(sregs[i], 0);
		INS(32, Q0, i, fpr_V(sregs[i]), 0);
	}

	if (unsignedOp)
	{
		/* What's the best way to zero a Q reg? */
		EOR_V(Q1, Q1, Q1);
		SMAX_V(32, Q0, Q0, Q1);
	}

	/* At this point, we simply need to collect the high bits of each 32-bit lane into one register. */
	if (bits == 8)
	{
		/* Really want to do a SHRN(..., 23/24) but that can't be encoded. So we synthesize it. */
		USHR_V(32, Q0, Q0, 16);
		SHRN(16, D0, Q0, unsignedOp ? 7 : 8);
		XTN(8, D0, Q0);
	}
	else
		SHRN(16, D0, Q0, unsignedOp ? 15 : 16);

	/* Split apart again. */
	for (i = 0; i < nOut; i++)
	{
		fpr_map_V(dregs[i], MAP_NOINIT);
		INS(32, fpr_V(dregs[i]), 0, Q0, i);
	}

	ApplyPrefixD(dregs, outsize);
	fpr_release_locks();
}

void arm64_comp_Vx2i(void *jit, u32 op)
{
	int bits;
	bool unsignedOp;
	VectorSize sz, outsize;
	int n, i, nOut;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || js_has_s_prefix(&arm64_js))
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

	fpr_map_lock_V(sregs, sz, 0);
	n = 1;
	if (sz == V_Single)
		n = 1;
	else if (sz == V_Pair)
		n = 2;
	else if (bits == 8)
		n = 1;

	/* Take the single registers and combine them to a D or Q register. */
	for (i = 0; i < n; i++)
	{
		fpr_map_V(sregs[i], 0);
		INS(32, Q0, i, fpr_V(sregs[i]), 0);
	}

	if (bits == 16)
	{
		/* Simply expand, to upper bits.
		 * Hm, can't find a USHLL equivalent that works with shift == size? */
		UXTL(16, Q0, D0);
		SHL_V(32, Q0, Q0, 16);
	}
	else if (bits == 8)
	{
		UXTL(8, Q0, D0);
		UXTL(16, Q0, D0);
		SHL_V(32, Q0, D0, 24);
		if (unsignedOp)
		{
			/* vuc2i is a bit special.  It spreads out the bits like this:
			 * s[0] = 0xDDCCBBAA -> d[0] = (0xAAAAAAAA >> 1), d[1] = (0xBBBBBBBB >> 1), etc. */
			USHR_V(32, Q1, Q0, 8);
			ORR_V(Q0, Q0, Q1);
			USHR_V(32, Q1, Q0, 16);
			ORR_V(Q0, Q0, Q1);
		}
	}

	/* At this point we have the regs in the 4 lanes.
	 * In the "u" mode, we need to shift it out of the sign bit. */
	if (unsignedOp)
	{
		ARM64Reg reg = (outsize == V_Quad) ? Q0 : D0;

		USHR_V(32, reg, reg, 1);
	}

	fpr_map_lock_V(dregs, outsize, MAP_NOINIT);

	nOut = 2;
	if (outsize == V_Quad)
		nOut = 4;

	/* Split apart again. */
	for (i = 0; i < nOut; i++)
	{
		fpr_map_V(dregs[i], MAP_NOINIT);
		INS(32, fpr_V(dregs[i]), 0, Q0, i);
	}

	ApplyPrefixD(dregs, outsize);
	fpr_release_locks();
}

void arm64_comp_VCrossQuat(void *jit, u32 op)
{
	VectorSize sz;
	u8 sregs[4], tregs[4], dregs[4];

	/* This op does not support prefixes anyway. */
	if (!js_has_no_prefix(&arm64_js))
		DISABLE;

	sz = GetVecSize(op);

	GetVectorRegs(sregs, sz, _VS);
	GetVectorRegs(tregs, sz, _VT);
	GetVectorRegs(dregs, sz, _VD);

	/* Map everything into registers. */
	fpr_map_lock_V(sregs, sz, 0);
	fpr_map_lock_V(tregs, sz, 0);

	if (sz == V_Triple)
	{
		int temp3 = fpr_temp_V();
		int temp4 = fpr_temp_V();

		fpr_map_V(temp3, MAP_NOINIT);
		fpr_map_V(temp4, MAP_NOINIT);
		/* Cross product vcrsp.t */

		/* Note: using FMSUB here causes accuracy issues, see #18203.
		 * Compute X: s[1] * t[2] - s[2] * t[1] */
		FMUL(fpr_V(temp3), fpr_V(sregs[1]), fpr_V(tregs[2]));
		FMUL(fpr_V(temp4), fpr_V(sregs[2]), fpr_V(tregs[1]));
		FSUB(S0, fpr_V(temp3), fpr_V(temp4));

		/* Compute Y: s[2] * t[0] - s[0] * t[2] */
		FMUL(fpr_V(temp3), fpr_V(sregs[2]), fpr_V(tregs[0]));
		FMUL(fpr_V(temp4), fpr_V(sregs[0]), fpr_V(tregs[2]));
		FSUB(S1, fpr_V(temp3), fpr_V(temp4));

		/* Compute Z: s[0] * t[1] - s[1] * t[0] */
		FMUL(fpr_V(temp3), fpr_V(sregs[0]), fpr_V(tregs[1]));
		FMUL(fpr_V(temp4), fpr_V(sregs[1]), fpr_V(tregs[0]));
		FSUB(fpr_V(temp3), fpr_V(temp3), fpr_V(temp4));

		fpr_map_lock_V(dregs, sz, MAP_NOINIT);
		FMOV(fpr_V(dregs[0]), S0);
		FMOV(fpr_V(dregs[1]), S1);
		FMOV(fpr_V(dregs[2]), fpr_V(temp3));
	}
	else if (sz == V_Quad)
	{
		int temp3 = fpr_temp_V();
		int temp4 = fpr_temp_V();

		fpr_map_V(temp3, MAP_NOINIT);
		fpr_map_V(temp4, MAP_NOINIT);

		/* Quaternion product  vqmul.q  untested
		 * d[0] = s[0] * t[3] + s[1] * t[2] - s[2] * t[1] + s[3] * t[0]; */
		FMUL(S0, fpr_V(sregs[0]), fpr_V(tregs[3]));
		FMADD(S0, fpr_V(sregs[1]), fpr_V(tregs[2]), S0);
		FMSUB(S0, fpr_V(sregs[2]), fpr_V(tregs[1]), S0);
		FMADD(S0, fpr_V(sregs[3]), fpr_V(tregs[0]), S0);

		/* d[1] = -s[0] * t[2] + s[1] * t[3] + s[2] * t[0] + s[3] * t[1]; */
		FNMUL(S1, fpr_V(sregs[0]), fpr_V(tregs[2]));
		FMADD(S1, fpr_V(sregs[1]), fpr_V(tregs[3]), S1);
		FMADD(S1, fpr_V(sregs[2]), fpr_V(tregs[0]), S1);
		FMADD(S1, fpr_V(sregs[3]), fpr_V(tregs[1]), S1);

		/* d[2] = s[0] * t[1] - s[1] * t[0] + s[2] * t[3] + s[3] * t[2]; */
		FMUL(fpr_V(temp3), fpr_V(sregs[0]), fpr_V(tregs[1]));
		FMSUB(fpr_V(temp3), fpr_V(sregs[1]), fpr_V(tregs[0]), fpr_V(temp3));
		FMADD(fpr_V(temp3), fpr_V(sregs[2]), fpr_V(tregs[3]), fpr_V(temp3));
		FMADD(fpr_V(temp3), fpr_V(sregs[3]), fpr_V(tregs[2]), fpr_V(temp3));

		/* d[3] = -s[0] * t[0] - s[1] * t[1] - s[2] * t[2] + s[3] * t[3]; */
		FNMUL(fpr_V(temp4), fpr_V(sregs[0]), fpr_V(tregs[0]));
		FMSUB(fpr_V(temp4), fpr_V(sregs[1]), fpr_V(tregs[1]), fpr_V(temp4));
		FMSUB(fpr_V(temp4), fpr_V(sregs[2]), fpr_V(tregs[2]), fpr_V(temp4));
		FMADD(fpr_V(temp4), fpr_V(sregs[3]), fpr_V(tregs[3]), fpr_V(temp4));

		fpr_map_lock_V(dregs, sz, MAP_NOINIT);
		FMOV(fpr_V(dregs[0]), S0);
		FMOV(fpr_V(dregs[1]), S1);
		FMOV(fpr_V(dregs[2]), fpr_V(temp3));
		FMOV(fpr_V(dregs[3]), fpr_V(temp4));
	}

	fpr_release_locks();
}

void arm64_comp_Vcmp(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	int cond;
	int affected_bits, i;
	u8 sregs[4], tregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(arm64_js.prefixT, GetVecSize(op)))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	cond = op & 0xF;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);

	/* First, let's get the trivial ones. */
	affected_bits = (1 << 4) | (1 << 5); /* 4 and 5 */

	MOVI2R(SCRATCH1, 0);
	for (i = 0; i < n; ++i)
	{
		/* Let's only handle the easy ones, and fall back on the interpreter for the rest. */
		CCFlags flag = CC_AL;

		switch (cond)
		{
		case VC_FL: /* c = 0; */
			break;

		case VC_TR: /* c = 1 */
			if (i == 0)
				MOVI2R(SCRATCH1, n == 1 ? 0x31 : 1);
			else
				ORRI2R(SCRATCH1, SCRATCH1, 1U << i, INVALID_REG);
			break;

		case VC_ES: /* c = my_isnan(s[i]) || my_isinf(s[i]); break;   // Tekken Dark Resurrection */
		case VC_NS: /* c = !(my_isnan(s[i]) || my_isinf(s[i])); break; */
			/* For these, we use the integer ALU as there is no support on ARM for testing for INF.
			 * Testing for nan or inf is the same as testing for &= 0x7F800000 == 0x7F800000.
			 * We need an extra temporary register so we store away SCRATCH1. */
			STR(INDEX_UNSIGNED, SCRATCH1, CTXREG, (int)offsetof(MIPSState, temp));
			fpr_map_V(sregs[i], 0);
			MOVI2R(SCRATCH1, 0x7F800000);
			FMOV(SCRATCH2, fpr_V(sregs[i]));
			AND(SCRATCH2, SCRATCH2, SCRATCH1);
			CMP(SCRATCH2, SCRATCH1); /* (SCRATCH2 & 0x7F800000) == 0x7F800000 */
			flag = cond == VC_ES ? CC_EQ : CC_NEQ;
			LDR(INDEX_UNSIGNED, SCRATCH1, CTXREG, (int)offsetof(MIPSState, temp));
			break;

		case VC_EI: /* c = my_isinf(s[i]); break; */
		case VC_NI: /* c = !my_isinf(s[i]); break; */
			/* |s| == inf, in the integer ALU like ES above. */
			STR(INDEX_UNSIGNED, SCRATCH1, CTXREG, (int)offsetof(MIPSState, temp));
			fpr_map_V(sregs[i], 0);
			FMOV(SCRATCH2, fpr_V(sregs[i]));
			ANDI2R(SCRATCH2, SCRATCH2, 0x7FFFFFFF, INVALID_REG);
			MOVI2R(SCRATCH1, 0x7F800000);
			CMP(SCRATCH2, SCRATCH1);
			flag = cond == VC_EI ? CC_EQ : CC_NEQ;
			LDR(INDEX_UNSIGNED, SCRATCH1, CTXREG, (int)offsetof(MIPSState, temp));
			break;

		case VC_EN: /* c = my_isnan(s[i]); break;  // Tekken 6 */
		case VC_NN: /* c = !my_isnan(s[i]); break; */
			/* Only s counts: comparing it with itself is unordered exactly when it's NaN. */
			fpr_map_V(sregs[i], 0);
			FCMP(fpr_V(sregs[i]), fpr_V(sregs[i]));
			flag = cond == VC_EN ? CC_VS : CC_VC; /* overflow = unordered */
			break;

		case VC_EQ: /* c = s[i] == t[i] */
			fpr_map_in_in_V(sregs[i], tregs[i]);
			FCMP(fpr_V(sregs[i]), fpr_V(tregs[i]));
			flag = CC_EQ;
			break;

		case VC_LT: /* c = s[i] < t[i] */
			fpr_map_in_in_V(sregs[i], tregs[i]);
			FCMP(fpr_V(sregs[i]), fpr_V(tregs[i]));
			flag = CC_LO;
			break;

		case VC_LE: /* c = s[i] <= t[i]; */
			fpr_map_in_in_V(sregs[i], tregs[i]);
			FCMP(fpr_V(sregs[i]), fpr_V(tregs[i]));
			flag = CC_LS;
			break;

		case VC_NE: /* c = s[i] != t[i] */
			fpr_map_in_in_V(sregs[i], tregs[i]);
			FCMP(fpr_V(sregs[i]), fpr_V(tregs[i]));
			flag = CC_NEQ;
			break;

		case VC_GE: /* c = s[i] >= t[i] */
			fpr_map_in_in_V(sregs[i], tregs[i]);
			FCMP(fpr_V(sregs[i]), fpr_V(tregs[i]));
			flag = CC_GE;
			break;

		case VC_GT: /* c = s[i] > t[i] */
			fpr_map_in_in_V(sregs[i], tregs[i]);
			FCMP(fpr_V(sregs[i]), fpr_V(tregs[i]));
			flag = CC_GT;
			break;

		case VC_EZ: /* c = s[i] == 0.0f || s[i] == -0.0f */
			fpr_map_V(sregs[i], 0);
			FCMP_0(fpr_V(sregs[i])); /* vcmp(sregs[i], #0.0) */
			flag = CC_EQ;
			break;

		case VC_NZ: /* c = s[i] != 0 */
			fpr_map_V(sregs[i], 0);
			FCMP_0(fpr_V(sregs[i])); /* vcmp(sregs[i], #0.0) */
			flag = CC_NEQ;
			break;

		default:
			DISABLE;
		}
		if (flag != CC_AL)
		{
			FixupBranch b = B_CC(InvertCond(flag));

			if (i == 0)
				MOVI2R(SCRATCH1, n == 1 ? 0x31 : 1);
			else
				ORRI2R(SCRATCH1, SCRATCH1, 1U << i, INVALID_REG);
			SetJumpTarget(b);
		}

		affected_bits |= 1 << i;
	}

	/* Aggregate the bits. Urgh, expensive. Can optimize for the case of one comparison, which is the most common
	 * after all. */
	if (n > 1)
	{
		FixupBranch skip1, skip2;

		CMP_I(SCRATCH1, affected_bits & 0xF, false);
		skip1 = B_CC(CC_NEQ);
		ORRI2R(SCRATCH1, SCRATCH1, 1 << 5, INVALID_REG);
		SetJumpTarget(skip1);

		CMP_I(SCRATCH1, 0, false);
		skip2 = B_CC(CC_EQ);
		ORRI2R(SCRATCH1, SCRATCH1, 1 << 4, INVALID_REG);
		SetJumpTarget(skip2);
	}

	gpr_map(MIPS_REG_VFPUCC, MAP_DIRTY);
	ANDI2R(gpr_R(MIPS_REG_VFPUCC), gpr_R(MIPS_REG_VFPUCC), ~affected_bits, SCRATCH2);
	ORR(gpr_R(MIPS_REG_VFPUCC), gpr_R(MIPS_REG_VFPUCC), SCRATCH1);

	fpr_release_locks();
}

void arm64_comp_Vcmov(void *jit, u32 op)
{
	VectorSize sz;
	int n, tf, imm3, i;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&arm64_js) || js_has_d_prefix(&arm64_js))
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);
	tf = (op >> 19) & 1;
	imm3 = (op >> 16) & 7;

	for (i = 0; i < n; ++i)
	{
		/* Simplification: Disable if overlap unsafe */
		if (!IsOverlapSafeAllowS(dregs[i], i, n, sregs, 0, NULL))
			DISABLE;
	}

	if (imm3 < 6)
	{
		FixupBranch b;
		/* Test one bit of CC. This bit decides whether none or all subregisters are copied. */
		fpr_map_lock_V(dregs, sz, MAP_DIRTY);
		fpr_map_lock_V(sregs, sz, 0);
		gpr_map(MIPS_REG_VFPUCC, 0);
		TSTI2R(gpr_R(MIPS_REG_VFPUCC), 1U << imm3, INVALID_REG);
		/* TODO: Use fsel? */
		b = B_CC(tf ? CC_NEQ : CC_EQ);
		for (i = 0; i < n; i++)
			FMOV(fpr_V(dregs[i]), fpr_V(sregs[i]));
		SetJumpTarget(b);
	}
	else
	{
		/* Look at the bottom four bits of CC to individually decide if the subregisters should be copied. */
		fpr_map_lock_V(dregs, sz, MAP_DIRTY);
		fpr_map_lock_V(sregs, sz, 0);
		gpr_map(MIPS_REG_VFPUCC, 0);
		for (i = 0; i < n; i++)
		{
			FixupBranch b;

			TSTI2R(gpr_R(MIPS_REG_VFPUCC), 1U << i, INVALID_REG);
			b = B_CC(tf ? CC_NEQ : CC_EQ);
			FMOV(fpr_V(dregs[i]), fpr_V(sregs[i]));
			SetJumpTarget(b);
		}
	}

	ApplyPrefixD(dregs, sz);
	fpr_release_locks();
}

void arm64_comp_Viim(void *jit, u32 op)
{
	u8 dreg;
	s32 imm;

	if (js_has_unknown_prefix(&arm64_js))
		DISABLE;

	GetVectorRegsPrefixD(&dreg, V_Single, _VT);

	imm = (s16)(op & 0xFFFF);
	fpr_map_V(dreg, MAP_NOINIT);
	MOVI2F(fpr_V(dreg), (float)imm, SCRATCH1, false);

	ApplyPrefixD(&dreg, V_Single);
	fpr_release_locks();
}

void arm64_comp_Vfim(void *jit, u32 op)
{
	u8 dreg;

	if (js_has_unknown_prefix(&arm64_js))
		DISABLE;

	GetVectorRegsPrefixD(&dreg, V_Single, _VT);

	fpr_map_V(dreg, MAP_NOINIT);
	MOVI2F(fpr_V(dreg), Float16ToFloat32((u16)(op & 0xFFFF)), SCRATCH1, false);

	ApplyPrefixD(&dreg, V_Single);
	fpr_release_locks();
}

void arm64_comp_Vcst(void *jit, u32 op)
{
	int conNum;
	VectorSize sz;
	int n;
	u8 dregs[4];
	int i;

	if (js_has_unknown_prefix(&arm64_js))
		DISABLE;

	conNum = (op >> 16) & 0x1f;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixD(dregs, sz, _VD);
	fpr_map_lock_V(dregs, sz, MAP_NOINIT);

	MOVP2R(SCRATCH1_64, &cst_constants[conNum]);
	LDR_F(32, INDEX_UNSIGNED, S0, SCRATCH1_64, 0);
	for (i = 0; i < n; ++i)
		FMOV(fpr_V(dregs[i]), S0);

	ApplyPrefixD(dregs, sz);
	fpr_release_locks();
}

/* A double is returned in the same register as the two: the sine is its lower half. */
static double sin_cos_pair(float angle, bool negate)
{
	union
	{
		double d;
		float f[2];
	} pair;

	vfpu_sincos(angle, &pair.f[0], &pair.f[1]);
	if (negate)
		pair.f[0] = -pair.f[0];
	return pair.d;
}

static double SinCos(float angle) { return sin_cos_pair(angle, false); }
static double SinCosNegSin(float angle) { return sin_cos_pair(angle, true); }

static void CompVrotShuffle(u8 *dregs, int imm, VectorSize sz, bool negSin)
{
	int n = GetNumVectorElements(sz);
	char what[4] = { '0', '0', '0', '0' };
	int i;

	if (((imm >> 2) & 3) == (imm & 3))
		for (i = 0; i < 4; i++)
			what[i] = 'S';
	what[(imm >> 2) & 3] = 'S';
	what[imm & 3] = 'C';

	fpr_map_lock_V(dregs, sz, MAP_NOINIT);
	for (i = 0; i < n; i++)
	{
		switch (what[i])
		{
		case 'C':
			FMOV(fpr_V(dregs[i]), S1);
			break;
		case 'S':
			if (negSin)
				FNEG(fpr_V(dregs[i]), S0);
			else
				FMOV(fpr_V(dregs[i]), S0);
			break;
		case '0':
		{
			MOVI2F(fpr_V(dregs[i]), 0.0f, INVALID_REG, false);
			break;
		}
		default:
			ERROR_LOG(LOG_JIT, "Bad what in vrot");
			break;
		}
	}
}

/* Very heavily used by FF:CC. Should be replaced by a fast approximation instead of
 * calling the math library. */
void arm64_comp_VRot(void *jit, u32 op)
{
	int vd, vs;
	VectorSize sz;
	int n;
	u8 dregs[4], dregs2[4];
	u32 nextOp;
	int vd2, imm2;
	u8 sreg;
	int i, imm;
	bool negSin1;

	/* VRot probably doesn't accept prefixes anyway.
	 * The prefixes apply to the sine but never to the cosine; leave that to the interpreter. */
	if (!js_has_no_prefix(&arm64_js))
		DISABLE;

	vd = _VD;
	vs = _VS;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	nextOp = mips_instruction_at(arm64_js.compilerPC + 4, false);
	vd2 = -1;
	imm2 = -1;
	if ((nextOp >> 26) == 60 && ((nextOp >> 21) & 0x1F) == 29 && _VS == MIPS_GET_VS(nextOp))
	{
		/* Pair of vrot. Let's join them. */
		vd2 = MIPS_GET_VD(nextOp);
		imm2 = (nextOp >> 16) & 0x1f;
		/* NOTICE_LOG(LOG_JIT, "Joint VFPU at %08x", js.blockStart); */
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

	imm = (op >> 16) & 0x1f;

	/* Values in S8-S15 survive the call, so only the rest is flushed. */
	gpr_flush_before_call();
	fpr_flush_before_call();

	/* Don't need to SaveStaticRegs here as long as they are all in callee-save regs - this callee won't read them. */

	negSin1 = (imm & 0x10) ? true : false;

	LoadVAfterCallFlush(S0, sreg);
	QuickCallFunction(SCRATCH2_64, negSin1 ? FN(SinCosNegSin) : FN(SinCos));
	/* Here, sin and cos are stored together in Q0.d. On ARM32 we could use it directly
	 * but with ARM64's register organization, we need to split it up. */
	INS(32, Q1, 0, Q0, 1);

	CompVrotShuffle(dregs, imm, sz, false);
	if (vd2 != -1)
	{
		/* If the negsin setting differs between the two joint invocations, we need to flip the second one. */
		bool negSin2 = (imm2 & 0x10) ? true : false;

		CompVrotShuffle(dregs2, imm2, sz, negSin1 != negSin2);
		arm64_eat_instruction(nextOp);
	}

	fpr_release_locks();
}

void arm64_comp_Vsgn(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 tempregs[4];
	int i;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&arm64_js))
		DISABLE;

	/* Vector extract sign: +1 or -1 with the sign of s, or 0 when s is zero or denormal. NaN
	 * keeps its sign bit, like the rest. */
	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	choose_temps(tempregs, dregs, sregs, NULL, n);

	MOVI2F(S1, FLT_MIN, SCRATCH1, false);
	MOVI2F(S2, 0.0f, SCRATCH1, false);
	for (i = 0; i < n; i++)
	{
		fpr_map_dirty_in_V(tempregs[i], sregs[i], true);
		/* MI (below the smallest normal) is false for NaN. */
		FABS(S0, fpr_V(sregs[i]));
		FCMP(S0, S1);
		FMOV(SCRATCH1, fpr_V(sregs[i]));
		ANDI2R(SCRATCH1, SCRATCH1, 0x80000000, INVALID_REG);
		ORRI2R(SCRATCH1, SCRATCH1, 0x3F800000, INVALID_REG);
		FMOV(S3, SCRATCH1);
		FCSEL(fpr_V(tempregs[i]), S2, S3, CC_MI);
	}

	write_back(dregs, tempregs, n);

	ApplyPrefixD(dregs, sz);
	fpr_release_locks();
}

void arm64_comp_Vocp(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 tempregs[4];
	int i;
	u8 sregs[4], tregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&arm64_js) || (arm64_js.prefixS & VFPU_NEGATE(1, 1, 1, 1)) != 0)
		DISABLE;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	/* This is a hack that modifies prefixes.  We eat them later, so just overwrite.
	 * S prefix forces the negate flags. */
	arm64_js.prefixS |= 0x000F0000;
	/* T prefix forces constants on and regnum to 1.
	 * That means negate still works, and abs activates a different constant. */
	arm64_js.prefixT = (arm64_js.prefixT & ~0x000000FF) | 0x00000055 | 0x0000F000;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	choose_temps(tempregs, dregs, sregs, NULL, n);

	for (i = 0; i < n; ++i)
	{
		fpr_map_dirty_in_in_V(tempregs[i], sregs[i], tregs[i], true);
		FADD(fpr_V(tempregs[i]), fpr_V(tregs[i]), fpr_V(sregs[i]));
	}

	write_back(dregs, tempregs, n);

	ApplyPrefixD(dregs, sz);

	fpr_release_locks();
}

void arm64_comp_ColorConv(void *jit, u32 op)
{
	int type;
	VectorSize isz, outSz;
	const ARM64Reg in = SCRATCH1, col = SCRATCH2;
	ARM64Reg t, word;
	int i, nOut;
	u8 sregs[4], dregs[4];

	if (js_has_unknown_prefix(&arm64_js) || !IsPrefixWithinSize(arm64_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&arm64_js))
		DISABLE;

	/* vt4444, vt5551, vt5650: four 8888 colors from a quad, whatever the size, into 16 bits each,
	 * two to a word. */
	type = (op >> 16) & 3;
	if (type == 0)
		DISABLE;
	isz = GetVecSize(op);
	outSz = isz == V_Single ? V_Single : V_Pair;

	GetVectorRegsPrefixS(sregs, V_Quad, _VS);
	GetVectorRegsPrefixD(dregs, outSz, _VD);

	t = gpr_lock_temp();
	word = gpr_lock_temp();
	/* Into S0-S1 first, since d may overlap s. */
	for (i = 0; i < 4; i++)
	{
		fpr_map_V(sregs[i], 0);
		FMOV(in, fpr_V(sregs[i]));
		switch (type)
		{
		case 1: /* 4444: the top four bits of each channel. */
			UBFX(col, in, 4, 4);
			UBFX(t, in, 12, 4);
			BFI(col, t, 4, 4);
			UBFX(t, in, 20, 4);
			BFI(col, t, 8, 4);
			UBFX(t, in, 28, 4);
			BFI(col, t, 12, 4);
			break;
		case 2: /* 5551 */
			UBFX(col, in, 3, 5);
			UBFX(t, in, 11, 5);
			BFI(col, t, 5, 5);
			UBFX(t, in, 19, 5);
			BFI(col, t, 10, 5);
			UBFX(t, in, 31, 1);
			BFI(col, t, 15, 1);
			break;
		case 3: /* 565, no alpha. */
			UBFX(col, in, 3, 5);
			UBFX(t, in, 10, 6);
			BFI(col, t, 5, 6);
			UBFX(t, in, 19, 5);
			BFI(col, t, 11, 5);
			break;
		}
		if ((i & 1) == 0)
			MOV(word, col);
		else
		{
			BFI(word, col, 16, 16);
			FMOV(S0 + i / 2, word);
		}
	}

	nOut = outSz == V_Single ? 1 : 2;
	for (i = 0; i < nOut; i++)
	{
		fpr_map_V(dregs[i], MAP_NOINIT);
		FMOV(fpr_V(dregs[i]), S0 + i);
	}

	ApplyPrefixD(dregs, outSz);
	fpr_release_locks();
	gpr_release_locks();
}

void arm64_comp_Vbfy(void *jit, u32 op)
{
	VectorSize sz;
	int n, subop, i;
	u8 sregs[4], dregs[4];

	/* The S prefix only reaches one side of the additions. */
	if (js_has_unknown_prefix(&arm64_js) || js_has_s_prefix(&arm64_js) || js_has_t_prefix(&arm64_js))
		DISABLE;

	/* Butterfly. vbfy1: d[2N] = s[2N] + s[2N+1], d[2N+1] = s[2N] - s[2N+1].
	 * vbfy2: d[0] = s[0] + s[2], d[1] = s[1] + s[3], d[2] = s[0] - s[2], d[3] = s[1] - s[3]. */
	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	subop = (op >> 16) & 0x1F;
	if (!(subop == 3 && n == 4) && !(subop == 2 && (n == 2 || n == 4)))
		DISABLE;

	GetVectorRegs(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	/* Into S0-S3 first, since d may overlap s. */
	fpr_map_lock_V(sregs, sz, 0);
	if (subop == 3)
	{
		FADD(S0, fpr_V(sregs[0]), fpr_V(sregs[2]));
		FADD(S1, fpr_V(sregs[1]), fpr_V(sregs[3]));
		FSUB(S2, fpr_V(sregs[0]), fpr_V(sregs[2]));
		FSUB(S3, fpr_V(sregs[1]), fpr_V(sregs[3]));
	}
	else
	{
		FADD(S0, fpr_V(sregs[0]), fpr_V(sregs[1]));
		FSUB(S1, fpr_V(sregs[0]), fpr_V(sregs[1]));
		if (n == 4)
		{
			FADD(S2, fpr_V(sregs[2]), fpr_V(sregs[3]));
			FSUB(S3, fpr_V(sregs[2]), fpr_V(sregs[3]));
		}
	}

	fpr_map_lock_V(dregs, sz, MAP_NOINIT);
	for (i = 0; i < n; i++)
		FMOV(fpr_V(dregs[i]), S0 + i);

	ApplyPrefixD(dregs, sz);
	fpr_release_locks();
}

#endif
