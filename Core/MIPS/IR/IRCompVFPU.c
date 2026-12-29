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

#include <string.h>

#include "Common/LogC.h"
#include "Common/Math/float_util.h"
#include "Core/CompatFlags.h"
#include "Core/MIPS/IR/IRFrontend.h"
#include "Core/MIPS/MIPSVFPUUtils.h"

#define vfpuBase 32 /* skip the FP registers */

static void ApplyVoffset(u8 regs[4], int count)
{
	int i;

	for (i = 0; i < count; i++)
		regs[i] = vfpuBase + voffset[regs[i]];
}

static bool IsConsecutive2(const u8 regs[2])
{
	return regs[1] == regs[0] + 1;
}

static bool IsConsecutive3(const u8 regs[3])
{
	return IsConsecutive2(regs) && regs[2] == regs[1] + 1;
}

static bool IsConsecutive4(const u8 regs[4])
{
	return IsConsecutive3(regs) && regs[3] == regs[2] + 1;
}

static bool IsVec2(VectorSize sz, const u8 regs[2])
{
	return sz == V_Pair && IsConsecutive2(regs) && (regs[0] & 1) == 0;
}

static bool IsVec4(VectorSize sz, const u8 regs[4])
{
	return sz == V_Quad && IsConsecutive4(regs) && (regs[0] & 3) == 0;
}

static bool IsVec3of4(VectorSize sz, const u8 regs[4])
{
	return sz == V_Triple && IsConsecutive3(regs) && (regs[0] & 3) == 0;
}

static bool IsMatrixVec4(MatrixSize sz, const u8 regs[16])
{
	if (sz != M_4x4)
		return false;
	if (!IsConsecutive4(&regs[0]) || (regs[0] & 3) != 0)
		return false;
	if (!IsConsecutive4(&regs[4]) || (regs[4] & 3) != 0)
		return false;
	if (!IsConsecutive4(&regs[8]) || (regs[8] & 3) != 0)
		return false;
	if (!IsConsecutive4(&regs[12]) || (regs[12] & 3) != 0)
		return false;
	return true;
}

/* The same of the columns of a transposed one */
static bool IsTransposedVec4(MatrixSize sz, const u8 regs[16])
{
	int i;

	if (sz != M_4x4)
		return false;
	for (i = 0; i < 4; i++)
	{
		if ((regs[i] & 3) != 0 || regs[i + 4] != regs[i] + 1 || regs[i + 8] != regs[i] + 2 || regs[i + 12] != regs[i] + 3)
			return false;
	}
	return true;
}

/* Vector regs can overlap in all sorts of swizzled ways: whether dreg can be written before the rest is read.
 * It may be sregs[di], for none that is -1. */
static bool IsLaneSafeAllowS(int dreg, int di, int sn, const u8 sregs[], int tn, const u8 tregs[])
{
	int i;

	for (i = 0; i < sn; i++)
	{
		if (sregs[i] == dreg && i != di)
			return false;
	}
	for (i = 0; i < tn; i++)
	{
		if (tregs[i] == dreg)
			return false;
	}

	/* Hurray, no overlap, we can write directly. */
	return true;
}

static bool IsOverlapSafe(int dn, const u8 dregs[], int sn, const u8 sregs[], int tn, const u8 tregs[])
{
	int i;

	for (i = 0; i < dn; i++)
	{
		if (!IsLaneSafeAllowS(dregs[i], -1, sn, sregs, tn, tregs))
			return false;
	}
	return true;
}

/* The registers to write to one by one: temporaries if an element would be gone before it's read */
static void GetSafeRegs(u8 out[4], int n, const u8 dregs[4], const u8 sregs[4])
{
	int i, j;

	memcpy(out, dregs, 4);
	for (i = 0; i < n; i++)
	{
		for (j = i + 1; j < n; j++)
		{
			if (dregs[i] == sregs[j])
			{
				for (i = 0; i < n; i++)
					out[i] = IRVTEMP_0 + i;
				return;
			}
		}
	}
}

static void MoveSafeRegs(int n, const u8 dregs[4], const u8 from[4])
{
	int i;

	for (i = 0; i < n; i++)
	{
		if (dregs[i] != from[i])
			ir_emit(IROP_FMov, dregs[i], from[i], 0, 0);
	}
}

/* True if the prefix only touches lanes the op has. A position past the size may only be the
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

void ir_comp_VPFX(void *jit, u32 op)
{
	/* This is how prefixes are typically set. */
	int data = op & 0xFFFFF;
	int regnum = (op >> 24) & 3;

	switch (regnum)
	{
	case 0: /* S */
		ir_js.prefixS = data;
		ir_js.prefixSFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	case 1: /* T */
		ir_js.prefixT = data;
		ir_js.prefixTFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	case 2: /* D */
		ir_js.prefixD = data & 0x00000FFF;
		ir_js.prefixDFlag = JIT_PREFIX_KNOWN_DIRTY;
		break;
	default:
		ERROR_LOG(LOG_CPU, "VPFX - bad regnum %i : data=%08x", regnum, data);
		break;
	}
}

static void InitRegs(u8 *vregs, int reg)
{
	vregs[0] = reg;
	vregs[1] = reg + 1;
	vregs[2] = reg + 2;
	vregs[3] = reg + 3;
}

static void ApplyPrefixST(u8 *vregs, u32 prefix, VectorSize sz, int tempReg)
{
	int n, i;
	u8 origV[4] = { 0 };
	static const float constantArray[8] = { 0.f, 1.f, 2.f, 0.5f, 3.f, 1.f / 3.f, 0.25f, 1.f / 6.f };

	if (prefix == 0xE4)
		return;

	n = GetNumVectorElements(sz);

	for (i = 0; i < n; i++)
		origV[i] = vregs[i];

	/* Some common vector prefixes */
	if (IsVec4(sz, vregs))
	{
		u32 zeroedLanes;
		int i;

		if (prefix == 0xF00E4)
		{
			InitRegs(vregs, tempReg);
			ir_emit(IROP_Vec4Neg, vregs[0], origV[0], 0, 0);
			return;
		}
		if (prefix == 0x00FE4)
		{
			InitRegs(vregs, tempReg);
			ir_emit(IROP_Vec4Abs, vregs[0], origV[0], 0, 0);
			return;
		}
		/* Pure shuffle */
		if (prefix == (prefix & 0xFF))
		{
			InitRegs(vregs, tempReg);
			ir_emit(IROP_Vec4Shuffle, vregs[0], origV[0], prefix, 0);
			return;
		}

		if ((prefix & 0x000FF000) == 0x0000F000)
		{
			/* Handle some easy and common cases. */
			int init = VEC4_AllZERO;
			bool useInit;

			switch (prefix & 0xFFF)
			{
			case 0x00:
				useInit = true;
				init = VEC4_AllZERO;
				break;
			case 0x01:
				useInit = true;
				init = VEC4_Set_1000;
				break;
			case 0x04:
				useInit = true;
				init = VEC4_Set_0100;
				break;
			case 0x10:
				useInit = true;
				init = VEC4_Set_0010;
				break;
			case 0x40:
				useInit = true;
				init = VEC4_Set_0001;
				break;
			case 0x55:
				useInit = true;
				init = VEC4_AllONE;
				break;
			default: useInit = false; break;
			}

			if (useInit)
			{
				InitRegs(vregs, tempReg);
				ir_emit(IROP_Vec4Init, vregs[0], (int)init, 0, 0);
				return;
			}
		}

		/* Check if we're just zeroing certain lanes - this is common. */
		zeroedLanes = 0;
		for (i = 0; i < 4; ++i)
		{
			int regnum = (prefix >> (i * 2)) & 3;
			int abs = (prefix >> (8 + i)) & 1;
			int negate = (prefix >> (16 + i)) & 1;
			int constants = (prefix >> (12 + i)) & 1;

			if (!constants && regnum == i && !abs && !negate)
				continue;
			if (constants && regnum == 0 && abs == 0 && !negate)
			{
				zeroedLanes |= 1 << i;
				continue;
			}

			/* Nope, it has something else going on. */
			zeroedLanes = (u32)-1;
			break;
		}

		if (zeroedLanes != (u32)-1)
		{
			InitRegs(vregs, tempReg);
			ir_emit(IROP_Vec4Init, vregs[0], (int)VEC4_AllZERO, 0, 0);
			ir_emit(IROP_Vec4Blend, vregs[0], origV[0], vregs[0], zeroedLanes);
			return;
		}
	}

	/* Alright, fall back to the generic approach. */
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
		vregs[i] = tempReg + i;
		if (!constants)
		{
			if (regnum >= n)
			{
				/* Depends on the op, but often zero. */
				ir_emit_float(vregs[i], 0.0f);
			}
			else if (abs)
			{
				/* Could have a FNAbs op, but probably not worth it. */
				ir_emit(IROP_FAbs, vregs[i], origV[regnum], 0, 0);
				if (negate)
					ir_emit(IROP_FNeg, vregs[i], vregs[i], 0, 0);
			}
			else
			{
				if (negate)
					ir_emit(IROP_FNeg, vregs[i], origV[regnum], 0, 0);
				else if (vregs[i] != origV[regnum])
					ir_emit(IROP_FMov, vregs[i], origV[regnum], 0, 0);
			}
		}
		else
		{
			if (negate)
				ir_emit_float(vregs[i], -constantArray[regnum + (abs << 2)]);
			else
				ir_emit_float(vregs[i], constantArray[regnum + (abs << 2)]);
		}
	}
}

static void GetVfpuRegs(u8 regs[4], VectorSize N, int vectorReg)
{
	GetVectorRegs(regs, N, vectorReg);
	ApplyVoffset(regs, N);
}

static void GetVfpuMatrixRegs(u8 regs[16], MatrixSize N, int matrixReg)
{
	int i;

	GetMatrixRegs(regs, N, matrixReg);
	for (i = 0; i < GetMatrixSide(N); i++)
		ApplyVoffset(regs + 4 * i, GetVectorSize(N));
}

static void GetVectorRegsPrefixS(u8 *regs, VectorSize sz, int vectorReg)
{
	GetVfpuRegs(regs, sz, vectorReg);
	ApplyPrefixST(regs, ir_js.prefixS, sz, IRVTEMP_PFX_S);
}
static void GetVectorRegsPrefixT(u8 *regs, VectorSize sz, int vectorReg)
{
	GetVfpuRegs(regs, sz, vectorReg);
	ApplyPrefixST(regs, ir_js.prefixT, sz, IRVTEMP_PFX_T);
}

static void GetVectorRegsPrefixD(u8 *regs, VectorSize sz, int vectorReg)
{
	int n, i;

	GetVfpuRegs(regs, sz, vectorReg);
	n = GetNumVectorElements(sz);
	if (ir_js.prefixD == 0)
		return;

	if (IsVec4(sz, regs) && js_write_mask(&ir_js) != 0 && ir_opts.preferVec4)
	{
		int i;

		/* Use temps for all, we'll blend in the end (keeping in Vec4.) */
		for (i = 0; i < 4; ++i)
			regs[i] = IRVTEMP_PFX_D + i;
		return;
	}

	for (i = 0; i < n; i++)
	{
		/* Hopefully this is rare, we'll just write it into a dumping ground reg. */
		if (js_masks_lane(&ir_js, i))
			regs[i] = IRVTEMP_PFX_D + i;
	}
}

static INLINE int GetDSat(int prefix, int i)
{
	return (prefix >> (i * 2)) & 3;
}

static void ApplyPrefixDMask(u8 *vregs, VectorSize sz, int vectorReg);

/* "D" prefix is really a post process. No need to allocate a temporary register (except
 * dummies to simulate writemask, which is done in GetVectorRegsPrefixD */
static void ApplyPrefixD(u8 *vregs, VectorSize sz, int vectorReg)
{
	int n, i;

	if (!ir_js.prefixD)
		return;

	ApplyPrefixDMask(vregs, sz, vectorReg);

	n = GetNumVectorElements(sz);
	for (i = 0; i < n; i++)
	{
		int sat;

		if (js_masks_lane(&ir_js, i))
			continue;
		sat = GetDSat(ir_js.prefixD, i);
		if (sat == 1)
		{
			/* clamped = x < 0 ? (x > 1 ? 1 : x) : x [0, 1] */
			ir_emit(IROP_FSat0_1, vregs[i], vregs[i], 0, 0);
		}
		else if (sat == 3)
			ir_emit(IROP_FSatMinus1_1, vregs[i], vregs[i], 0, 0);
	}
}

static void ApplyPrefixDMask(u8 *vregs, VectorSize sz, int vectorReg)
{
	if (IsVec4(sz, vregs) && js_write_mask(&ir_js) != 0 && ir_opts.preferVec4)
	{
		u8 origV[4];
		int i;

		GetVfpuRegs(origV, sz, vectorReg);

		/* Just keep the original values where it was masked. */
		ir_emit(IROP_Vec4Blend, origV[0], vregs[0], origV[0], js_write_mask(&ir_js));

		/* So that saturate works, change it back. */
		for (i = 0; i < 4; ++i)
			vregs[i] = origV[i];
	}
}

void ir_comp_SV(void *jit, u32 op)
{
	s32 offset = (signed short)(op & 0xFFFC);
	int vt = ((op >> 16) & 0x1f) | ((op & 3) << 5);
	int rs = _RS;

	if (ir_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only. */
		DISABLE;
	}

	switch (op >> 26)
	{
	case 50: /* lv.s */
		ir_emit(IROP_LoadFloat, vfpuBase + voffset[vt], rs, 0, offset);
		break;

	case 58: /* sv.s */
		ir_emit(IROP_StoreFloat, vfpuBase + voffset[vt], rs, 0, offset);
		break;

	default:
		INVALIDOP;
	}
}

enum
{
	LSV_INVALID,
	LSV_LVQ,
	LSV_SVQ,
	LSV_LVLQ,
	LSV_LVRQ,
	LSV_SVLQ,
	LSV_SVRQ
};

void ir_comp_SVQ(void *jit, u32 op)
{
	int imm = (signed short)(op & 0xFFFC);
	int vt = (((op >> 16) & 0x1f)) | ((op & 1) << 5);
	int rs = _RS;

	u8 vregs[4];
	int optype;

	GetVfpuRegs(vregs, V_Quad, vt);

	if (ir_js.kernelMode)
	{
		/* Send all memory accesses to the interpreter in kernel mode.
		 * TODO: Do something faster - but it hardly matters, currently this is VSH-only. */
		DISABLE;
	}

	optype = LSV_INVALID;
	switch (op >> 26)
	{
	case 54: optype = LSV_LVQ; break; /* lv.q */
	case 62: optype = LSV_SVQ; break; /* sv.q */
	case 53: /* lvl/lvr.q - highly unusual */
		optype = (op & 2) == 0 ? LSV_LVLQ : LSV_LVRQ;
		break;
	case 61: /* svl/svr.q - highly unusual */
		optype = (op & 2) == 0 ? LSV_SVLQ : LSV_SVRQ;
		break;
	}
	if (optype == LSV_INVALID)
		INVALIDOP;

	if ((optype == LSV_LVRQ || optype == LSV_SVRQ) && ir_opts.unalignedLoadStoreVec4)
	{
		/* We don't bother with an op for this, but we do fuse unaligned stores which happen. */
		u32 nextOp = mips_instruction_at(ir_js.compilerPC + 4, false);

		if ((nextOp ^ op) == 0x0000000E)
		{
			/* Okay, it's an svr.q/svl.q pair, same registers.  Treat as lv.q/sv.q. */
			ir_eat_instruction(nextOp);
			optype = optype == LSV_LVRQ ? LSV_LVQ : LSV_SVQ;
		}
	}

	switch (optype)
	{
	case LSV_LVQ:
		if (IsVec4(V_Quad, vregs))
			ir_emit(IROP_LoadVec4, vregs[0], rs, 0, imm);
		else
		{
			/* Fall back to individual reads for vertical vector stores. */
			if (!ir_opts.fastMemory)
				ir_emit(IROP_ValidateAddress128, 0, (u8)rs, 0, (u32)imm);
			ir_emit(IROP_LoadFloat, vregs[0], rs, 0, imm);
			ir_emit(IROP_LoadFloat, vregs[1], rs, 0, imm + 4);
			ir_emit(IROP_LoadFloat, vregs[2], rs, 0, imm + 8);
			ir_emit(IROP_LoadFloat, vregs[3], rs, 0, imm + 12);
		}
		break;

	case LSV_SVQ:
		if (IsVec4(V_Quad, vregs))
			ir_emit(IROP_StoreVec4, vregs[0], rs, 0, imm);
		else
		{
			/* Fall back to individual writes for vertical vector stores. */
			if (!ir_opts.fastMemory)
				ir_emit(IROP_ValidateAddress128, 0, (u8)rs, 1, (u32)imm);
			ir_emit(IROP_StoreFloat, vregs[0], rs, 0, imm);
			ir_emit(IROP_StoreFloat, vregs[1], rs, 0, imm + 4);
			ir_emit(IROP_StoreFloat, vregs[2], rs, 0, imm + 8);
			ir_emit(IROP_StoreFloat, vregs[3], rs, 0, imm + 12);
		}
		break;

	case LSV_LVLQ:
	case LSV_LVRQ:
	case LSV_SVLQ:
	case LSV_SVRQ:
		/* These are pretty uncommon unless paired (which would be caught above).
		 * Fall back to interpreter. */
		DISABLE;
		break;

	default:
		INVALIDOP;
	}
}

void ir_comp_VVectorInit(void *jit, u32 op)
{
	VectorSize sz;
	int type, vd, n;
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || js_has_s_prefix(&ir_js))
		DISABLE;

	/* Vector init
	 * d[N] = CONST[N]
	 * Note: probably implemented as vmov with prefix hack. */

	sz = GetVecSize(op);
	type = (op >> 16) & 0xF;
	vd = _VD;
	n = GetNumVectorElements(sz);
	GetVectorRegsPrefixD(dregs, sz, vd);

	if (IsVec4(sz, dregs))
		ir_emit(IROP_Vec4Init, dregs[0], (int)(type == 6 ? VEC4_AllZERO : VEC4_AllONE), 0, 0);
	else
	{
		int i;

		for (i = 0; i < n; i++)
			ir_emit_float(dregs[i], type == 6 ? 0.0f : 1.0f);
	}
	ApplyPrefixD(dregs, sz, vd);
}

void ir_comp_VIdt(void *jit, u32 op)
{
	int vd;
	VectorSize sz;
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || js_has_s_prefix(&ir_js))
		DISABLE;

	/* Vector identity row
	 * d[N] = IDENTITY[N,m]
	 * Note: probably implemented as vmov with prefix hack. */

	vd = _VD;
	sz = GetVecSize(op);
	GetVectorRegsPrefixD(dregs, sz, vd);

	if (IsVec4(sz, dregs))
	{
		int row = vd & 3;
		int init = VEC4_Set_1000 + row;

		ir_emit(IROP_Vec4Init, dregs[0], (int)init, 0, 0);
	}
	else
	{
		switch (sz)
		{
		case V_Pair:
			ir_emit_float(dregs[0], (vd & 1) == 0 ? 1.0f : 0.0f);
			ir_emit_float(dregs[1], (vd & 1) == 1 ? 1.0f : 0.0f);
			break;
		case V_Quad:
			ir_emit_float(dregs[0], (vd & 3) == 0 ? 1.0f : 0.0f);
			ir_emit_float(dregs[1], (vd & 3) == 1 ? 1.0f : 0.0f);
			ir_emit_float(dregs[2], (vd & 3) == 2 ? 1.0f : 0.0f);
			ir_emit_float(dregs[3], (vd & 3) == 3 ? 1.0f : 0.0f);
			break;
		default:
			INVALIDOP;
		}
	}

	ApplyPrefixD(dregs, sz, vd);
}

void ir_comp_VMatrixInit(void *jit, u32 op)
{
	MatrixSize sz = GetMtxSize(op);
	int vd, i;
	VectorSize vsz;
	u8 vecs[4];

	if (!js_has_no_prefix(&ir_js))
		DISABLE;

	/* Matrix init (weird prefixes)
	 * d[N,M] = CONST[N,M] */

	vd = _VD;
	if (!IsWholeMatrix(vd, sz))
		DISABLE;
	if (IsMatrixTransposed(vd))
	{
		/* All outputs are transpositionally symmetric, so should be fine. */
		vd = TransposeMatrixReg(vd, sz);
	}

	if (sz != M_4x4)
	{
		/* 3x3 is decently common.  It expands a lot, but let's set each. */
		u8 dregs[16];
		int n, y;

		GetVfpuMatrixRegs(dregs, sz, vd);

		/* TODO: It might be worth using Vec4Blend for 3x3 to mask w. */
		n = GetMatrixSide(sz);
		for (y = 0; y < n; ++y)
		{
			int x;

			for (x = 0; x < n; ++x)
			{
				switch ((op >> 16) & 0xF)
				{
				case 3: /* vmidt */
					if (x == 0 && y == 0)
						ir_emit_float(dregs[y * 4 + x], 1.0f);
					else if (x == y)
						ir_emit(IROP_FMov, dregs[y * 4 + x], dregs[0], 0, 0);
					else
						ir_emit_float(dregs[y * 4 + x], 0.0f);
					break;
				case 6: /* vmzero */
					/* Likely to be fast. */
					ir_emit_float(dregs[y * 4 + x], 0.0f);
					break;
				case 7: /* vmone */
					if (x == 0 && y == 0)
						ir_emit_float(dregs[y * 4 + x], 1.0f);
					else
						ir_emit(IROP_FMov, dregs[y * 4 + x], dregs[0], 0, 0);
					break;
				default:
					INVALIDOP;
				}
			}
		}
		return;
	}

	/* Not really about trying here, it will work if enabled. */
	vsz = GetVectorSize(sz);
	GetMatrixColumns(vd, sz, vecs);
	for (i = 0; i < 4; i++)
	{
		u8 vec[4];
		int init;

		GetVfpuRegs(vec, vsz, vecs[i]);
		/* As they are columns, they will be nicely consecutive. */
		switch ((op >> 16) & 0xF)
		{
		case 3:
			init = VEC4_Set_1000 + i;
			break;
		case 6:
			init = VEC4_AllZERO;
			break;
		case 7:
			init = VEC4_AllONE;
			break;
		default:
			INVALIDOP;
		}
		ir_emit(IROP_Vec4Init, vec[0], (int)init, 0, 0);
	}
}

void ir_comp_VHdp(void *jit, u32 op)
{
	int vd, vs, vt, n, i;
	VectorSize sz;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || js_has_s_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixT, GetVecSize(op)))
		DISABLE;

	/* Vector homogenous dot product
	 * d[0] = s[0 .. n-2] dot t[0 .. n-2] + t[n-1]
	 * Note: s[n-1] is ignored / treated as 1 via prefix override. */

	vd = _VD;
	vs = _VS;
	vt = _VT;
	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	if (ir_js.prefixS & (0x0101 << (8 + n - 1)))
		DISABLE;

	/* TODO: Force read one of them into regs? probably not. */
	GetVectorRegsPrefixS(sregs, sz, vs);
	GetVectorRegsPrefixT(tregs, sz, vt);
	GetVectorRegsPrefixD(dregs, V_Single, vd);

	ir_emit(IROP_FMul, IRVTEMP_0, sregs[0], tregs[0], 0);

	for (i = 1; i < n; i++)
	{
		if (i == n - 1)
			ir_emit(IROP_FAdd, IRVTEMP_0, IRVTEMP_0, tregs[i], 0);
		else
		{
			ir_emit(IROP_FMul, IRVTEMP_0 + 1, sregs[i], tregs[i], 0);
			ir_emit(IROP_FAdd, IRVTEMP_0, IRVTEMP_0, IRVTEMP_0 + 1, 0);
		}
	}

	ir_emit(IROP_FMov, dregs[0], IRVTEMP_0, 0, 0);
	ApplyPrefixD(dregs, V_Single, vd);
}

static const float vavg_table[4] = { 1.0f, 1.0f / 2.0f, 1.0f / 3.0f, 1.0f / 4.0f };

void ir_comp_Vhoriz(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&ir_js))
		DISABLE;

	/* Vector horizontal add
	 * d[0] = s[0] + ... s[n-1]
	 * Vector horizontal average
	 * d[0] = s[0] / n + ... s[n-1] / n
	 * Note: Both are implemented as dot products against generated constants. */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	/* Constants past the size are added too. */
	if (((ir_js.prefixS >> 12) & 15) >> n)
		DISABLE;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, V_Single, _VD);

	/* We have to start at +0.000 in case any values are -0.000. */
	ir_emit_float(IRVTEMP_0, 0.0f);
	if (n == 3 && ((op >> 16) & 31) == 7)
	{
		/* Thirds aren't exact, so each of them is rounded. */
		ir_emit_float(IRVTEMP_0 + 1, vavg_table[2]);
		for (i = 0; i < 3; i++)
		{
			ir_emit(IROP_FMul, IRVTEMP_0 + 2, sregs[i], IRVTEMP_0 + 1, 0);
			ir_emit(IROP_FAdd, i == 2 ? dregs[0] : IRVTEMP_0, IRVTEMP_0, IRVTEMP_0 + 2, 0);
		}
		ApplyPrefixD(dregs, V_Single, _VD);
		return;
	}
	for (i = 0; i < n; ++i)
		ir_emit(IROP_FAdd, IRVTEMP_0, IRVTEMP_0, sregs[i], 0);

	switch ((op >> 16) & 31)
	{
	case 6: /* vfad */
		ir_emit(IROP_FMov, dregs[0], IRVTEMP_0, 0, 0);
		break;
	case 7: /* vavg */
		ir_emit_float(IRVTEMP_0 + 1, vavg_table[n - 1]);
		ir_emit(IROP_FMul, dregs[0], IRVTEMP_0, IRVTEMP_0 + 1, 0);
		break;
	}

	ApplyPrefixD(dregs, V_Single, _VD);
}

void ir_comp_VDot(void *jit, u32 op)
{
	int vd, vs, vt, n, temp0, temp1, i;
	VectorSize sz;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(ir_js.prefixT, GetVecSize(op)))
		DISABLE;

	/* Vector dot product
	 * d[0] = s[0 .. n-1] dot t[0 .. n-1] */

	vd = _VD;
	vs = _VS;
	vt = _VT;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	/* Constants of both past the size are multiplied too. */
	if (((ir_js.prefixS & ir_js.prefixT) >> 12) >> n & 15)
		DISABLE;

	/* TODO: Force read one of them into regs? probably not. */
	GetVectorRegsPrefixS(sregs, sz, vs);
	GetVectorRegsPrefixT(tregs, sz, vt);
	GetVectorRegsPrefixD(dregs, V_Single, vd);

	if (IsVec4(sz, sregs) && IsVec4(sz, tregs))
	{
		if (IsLaneSafeAllowS(dregs[0], -1, n, sregs, n, tregs))
			ir_emit(IROP_Vec4Dot, dregs[0], sregs[0], tregs[0], 0);
		else
		{
			ir_emit(IROP_Vec4Dot, IRVTEMP_0, sregs[0], tregs[0], 0);
			ir_emit(IROP_FMov, dregs[0], IRVTEMP_0, 0, 0);
		}
		ApplyPrefixD(dregs, V_Single, vd);
		return;
	}
	else if (IsVec3of4(sz, sregs) && IsVec3of4(sz, tregs) && ir_opts.preferVec4Dot)
	{
		/* Note: this is often worse than separate muliplies and adds on x86. */
		if (IsLaneSafeAllowS(dregs[0], -1, n, tregs, 0, NULL) || sregs[0] == tregs[0])
		{
			/* Nice example of this in Fat Princess (US) in block 088181A0 (hot.)
			 * Create a temporary copy of S with the last element zeroed. */
			ir_emit(IROP_Vec4Init, IRVTEMP_0, (int)VEC4_AllZERO, 0, 0);
			ir_emit(IROP_Vec4Blend, IRVTEMP_0, IRVTEMP_0, sregs[0], 0x7);
			/* Now we can just dot like normal, with the last element effectively masked. */
			ir_emit(IROP_Vec4Dot, dregs[0], IRVTEMP_0, sregs[0] == tregs[0] ? IRVTEMP_0 : tregs[0], 0);
			ApplyPrefixD(dregs, V_Single, vd);
			return;
		}
	}

	temp0 = IRVTEMP_0;
	temp1 = IRVTEMP_0 + 1;
	ir_emit(IROP_FMul, temp0, sregs[0], tregs[0], 0);
	for (i = 1; i < n; i++)
	{
		ir_emit(IROP_FMul, temp1, sregs[i], tregs[i], 0);
		ir_emit(IROP_FAdd, i == (n - 1) ? dregs[0] : temp0, temp0, temp1, 0);
	}
	ApplyPrefixD(dregs, V_Single, vd);
}

enum
{
	VECDO3_INVALID,
	VECDO3_VADD,
	VECDO3_VSUB,
	VECDO3_VDIV,
	VECDO3_VMUL,
	VECDO3_VMIN,
	VECDO3_VMAX,
	VECDO3_VSGE,
	VECDO3_VSLT
};

void ir_comp_VecDo3(void *jit, u32 op)
{
	int type, n, i;
	VectorSize sz;
	bool allowSIMD;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[4];
	u8 tempregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(ir_js.prefixT, GetVecSize(op)))
		DISABLE;

	/* Vector arithmetic
	 * d[N] = OP(s[N], t[N]) (see below) */

	type = VECDO3_INVALID;
	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	/* Check that we can support the ops, and prepare temporary values for ops that need it. */
	switch (op >> 26)
	{
	case 24: /* VFPU0 */
		switch ((op >> 23) & 7)
		{
		case 0: type = VECDO3_VADD; break;
		case 1: type = VECDO3_VSUB; break;
		case 7: type = VECDO3_VDIV; break;
		default: INVALIDOP;
		}
		break;
	case 25: /* VFPU1 */
		switch ((op >> 23) & 7)
		{
		case 0: type = VECDO3_VMUL; break;
		default: INVALIDOP;
		}
		break;
	case 27: /* VFPU3 */
		switch ((op >> 23) & 7)
		{
		case 2: type = VECDO3_VMIN; break;
		case 3: type = VECDO3_VMAX; break;
		case 6: type = VECDO3_VSGE; break;
		case 7: type = VECDO3_VSLT; break;
		default: INVALIDOP;
		}
		break;
	default: INVALIDOP;
	}

	allowSIMD = true;
	switch (type)
	{
	case VECDO3_VADD:
	case VECDO3_VSUB:
	case VECDO3_VMUL:
		break;
	case VECDO3_VDIV:
		if (js_has_unknown_prefix(&ir_js) || (sz != V_Single && !js_has_no_prefix(&ir_js)))
			DISABLE;
		/* If it's single, we just need to check the prefixes are within the size. */
		if (!IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(ir_js.prefixT, GetVecSize(op)))
			DISABLE;
		break;
	case VECDO3_VMIN:
	case VECDO3_VMAX:
	case VECDO3_VSGE:
	case VECDO3_VSLT:
		allowSIMD = false;
		break;
	case VECDO3_INVALID: /* Can't happen, but to avoid compiler warnings */
		break;
	}

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	for (i = 0; i < n; i++)
	{
		if (!IsLaneSafeAllowS(dregs[i], -1, n, sregs, n, tregs))
			tempregs[i] = IRVTEMP_0 + i;
		else
			tempregs[i] = dregs[i];
	}

	/* If all three are consecutive 4, we're safe regardless of if we use temps so we should not check that here. */
	if (allowSIMD)
	{
		IROp opFunc = IROP_Nop;

		switch (type)
		{
		case VECDO3_VADD: /* vadd: d[i] = s[i] + t[i] */
			opFunc = IROP_Vec4Add;
			break;
		case VECDO3_VSUB: /* vsub: d[i] = s[i] - t[i] */
			opFunc = IROP_Vec4Sub;
			break;
		case VECDO3_VDIV: /* vdiv: d[i] = s[i] / t[i] */
			opFunc = IROP_Vec4Div;
			break;
		case VECDO3_VMUL: /* vmul: d[i] = s[i] * t[i] */
			opFunc = IROP_Vec4Mul;
			break;
		default:
			/* Leave it Nop, disabled below. */
			break;
		}

		if (IsVec4(sz, dregs) && IsVec4(sz, sregs) && IsVec4(sz, tregs))
		{
			if (opFunc != IROP_Nop)
				ir_emit(opFunc, dregs[0], sregs[0], tregs[0], 0);
			else
				DISABLE;
			ApplyPrefixD(dregs, sz, _VD);
			return;
		}
		else if (IsVec3of4(sz, dregs) && IsVec3of4(sz, sregs) && IsVec3of4(sz, tregs) && ir_opts.preferVec4)
		{
			/* This is actually pretty common.  Use a temp + blend.
			 * We could post-process this, but it's easier to do it here. */
			if (opFunc == IROP_Nop)
				DISABLE;
			ir_emit(opFunc, IRVTEMP_0, sregs[0], tregs[0], 0);
			ir_emit(IROP_Vec4Blend, dregs[0], dregs[0], IRVTEMP_0, 0x7);
			ApplyPrefixD(dregs, sz, _VD);
			return;
		}
	}

	if (type == VECDO3_VSGE || type == VECDO3_VSLT)
	{
		/* TODO: Consider a dedicated op?  For now, we abuse FpCond a bit. */
		ir_emit(IROP_FpCondToReg, IRTEMP_0, 0, 0, 0);
	}

	for (i = 0; i < n; ++i)
	{
		switch (type)
		{
		case VECDO3_VADD: /* vadd: d[i] = s[i] + t[i] */
			ir_emit(IROP_FAdd, tempregs[i], sregs[i], tregs[i], 0);
			break;
		case VECDO3_VSUB: /* vsub: d[i] = s[i] - t[i] */
			ir_emit(IROP_FSub, tempregs[i], sregs[i], tregs[i], 0);
			break;
		case VECDO3_VDIV: /* vdiv: d[i] = s[i] / t[i] */
			ir_emit(IROP_FDiv, tempregs[i], sregs[i], tregs[i], 0);
			break;
		case VECDO3_VMUL: /* vmul: d[i] = s[i] * t[i] */
			ir_emit(IROP_FMul, tempregs[i], sregs[i], tregs[i], 0);
			break;
		case VECDO3_VMIN: /* vmin */
			ir_emit(IROP_FMin, tempregs[i], sregs[i], tregs[i], 0);
			break;
		case VECDO3_VMAX: /* vmax */
			ir_emit(IROP_FMax, tempregs[i], sregs[i], tregs[i], 0);
			break;
		case VECDO3_VSGE: /* vsge */
			ir_emit(IROP_FCmp, (int)IRFCMP_LessUnordered, sregs[i], tregs[i], 0);
			ir_emit(IROP_FpCondToReg, IRTEMP_1, 0, 0, 0);
			ir_emit(IROP_XorConst, IRTEMP_1, IRTEMP_1, 0, 1);
			ir_emit(IROP_FMovFromGPR, tempregs[i], IRTEMP_1, 0, 0);
			ir_emit(IROP_FCvtSW, tempregs[i], tempregs[i], 0, 0);
			break;
		case VECDO3_VSLT: /* vslt */
			ir_emit(IROP_FCmp, (int)IRFCMP_LessOrdered, sregs[i], tregs[i], 0);
			ir_emit(IROP_FpCondToReg, IRTEMP_1, 0, 0, 0);
			ir_emit(IROP_FMovFromGPR, tempregs[i], IRTEMP_1, 0, 0);
			ir_emit(IROP_FCvtSW, tempregs[i], tempregs[i], 0, 0);
			break;
		case VECDO3_INVALID: /* Can't happen, but to avoid compiler warnings */
			break;
		}
	}

	if (type == VECDO3_VSGE || type == VECDO3_VSLT)
		ir_emit(IROP_FpCondFromReg, 0, IRTEMP_0, 0, 0);

	for (i = 0; i < n; i++)
	{
		if (dregs[i] != tempregs[i])
			ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
	}

	ApplyPrefixD(dregs, sz, _VD);
}

void ir_comp_VV2Op(void *jit, u32 op)
{
	int optype, vs, vd, n, i;
	VectorSize sz;
	u8 sregs[4] = { 0 }, dregs[4] = { 0 };
	bool usingTemps, canSIMD;
	u8 tempregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)))
		DISABLE;

	optype = (op >> 16) & 0x1f;
	if (optype == 1 || optype == 2)
	{
		/* D prefix is fine for these, and used sometimes. */
		if (js_has_s_prefix(&ir_js))
			DISABLE;
	}
	else if (optype == 5 && js_has_d_prefix(&ir_js))
		DISABLE;

	/* Vector unary operation
	 * d[N] = OP(s[N]) (see below) */

	vs = _VS;
	vd = _VD;
	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	if (optype >= 16 && !js_has_no_prefix(&ir_js))
	{
		/* Many of these apply the D prefix strangely or override parts of the S prefix. */
		if (js_has_unknown_prefix(&ir_js) || sz != V_Single)
			DISABLE;
		/* If it's single, we just need to check the prefixes are within the size. */
		if (!IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)))
			DISABLE;
		/* The negative ones seem to use negate flags as a prefix hack. */
		if (optype >= 24 && (ir_js.prefixS & 0x000F0000) != 0)
			DISABLE;
	}

	/* Pre-processing: Eliminate silly no-op VMOVs, common in Wipeout Pure */
	if (optype == 0 && vs == vd && js_has_no_prefix(&ir_js))
		return;

	GetVectorRegsPrefixS(sregs, sz, vs);
	GetVectorRegsPrefixD(dregs, sz, vd);

	usingTemps = false;
	for (i = 0; i < n; ++i)
	{
		if (!IsLaneSafeAllowS(dregs[i], i, n, sregs, 0, NULL))
		{
			usingTemps = true;
			tempregs[i] = IRVTEMP_0 + i;
		}
		else
			tempregs[i] = dregs[i];
	}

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

	if (canSIMD && !usingTemps)
	{
		IROp irop = IROP_Nop;

		switch (optype)
		{
		case 0: /* vmov */
			irop = IROP_Vec4Mov;
			break;
		case 1: /* vabs */
			irop = IROP_Vec4Abs;
			break;
		case 2: /* vneg */
			irop = IROP_Vec4Neg;
			break;
		}
		if (IsVec4(sz, sregs) && IsVec4(sz, dregs) && irop != IROP_Nop)
		{
			ir_emit(irop, dregs[0], sregs[0], 0, 0);
			ApplyPrefixD(dregs, sz, vd);
			return;
		}
		else if (IsVec3of4(sz, sregs) && IsVec3of4(sz, dregs) && irop != IROP_Nop && ir_opts.preferVec4)
		{
			/* This is a simple case of vmov.t, just blend. */
			if (irop == IROP_Vec4Mov)
				ir_emit(IROP_Vec4Blend, dregs[0], dregs[0], sregs[0], 0x7);
			else
			{
				ir_emit(irop, IRVTEMP_0, sregs[0], 0, 0);
				ir_emit(IROP_Vec4Blend, dregs[0], dregs[0], IRVTEMP_0, 0x7);
			}
			ApplyPrefixD(dregs, sz, vd);
			return;
		}
	}

	for (i = 0; i < n; ++i)
	{
		switch (optype)
		{
		case 0: /* vmov: d[i] = s[i] */
			/* Probably for swizzle. */
			if (tempregs[i] != sregs[i])
				ir_emit(IROP_FMov, tempregs[i], sregs[i], 0, 0);
			break;
		case 1: /* vabs: d[i] = fabsf(s[i]) */
			ir_emit(IROP_FAbs, tempregs[i], sregs[i], 0, 0);
			break;
		case 2: /* vneg: d[i] = -s[i] */
			ir_emit(IROP_FNeg, tempregs[i], sregs[i], 0, 0);
			break;
		case 4: /* vsat0: if (s[i] < 0) d[i] = 0; else {if(s[i] > 1.0f) d[i] = 1.0f; else d[i] = s[i];} */
			ir_emit(IROP_FSat0_1, tempregs[i], sregs[i], 0, 0);
			break;
		case 5: /* vsat1: if (s[i] < -1.0f) d[i] = -1.0f; else {if(s[i] > 1.0f) d[i] = 1.0f; else d[i] = s[i];} */
			ir_emit(IROP_FSatMinus1_1, tempregs[i], sregs[i], 0, 0);
			break;
		case 16: /* vrcp: d[i] = 1.0f / s[i] */
			ir_emit(IROP_FRecip, tempregs[i], sregs[i], 0, 0);
			break;
		case 17: /* vrsq: d[i] = 1.0f / sqrtf(s[i]) */
			ir_emit(IROP_FRSqrt, tempregs[i], sregs[i], 0, 0);
			break;
		case 18: /* vsin: d[i] = sinf((float)M_PI_2 * s[i]) */
			ir_emit(IROP_FSin, tempregs[i], sregs[i], 0, 0);
			break;
		case 19: /* vcos: d[i] = cosf((float)M_PI_2 * s[i]) */
			ir_emit(IROP_FCos, tempregs[i], sregs[i], 0, 0);
			break;
		case 20: /* vexp2: d[i] = powf(2.0f, s[i]) */
			ir_emit(IROP_FExp2, tempregs[i], sregs[i], 0, 0);
			break;
		case 21: /* vlog2: d[i] = logf(s[i])/log(2.0f) */
			ir_emit(IROP_FLog2, tempregs[i], sregs[i], 0, 0);
			break;
		case 22: /* vsqrt: d[i] = sqrtf(s[i]) */
			ir_emit(IROP_FVSqrt, tempregs[i], sregs[i], 0, 0);
			break;
		case 23: /* vasin: d[i] = asinf(s[i]) / M_PI_2 */
			ir_emit(IROP_FAsin, tempregs[i], sregs[i], 0, 0);
			break;
		case 24: /* vnrcp: d[i] = -1.0f / s[i] */
			ir_emit(IROP_FRecip, tempregs[i], sregs[i], 0, 0);
			ir_emit(IROP_FNeg, tempregs[i], tempregs[i], 0, 0);
			break;
		case 26: /* vnsin: d[i] = -sinf((float)M_PI_2 * s[i]) */
			ir_emit(IROP_FSin, tempregs[i], sregs[i], 0, 0);
			ir_emit(IROP_FNeg, tempregs[i], tempregs[i], 0, 0);
			break;
		case 28: /* vrexp2: d[i] = 1.0f / expf(s[i] * (float)M_LOG2E) */
			/* exp2(-x), as vfpu_rexp2 computes it. */
			ir_emit(IROP_FNeg, tempregs[i], sregs[i], 0, 0);
			ir_emit(IROP_FExp2, tempregs[i], tempregs[i], 0, 0);
			break;
		default:
			INVALIDOP;
		}
	}
	for (i = 0; i < n; i++)
	{
		if (dregs[i] != tempregs[i])
			ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
	}

	ApplyPrefixD(dregs, sz, vd);
}

void ir_comp_Vi2f(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 imm;
	u8 sregs[4];
	u8 dregs[4];
	u8 tempregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)))
		DISABLE;

	/* Vector integer to float
	 * d[N] = (float)(S[N]) * mult */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	imm = (op >> 16) & 0x1f;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);
	GetSafeRegs(tempregs, n, dregs, sregs);

	for (i = 0; i < n; i++)
	{
		if (imm == 0)
			ir_emit(IROP_FCvtSW, tempregs[i], sregs[i], 0, 0);
		else
			ir_emit(IROP_FCvtScaledSW, tempregs[i], sregs[i], imm, 0);
	}
	MoveSafeRegs(n, dregs, tempregs);
	ApplyPrefixD(dregs, sz, _VD);
}

void ir_comp_Vh2f(void *jit, u32 op)
{
	VectorSize sz, outsize;
	int nOut, i;
	u8 sregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)))
		DISABLE;

	/* Vector expand half to float
	 * d[N*2] = (float)(lowerhalf(s[N])), d[N*2+1] = (float)(upperhalf(s[N]))
	 * Sizes above pair act like pair. */
	sz = GetVecSize(op);
	outsize = sz == V_Single ? V_Pair : V_Quad;
	nOut = GetNumVectorElements(outsize);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, outsize, _VD);

	/* Through temps, since d may overlap s. */
	for (i = 0; i < nOut; i++)
		ir_emit(IROP_FHalfToFloat, IRVTEMP_0 + i, sregs[i / 2], i & 1, 0);
	for (i = 0; i < nOut; i++)
		ir_emit(IROP_FMov, dregs[i], IRVTEMP_0 + i, 0, 0);

	ApplyPrefixD(dregs, outsize, _VD);
}

void ir_comp_Vf2i(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 imm, rmode;
	u8 sregs[4];
	u8 dregs[4];
	u8 tempregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || (ir_js.prefixD & 0xFF) != 0)
		DISABLE;

	/* Vector float to integer
	 * d[N] = (int)(S[N] * mult)
	 * Note: saturates on overflow. */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	imm = (op >> 16) & 0x1f;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);
	GetSafeRegs(tempregs, n, dregs, sregs);

	/* Same values as FCR31. */
	rmode = (op >> 21) & 3;
	if (((op >> 21) & 0x1C) != 0x10)
		INVALIDOP;

	if (imm != 0)
	{
		int i;

		for (i = 0; i < n; i++)
			ir_emit(IROP_FCvtScaledWS, tempregs[i], sregs[i], imm | (rmode << 6), 0);
	}
	else
	{
		int i;

		for (i = 0; i < n; i++)
		{
			switch (rmode)
			{
			case IRROUND_RINT_0: /* vf2in */
				ir_emit(IROP_FRound, tempregs[i], sregs[i], 0, 0);
				break;

			case IRROUND_CAST_1: /* vf2iz */
				ir_emit(IROP_FTrunc, tempregs[i], sregs[i], 0, 0);
				break;

			case IRROUND_CEIL_2: /* vf2iu */
				ir_emit(IROP_FCeil, tempregs[i], sregs[i], 0, 0);
				break;

			case IRROUND_FLOOR_3: /* vf2id */
				ir_emit(IROP_FFloor, tempregs[i], sregs[i], 0, 0);
				break;

			default:
				INVALIDOP;
			}
		}
	}

	MoveSafeRegs(n, dregs, tempregs);
	ApplyPrefixDMask(dregs, sz, _VD);
}

void ir_comp_Mftv(void *jit, u32 op)
{
	/* Vector move from VFPU / from VFPU ctrl (no prefixes)
	 * gpr = S
	 * gpr = VFPU_CTRL[i] */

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
				ir_emit(IROP_FMovToGPR, rt, vfpuBase + voffset[imm], 0, 0);
			}
			else
			{
				switch (imm - 128)
				{
				case VFPU_CTRL_DPREFIX:
				case VFPU_CTRL_SPREFIX:
				case VFPU_CTRL_TPREFIX:
					ir_flush_prefix();
					break;
				}
				if (imm - 128 < VFPU_CTRL_MAX)
					ir_emit(IROP_VfpuCtrlToReg, rt, imm - 128, 0, 0);
				else
					INVALIDOP;
			}
		}
		break;

	case 7: /* mtv */
		if (imm < 128)
			ir_emit(IROP_FMovFromGPR, vfpuBase + voffset[imm], rt, 0, 0);
		else if ((imm - 128) < VFPU_CTRL_MAX)
		{
			u32 mask;

			if (GetVFPUCtrlMask(imm - 128, &mask))
			{
				u32 setBits = GetVFPUCtrlSetBits(imm - 128);

				if (mask != 0xFFFFFFFF || setBits != 0)
				{
					ir_emit(IROP_AndConst, IRTEMP_0, rt, 0, mask);
					if (setBits != 0)
						ir_emit(IROP_OrConst, IRTEMP_0, IRTEMP_0, 0, setBits);
					ir_emit(IROP_SetCtrlVFPUReg, imm - 128, IRTEMP_0, 0, 0);
				}
				else
					ir_emit(IROP_SetCtrlVFPUReg, imm - 128, rt, 0, 0);
			}

			if (imm - 128 == VFPU_CTRL_SPREFIX)
			{
				ir_js.prefixSFlag = JIT_PREFIX_UNKNOWN;
				ir_js.blockWrotePrefixes = true;
			}
			else if (imm - 128 == VFPU_CTRL_TPREFIX)
			{
				ir_js.prefixTFlag = JIT_PREFIX_UNKNOWN;
				ir_js.blockWrotePrefixes = true;
			}
			else if (imm - 128 == VFPU_CTRL_DPREFIX)
			{
				ir_js.prefixDFlag = JIT_PREFIX_UNKNOWN;
				ir_js.blockWrotePrefixes = true;
			}
		}
		else
			INVALIDOP;
		break;

	default:
		INVALIDOP;
	}
}

void ir_comp_Vmfvc(void *jit, u32 op)
{
	/* Vector Move from vector control reg (no prefixes)
	 * D[0] = VFPU_CTRL[i] */

	int vd = _VD;
	int imm = (op >> 8) & 0x7F;
	if (imm < VFPU_CTRL_MAX)
	{
		switch (imm)
		{
		case VFPU_CTRL_DPREFIX:
		case VFPU_CTRL_SPREFIX:
		case VFPU_CTRL_TPREFIX:
			/* In case we have a saved prefix. */
			ir_flush_prefix();
			break;
		}
		ir_emit(IROP_VfpuCtrlToReg, IRTEMP_0, imm, 0, 0);
		ir_emit(IROP_FMovFromGPR, vfpuBase + voffset[vd], IRTEMP_0, 0, 0);
	}
	else
		INVALIDOP;
}

void ir_comp_Vmtvc(void *jit, u32 op)
{
	/* Vector Move to vector control reg (no prefixes)
	 * VFPU_CTRL[i] = S[0] */

	int vs = _VS;
	int imm = op & 0xFF;
	if (imm < VFPU_CTRL_MAX)
	{
		u32 mask;

		if (GetVFPUCtrlMask(imm, &mask))
		{
			u32 setBits = GetVFPUCtrlSetBits(imm);

			if (mask != 0xFFFFFFFF || setBits != 0)
			{
				ir_emit(IROP_FMovToGPR, IRTEMP_0, vfpuBase + voffset[vs], 0, 0);
				ir_emit(IROP_AndConst, IRTEMP_0, IRTEMP_0, 0, mask);
				if (setBits != 0)
					ir_emit(IROP_OrConst, IRTEMP_0, IRTEMP_0, 0, setBits);
				ir_emit(IROP_SetCtrlVFPUReg, imm, IRTEMP_0, 0, 0);
			}
			else
				ir_emit(IROP_SetCtrlVFPUFReg, imm, vfpuBase + voffset[vs], 0, 0);
		}
		if (imm == VFPU_CTRL_SPREFIX)
		{
			ir_js.prefixSFlag = JIT_PREFIX_UNKNOWN;
			ir_js.blockWrotePrefixes = true;
		}
		else if (imm == VFPU_CTRL_TPREFIX)
		{
			ir_js.prefixTFlag = JIT_PREFIX_UNKNOWN;
			ir_js.blockWrotePrefixes = true;
		}
		else if (imm == VFPU_CTRL_DPREFIX)
		{
			ir_js.prefixDFlag = JIT_PREFIX_UNKNOWN;
			ir_js.blockWrotePrefixes = true;
		}
	}
	else
		INVALIDOP;
}

void ir_comp_Vmmov(void *jit, u32 op)
{
	int vs, vd, n, a;
	MatrixSize sz;
	u8 sregs[16];
	u8 dregs[16];

	if (!js_has_no_prefix(&ir_js))
		DISABLE;

	/* Matrix move (weird prefixes)
	 * D[N,M] = S[N,M] */

	vs = _VS;
	vd = _VD;
	/* This probably ignores prefixes for all sane intents and purposes. */
	if (vs == vd)
	{
		/* A lot of these no-op matrix moves in Wipeout... Just drop the instruction entirely. */
		return;
	}

	sz = GetMtxSize(op);
	n = GetMatrixSide(sz);

	if (!IsWholeMatrix(vs, sz) || !IsWholeMatrix(vd, sz))
		DISABLE;

	GetVfpuMatrixRegs(sregs, sz, vs);
	GetVfpuMatrixRegs(dregs, sz, vd);

	switch (GetMatrixOverlap(vs, vd, sz))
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
	if (IsMatrixTransposed(vd) == IsMatrixTransposed(vs) && sz == M_4x4)
	{
		u8 scols[4];
		u8 dcols[4];
		int i;

		/* Untranspose both matrices */
		if (IsMatrixTransposed(vd))
		{
			vd = TransposeMatrixReg(vd, sz);
			vs = TransposeMatrixReg(vs, sz);
		}
		/* Get the columns */
		GetMatrixColumns(vs, sz, scols);
		GetMatrixColumns(vd, sz, dcols);
		for (i = 0; i < 4; i++)
		{
			u8 svec[4], dvec[4];

			GetVfpuRegs(svec, GetVectorSize(sz), scols[i]);
			GetVfpuRegs(dvec, GetVectorSize(sz), dcols[i]);
			ir_emit(IROP_Vec4Mov, dvec[0], svec[0], 0, 0);
		}
		return;
	}
	for (a = 0; a < n; a++)
	{
		int b;

		for (b = 0; b < n; b++)
		{
			if (dregs[a * 4 + b] != sregs[a * 4 + b])
				ir_emit(IROP_FMov, dregs[a * 4 + b], sregs[a * 4 + b], 0, 0);
		}
	}
}

void ir_comp_Vmscl(void *jit, u32 op)
{
	int vs, vd, vt, n, a;
	MatrixSize sz;
	u8 sregs[16];
	u8 dregs[16];
	u8 tregs[4];

	if (!js_has_no_prefix(&ir_js))
		DISABLE;

	/* Matrix scale, matrix by scalar (weird prefixes)
	 * d[N,M] = s[N,M] * t[0]
	 * Note: behaves just slightly differently than a series of vscls. */

	vs = _VS;
	vd = _VD;
	vt = _VT;

	sz = GetMtxSize(op);
	n = GetMatrixSide(sz);
	if (!IsWholeMatrix(vs, sz) || !IsWholeMatrix(vd, sz))
		DISABLE;

	/* The entire matrix is scaled equally, so transpose doesn't matter.  Let's normalize. */
	if (IsMatrixTransposed(vs) && IsMatrixTransposed(vd))
	{
		vs = TransposeMatrixReg(vs, sz);
		vd = TransposeMatrixReg(vd, sz);
	}

	GetVfpuMatrixRegs(sregs, sz, vs);
	GetVfpuMatrixRegs(dregs, sz, vd);
	GetVfpuRegs(tregs, V_Single, vt);

	if (sz == M_4x4 && GetMtx(vt) != GetMtx(vd) && !IsMatrixTransposed(vs) && !IsMatrixTransposed(vd))
	{
		int i;

		for (i = 0; i < n; ++i)
			ir_emit(IROP_Vec4Scale, dregs[i * 4], sregs[i * 4], tregs[0], 0);
		return;
	}

	/* Element by element otherwise, which works for any size and transposition. A source that
	 * partly overlaps the destination would be read after it's written, though. */
	if (vs != vd && GetMatrixOverlap(vs, vd, sz) != OVERLAP_NONE)
		DISABLE;
	/* The scale can be part of the destination, so keep a copy. */
	ir_emit(IROP_FMov, IRVTEMP_0, tregs[0], 0, 0);
	for (a = 0; a < n; a++)
	{
		int b;

		for (b = 0; b < n; b++)
			ir_emit(IROP_FMul, dregs[a * 4 + b], sregs[a * 4 + b], IRVTEMP_0, 0);
	}
}

void ir_comp_VScl(void *jit, u32 op)
{
	VectorSize sz;
	int n, vs, vd, vt, i;
	u8 sregs[4];
	u8 dregs[4];
	u8 treg[4];
	bool overlap;
	u8 tempregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&ir_js))
		DISABLE;

	/* Vector scale, vector by scalar
	 * d[N] = s[N] * t[0] */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	vs = _VS;
	vd = _VD;
	vt = _VT;
	GetVectorRegsPrefixS(sregs, sz, vs);
	/* T prefixes handled by interp. */
	GetVfpuRegs(treg, V_Single, vt);
	GetVectorRegsPrefixD(dregs, sz, vd);

	overlap = false;
	/* For prefixes to work, we just have to ensure that none of the output registers spill
	 * and that there's no overlap. */
	memcpy(tempregs, dregs, sizeof(tempregs));
	for (i = 0; i < n; ++i)
	{
		/* Conservative, can be improved */
		if (treg[0] == dregs[i] || !IsLaneSafeAllowS(dregs[i], -1, n, sregs, 0, NULL))
		{
			/* Need to use temp regs */
			tempregs[i] = IRVTEMP_0 + i;
			overlap = true;
		}
	}

	if (!overlap || (vs == vd && IsLaneSafeAllowS(treg[0], -1, n, dregs, 0, NULL)))
	{
		if (IsVec4(sz, sregs) && IsVec4(sz, dregs))
		{
			ir_emit(IROP_Vec4Scale, dregs[0], sregs[0], treg[0], 0);
			ApplyPrefixD(dregs, sz, vd);
			return;
		}
		else if (IsVec3of4(sz, sregs) && IsVec3of4(sz, dregs) && ir_opts.preferVec4)
		{
			ir_emit(IROP_Vec4Scale, IRVTEMP_0, sregs[0], treg[0], 0);
			ir_emit(IROP_Vec4Blend, dregs[0], dregs[0], IRVTEMP_0, 0x7);
			ApplyPrefixD(dregs, sz, vd);
			return;
		}
	}

	for (i = 0; i < n; i++)
		ir_emit(IROP_FMul, tempregs[i], sregs[i], treg[0], 0);

	for (i = 0; i < n; i++)
	{
		/* All must be mapped for prefixes to work. */
		if (dregs[i] != tempregs[i])
			ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
	}

	ApplyPrefixD(dregs, sz, vd);
}

/* This may or may not be a win when using the IR interpreter...
 * Many more instructions to interpret. */
void ir_comp_Vmmul(void *jit, u32 op)
{
	MatrixSize sz;
	int n, vs, vd, vt, temp0, temp1, a;
	MatrixOverlapType soverlap, toverlap;
	u8 sregs[16];
	u8 tregs[16];
	u8 dregs[16];

	if (!js_has_no_prefix(&ir_js))
		DISABLE;

	if (psp_compat_flags()->MoreAccurateVMMUL)
	{
		/* Fall back to interpreter, which has the accurate implementation.
		 * Later we might do something more optimized here. */
		DISABLE;
	}

	/* Matrix multiply (weird prefixes)
	 * D[0 .. N, 0 .. M] = S[0 .. N, 0 .. M]' * T[0 .. N, 0 .. M]
	 * Note: Behaves as if it's implemented through a series of vdots.
	 * Important: this is a matrix multiply with a pre-transposed S. */

	sz = GetMtxSize(op);
	n = GetMatrixSide(sz);

	vs = _VS;
	vd = _VD;
	vt = _VT;
	if (!IsWholeMatrix(vs, sz) || !IsWholeMatrix(vd, sz) || !IsWholeMatrix(vt, sz))
		DISABLE;
	soverlap = GetMatrixOverlap(vs, vd, sz);
	toverlap = GetMatrixOverlap(vt, vd, sz);

	/* A very common arrangment. Rearrange to something we can handle. */
	if (IsMatrixTransposed(vd))
	{
		/* Matrix identity says (At * Bt) = (B * A)t
		 * D = S * T
		 * Dt = (S * T)t = (Tt * St) */
		vd = TransposeMatrixReg(vd, sz);
		{
			const int t = vs;

			vs = vt;
			vt = t;
		}
	}

	GetVfpuMatrixRegs(sregs, sz, vs);
	GetVfpuMatrixRegs(tregs, sz, vt);
	GetVfpuMatrixRegs(dregs, sz, vd);

	if (soverlap || toverlap)
		DISABLE;

	/* dregs are always consecutive, thanks to our transpose trick.
	 * However, not sure this is always worth it. */
	if (IsMatrixVec4(sz, dregs))
	{
		/* TODO: The interpreter would like proper matrix ops better. Can generate those, and
		 * expand them like this as needed on "real" architectures. */
		int s0 = IRVTEMP_0;
		int s1 = IRVTEMP_PFX_T;
		if (IsTransposedVec4(sz, sregs))
		{
			int j;

			/* METHOD 1: Handles AbC and Abc */
			for (j = 0; j < 4; j++)
			{
				int i;

				ir_emit(IROP_Vec4Scale, s0, sregs[0], tregs[j * 4], 0);
				for (i = 1; i < 4; i++)
				{
					ir_emit(IROP_Vec4Scale, s1, sregs[i], tregs[j * 4 + i], 0);
					ir_emit(IROP_Vec4Add, s0, s0, s1, 0);
				}
				ir_emit(IROP_Vec4Mov, dregs[j * 4], s0, 0, 0);
			}
			return;
		}
		else if (IsMatrixVec4(sz, sregs) && IsMatrixVec4(sz, tregs))
		{
			int j;

			/* METHOD 2: Handles ABC only. Not efficient on CPUs that don't do fast dots.
			 * Dots only work if tregs are consecutive.
			 * TODO: Skip this and resort to method one and transpose the output? */
			for (j = 0; j < 4; j++)
			{
				int i;

				for (i = 0; i < 4; i++)
					ir_emit(IROP_Vec4Dot, s0 + i, sregs[i * 4], tregs[j * 4], 0);
				ir_emit(IROP_Vec4Mov, dregs[j * 4], s0, 0, 0);
			}
			return;
		}
		else
		{
			/* ABc - s consecutive, t not.
			 * Tekken uses this.
			 * logBlocks = 1; */
		}
	}

	/* Fallback. Expands a LOT */
	temp0 = IRVTEMP_0;
	temp1 = IRVTEMP_0 + 1;
	for (a = 0; a < n; a++)
	{
		int b;

		for (b = 0; b < n; b++)
		{
			int c;

			ir_emit(IROP_FMul, temp0, sregs[b * 4], tregs[a * 4], 0);
			for (c = 1; c < n; c++)
			{
				ir_emit(IROP_FMul, temp1, sregs[b * 4 + c], tregs[a * 4 + c], 0);
				ir_emit(IROP_FAdd, (c == n - 1) ? dregs[a * 4 + b] : temp0, temp0, temp1, 0);
			}
		}
	}
}

void ir_comp_Vtfm(void *jit, u32 op)
{
	VectorSize sz;
	MatrixSize msz;
	int n, ins, s0, temp1, i;
	bool homogenous;
	u8 sregs[16];
	u8 dregs[4];
	u8 tregs[4];
	u8 tempregs[4];

	if (!js_has_no_prefix(&ir_js))
		DISABLE;

	/* Vertex transform, vector by matrix (weird prefixes)
	 * d[N] = s[N*m .. N*m + n-1] dot t[0 .. n-1]
	 * Homogenous means t[n-1] is treated as 1.
	 * Note: this might be implemented as a series of vdots with special prefixes. */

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

	GetVfpuMatrixRegs(sregs, msz, _VS);
	GetVfpuRegs(tregs, sz, _VT);
	GetVfpuRegs(dregs, sz, _VD);

	/* SIMD-optimized implementations - if sregs[0..3] is non-consecutive, it's transposed. */
	if (IsTransposedVec4(msz, sregs))
	{
		int s0 = IRVTEMP_0;
		int s1 = IRVTEMP_PFX_S;
		int i;

		/* For this algorithm, we don't care if tregs are consecutive or not,
		 * they are accessed one at a time. This handles homogenous transforms correctly, as well.
		 * We take advantage of sregs[0] + 1 being sregs[4] here. */
		ir_emit(IROP_Vec4Scale, s0, sregs[0], tregs[0], 0);
		for (i = 1; i < 4; i++)
		{
			if (!homogenous || (i != n - 1))
			{
				ir_emit(IROP_Vec4Scale, s1, sregs[i], tregs[i], 0);
				ir_emit(IROP_Vec4Add, s0, s0, s1, 0);
			}
			else
				ir_emit(IROP_Vec4Add, s0, s0, sregs[i], 0);
		}
		if (IsVec4(sz, dregs))
			ir_emit(IROP_Vec4Mov, dregs[0], s0, 0, 0);
		else
		{
			int i;

			for (i = 0; i < 4; i++)
				ir_emit(IROP_FMov, dregs[i], s0 + i, 0, 0);
		}
		return;
	}
	else if (msz == M_4x4 && IsMatrixVec4(msz, sregs) && IsVec4(sz, tregs))
	{
		IRReg t = tregs[0];
		int i;

		if (homogenous)
		{
			/* This is probably even what the hardware basically does, wiring t[3] to 1.0f. */
			ir_emit(IROP_Vec4Init, IRVTEMP_PFX_T, (int)VEC4_AllONE, 0, 0);
			ir_emit(IROP_Vec4Blend, IRVTEMP_PFX_T, IRVTEMP_PFX_T, t, 0x7);
			t = IRVTEMP_PFX_T;
		}
		for (i = 0; i < 4; i++)
			ir_emit(IROP_Vec4Dot, IRVTEMP_PFX_D + i, sregs[i * 4], t, 0);
		for (i = 0; i < 4; i++)
			ir_emit(IROP_FMov, dregs[i], IRVTEMP_PFX_D + i, 0, 0);
		return;
	}

	/* TODO: test overlap, optimize. */
	s0 = IRVTEMP_0;
	temp1 = IRVTEMP_0 + 1;
	for (i = 0; i < n; i++)
	{
		int k, temp;

		ir_emit(IROP_FMul, s0, sregs[i * 4], tregs[0], 0);
		for (k = 1; k < n; k++)
		{
			if (!homogenous || k != n - 1)
			{
				ir_emit(IROP_FMul, temp1, sregs[i * 4 + k], tregs[k], 0);
				ir_emit(IROP_FAdd, s0, s0, temp1, 0);
			}
			else
				ir_emit(IROP_FAdd, s0, s0, sregs[i * 4 + k], 0);
		}
		temp = IRVTEMP_PFX_T + i;
		ir_emit(IROP_FMov, temp, s0, 0, 0);
		tempregs[i] = temp;
	}
	for (i = 0; i < n; i++)
	{
		if (tempregs[i] != dregs[i])
			ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
	}
}

void ir_comp_VCrs(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 sregs[4];
	u8 dregs[4];
	u8 tregs[4];

	if (js_has_unknown_prefix(&ir_js) || js_has_s_prefix(&ir_js) || js_has_t_prefix(&ir_js))
		DISABLE;

	/* Vector cross (half a cross product, n = 3)
	 * d[0] = s[y]*t[z], d[1] = s[z]*t[x], d[2] = s[x]*t[y]
	 * To do a full cross product: vcrs tmp1, s, t; vcrs tmp2 t, s; vsub d, tmp1, tmp2;
	 * (or just use vcrsp.)
	 * Note: this is possibly just a swizzle prefix hack for vmul. */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	if (sz != V_Triple)
		DISABLE;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	if (IsVec3of4(sz, dregs) && IsVec3of4(sz, sregs) && IsVec3of4(sz, tregs) && ir_opts.preferVec4)
	{
		/* Use Vec4 where we can.  First, apply shuffles. */
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_S, sregs[0], VFPU_SWIZZLE(1, 2, 0, 3), 0);
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_T, tregs[0], VFPU_SWIZZLE(2, 0, 1, 3), 0);
		ir_emit(IROP_Vec4Mul, IRVTEMP_0, IRVTEMP_PFX_S, IRVTEMP_PFX_T, 0);
		/* Now just retain w and blend in our values. */
		ir_emit(IROP_Vec4Blend, dregs[0], dregs[0], IRVTEMP_0, 0x7);
	}
	else
	{
		u8 tempregs[4] = { 0 };
		int i;

		if (!IsOverlapSafe(n, dregs, n, sregs, n, tregs))
		{
			int i;

			for (i = 0; i < n; ++i)
				tempregs[i] = IRVTEMP_0 + i;
		}
		else
		{
			int i;

			for (i = 0; i < n; ++i)
				tempregs[i] = dregs[i];
		}

		ir_emit(IROP_FMul, tempregs[0], sregs[1], tregs[2], 0);
		ir_emit(IROP_FMul, tempregs[1], sregs[2], tregs[0], 0);
		ir_emit(IROP_FMul, tempregs[2], sregs[0], tregs[1], 0);

		for (i = 0; i < n; i++)
		{
			if (tempregs[i] != dregs[i])
				ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
		}
	}

	ApplyPrefixD(dregs, sz, _VD);
}

void ir_comp_VDet(void *jit, u32 op)
{
	VectorSize sz;
	u8 sregs[4];
	u8 dregs[4];
	u8 tregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&ir_js))
		DISABLE;

	/* Vector determinant
	 * d[0] = s[0]*t[1] - s[1]*t[0]
	 * Note: this operates on two vectors, not a 2x2 matrix. */

	sz = GetVecSize(op);
	if (sz != V_Pair)
		DISABLE;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);
	GetVectorRegsPrefixD(dregs, V_Single, _VD);

	ir_emit(IROP_FMul, IRVTEMP_0, sregs[1], tregs[0], 0);
	ir_emit(IROP_FMul, dregs[0], sregs[0], tregs[1], 0);
	ir_emit(IROP_FSub, dregs[0], dregs[0], IRVTEMP_0, 0);

	ApplyPrefixD(dregs, V_Single, _VD);
}

void ir_comp_Vi2x(void *jit, u32 op)
{
	int bits, nOut, i;
	bool unsignedOp;
	VectorSize sz, outsize;
	u8 sregs[4];
	u8 dregs[2];
	u8 srcregs[4];
	u8 tempregs[2];

	if (js_has_unknown_prefix(&ir_js) || js_has_s_prefix(&ir_js))
		DISABLE;

	bits = ((op >> 16) & 2) == 0 ? 8 : 16; /* vi2uc/vi2c (0/1), vi2us/vi2s (2/3) */
	unsignedOp = ((op >> 16) & 1) == 0; /* vi2uc (0), vi2us (2) */

	/* These instructions pack pairs or quads of integers into 32 bits.
	 * The unsigned (u) versions skip the sign bit when packing, first doing a signed clamp to 0 (so the sign bit won't ever be 1). */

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
	memcpy(srcregs, sregs, sizeof(sregs));
	memcpy(tempregs, dregs, sizeof(dregs));

	nOut = GetNumVectorElements(outsize);

	/* The first output may be a source of the second (vi2s.q C002, C000), so pack into temps
	 * then. No S prefix here, so its temps are free. */
	if (!IsOverlapSafe(nOut, dregs, GetNumVectorElements(sz), sregs, 0, NULL))
	{
		int i;

		for (i = 0; i < nOut; i++)
			tempregs[i] = IRVTEMP_PFX_S + i;
	}

	/* If src registers aren't contiguous, make them. */
	if (!IsVec2(sz, sregs) && !IsVec4(sz, sregs))
	{
		int i;

		/* T prefix is unused. */
		for (i = 0; i < GetNumVectorElements(sz); i++)
		{
			srcregs[i] = IRVTEMP_PFX_T + i;
			ir_emit(IROP_FMov, srcregs[i], sregs[i], 0, 0);
		}
	}

	if (bits == 8)
	{
		if (unsignedOp)
		{ /* vi2uc */
			/* Output is only one register. The pack clamps negative lanes to zero. */
			ir_emit(IROP_Vec4Pack31To8, tempregs[0], srcregs[0], 0, 0);
		}
		else
		{ /* vi2c */
			ir_emit(IROP_Vec4Pack32To8, tempregs[0], srcregs[0], 0, 0);
		}
	}
	else
	{
		/* bits == 16 */
		if (unsignedOp)
		{ /* vi2us */
			/* Output is only one register.
			 * The pack clamps negative lanes to zero. */
			ir_emit(IROP_Vec2Pack31To16, tempregs[0], srcregs[0], 0, 0);
			if (outsize == V_Pair)
				ir_emit(IROP_Vec2Pack31To16, tempregs[1], srcregs[2], 0, 0);
		}
		else
		{ /* vi2s */
			ir_emit(IROP_Vec2Pack32To16, tempregs[0], srcregs[0], 0, 0);
			if (outsize == V_Pair)
				ir_emit(IROP_Vec2Pack32To16, tempregs[1], srcregs[2], 0, 0);
		}
	}

	for (i = 0; i < nOut; i++)
	{
		if (dregs[i] != tempregs[i])
			ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
	}

	ApplyPrefixD(dregs, outsize, _VD);
}

void ir_comp_Vx2i(void *jit, u32 op)
{
	int bits, nIn, nOut, i;
	bool unsignedOp;
	VectorSize sz, outsize;
	u8 sregs[2];
	u8 dregs[4];
	u8 tempregs[4];
	u8 srcregs[2];

	if (js_has_unknown_prefix(&ir_js) || js_has_s_prefix(&ir_js))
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
	{
		outsize = V_Quad;
		sz = V_Single; /* For some reason, sz is set to Quad in this case though the outsize is Single. */
	}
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
	memcpy(tempregs, dregs, sizeof(dregs));
	memcpy(srcregs, sregs, sizeof(sregs));

	/* Remap source regs to be consecutive. This is not required
	 * but helpful when implementations can join two Vec2Expand. */
	if (sz == V_Pair && !IsConsecutive2(srcregs))
	{
		int i;

		for (i = 0; i < 2; i++)
		{
			srcregs[i] = IRVTEMP_0 + i;
			ir_emit(IROP_FMov, srcregs[i], sregs[i], 0, 0);
		}
	}

	nIn = GetNumVectorElements(sz);

	nOut = 2;
	if (outsize == V_Quad)
		nOut = 4;
	/* Remap dest regs. PFX_T is unused. */
	if (outsize == V_Pair)
	{
		bool consecutive = IsConsecutive2(dregs);

		/* We must have them consecutive, so all temps, or none. */
		if (!consecutive || !IsOverlapSafe(nOut, dregs, nIn, srcregs, 0, NULL))
		{
			int i;

			for (i = 0; i < nOut; i++)
				tempregs[i] = IRVTEMP_PFX_T + i;
		}
	}
	else if (outsize == V_Quad)
	{
		bool consecutive = IsVec4(outsize, dregs);

		if (!consecutive || !IsOverlapSafe(nOut, dregs, nIn, srcregs, 0, NULL))
		{
			int i;

			for (i = 0; i < nOut; i++)
				tempregs[i] = IRVTEMP_PFX_T + i;
		}
	}

	if (bits == 16)
	{
		if (unsignedOp)
		{
			ir_emit(IROP_Vec2Unpack16To31, tempregs[0], srcregs[0], 0, 0);
			if (outsize == V_Quad)
				ir_emit(IROP_Vec2Unpack16To31, tempregs[2], srcregs[1], 0, 0);
		}
		else
		{
			ir_emit(IROP_Vec2Unpack16To32, tempregs[0], srcregs[0], 0, 0);
			if (outsize == V_Quad)
				ir_emit(IROP_Vec2Unpack16To32, tempregs[2], srcregs[1], 0, 0);
		}
	}
	else if (bits == 8)
	{
		if (unsignedOp)
		{
			/* See the interpreter, this one is odd. Hardware bug? */
			ir_emit(IROP_Vec4Unpack8To32, tempregs[0], srcregs[0], 0, 0);
			ir_emit(IROP_Vec4DuplicateUpperBitsAndShift1, tempregs[0], tempregs[0], 0, 0);
		}
		else
			ir_emit(IROP_Vec4Unpack8To32, tempregs[0], srcregs[0], 0, 0);
	}

	for (i = 0; i < nOut; i++)
	{
		if (tempregs[i] != dregs[i])
			ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
	}
	ApplyPrefixD(dregs, outsize, _VD);
}

void ir_comp_VCrossQuat(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[4];

	if (!js_has_no_prefix(&ir_js))
		DISABLE;

	/* Vector cross product (n = 3, weird prefixes)
	 * d[0 .. 2] = s[0 .. 2] X t[0 .. 2]
	 * Vector quaternion product (n = 4, weird prefixes)
	 * d[0 .. 2] = t[0 .. 2] X s[0 .. 2] + s[3] * t[0 .. 2] + t[3] * s[0 .. 2]
	 * d[3] = s[3]*t[3] - s[0 .. 2] dot t[0 .. 3]
	 * Note: Behaves as if it's implemented through a series of vdots. */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVfpuRegs(sregs, sz, _VS);
	GetVfpuRegs(tregs, sz, _VT);
	GetVfpuRegs(dregs, sz, _VD);

	if (sz == V_Triple)
	{
		u8 tempregs[4] = { 0 };
		int i, temp0, temp1;

		for (i = 0; i < n; ++i)
		{
			if (!IsLaneSafeAllowS(dregs[i], -1, n, sregs, n, tregs))
				tempregs[i] = IRVTEMP_PFX_T + i; /* using IRTEMP0 for other things */
			else
				tempregs[i] = dregs[i];
		}

		temp0 = IRVTEMP_0;
		temp1 = IRVTEMP_0 + 1;
		/* Compute X */
		ir_emit(IROP_FMul, temp0, sregs[1], tregs[2], 0);
		ir_emit(IROP_FMul, temp1, sregs[2], tregs[1], 0);
		ir_emit(IROP_FSub, tempregs[0], temp0, temp1, 0);

		/* Compute Y */
		ir_emit(IROP_FMul, temp0, sregs[2], tregs[0], 0);
		ir_emit(IROP_FMul, temp1, sregs[0], tregs[2], 0);
		ir_emit(IROP_FSub, tempregs[1], temp0, temp1, 0);

		/* Compute Z */
		ir_emit(IROP_FMul, temp0, sregs[0], tregs[1], 0);
		ir_emit(IROP_FMul, temp1, sregs[1], tregs[0], 0);
		ir_emit(IROP_FSub, tempregs[2], temp0, temp1, 0);

		for (i = 0; i < n; i++)
		{
			if (tempregs[i] != dregs[i])
				ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
		}
	}
	else if (sz == V_Quad)
	{
		/* Rather than using vdots, we organize this as SIMD multiplies and adds.
		 * That means flipping the logic column-wise.  Also, luckily no prefix temps used. */
		if (!IsConsecutive4(sregs) || !IsConsecutive4(tregs) || !IsConsecutive4(dregs))
			DISABLE;

		/* Prepare some negatives. */
		ir_emit(IROP_Vec4Neg, IRVTEMP_0, tregs[0], 0, 0);

		/* tmp = S[x,x,x,x] * T[w,-z,y,-x] */
		ir_emit(IROP_Vec4Blend, IRVTEMP_PFX_S, tregs[0], IRVTEMP_0, VFPU_MASK(1, 0, 1, 0));
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_T, IRVTEMP_PFX_S, VFPU_SWIZZLE(3, 2, 1, 0), 0);
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_S, sregs[0], VFPU_SWIZZLE(0, 0, 0, 0), 0);
		ir_emit(IROP_Vec4Mul, IRVTEMP_PFX_D, IRVTEMP_PFX_S, IRVTEMP_PFX_T, 0);

		/* tmp += S[y,y,y,y] * T[z,w,-x,-y] */
		ir_emit(IROP_Vec4Blend, IRVTEMP_PFX_S, tregs[0], IRVTEMP_0, VFPU_MASK(1, 1, 0, 0));
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_T, IRVTEMP_PFX_S, VFPU_SWIZZLE(2, 3, 0, 1), 0);
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_S, sregs[0], VFPU_SWIZZLE(1, 1, 1, 1), 0);
		ir_emit(IROP_Vec4Mul, IRVTEMP_PFX_S, IRVTEMP_PFX_S, IRVTEMP_PFX_T, 0);
		ir_emit(IROP_Vec4Add, IRVTEMP_PFX_D, IRVTEMP_PFX_D, IRVTEMP_PFX_S, 0);

		/* tmp += S[z,z,z,z] * T[-y,x,w,-z] */
		ir_emit(IROP_Vec4Blend, IRVTEMP_PFX_S, tregs[0], IRVTEMP_0, VFPU_MASK(0, 1, 1, 0));
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_T, IRVTEMP_PFX_S, VFPU_SWIZZLE(1, 0, 3, 2), 0);
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_S, sregs[0], VFPU_SWIZZLE(2, 2, 2, 2), 0);
		ir_emit(IROP_Vec4Mul, IRVTEMP_PFX_S, IRVTEMP_PFX_S, IRVTEMP_PFX_T, 0);
		ir_emit(IROP_Vec4Add, IRVTEMP_PFX_D, IRVTEMP_PFX_D, IRVTEMP_PFX_S, 0);

		/* tmp += S[w,w,w,w] * T[x,y,z,w] */
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_PFX_S, sregs[0], VFPU_SWIZZLE(3, 3, 3, 3), 0);
		ir_emit(IROP_Vec4Mul, IRVTEMP_PFX_S, IRVTEMP_PFX_S, tregs[0], 0);
		ir_emit(IROP_Vec4Add, dregs[0], IRVTEMP_PFX_D, IRVTEMP_PFX_S, 0);
	}
	else
		INVALIDOP;
}

void ir_comp_Vcmp(void *jit, u32 op)
{
	VectorSize sz;
	int n, cond, mask, i;
	u8 sregs[4];
	u8 tregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || !IsPrefixWithinSize(ir_js.prefixT, GetVecSize(op)))
		DISABLE;

	/* Vector compare
	 * VFPU_CC[N] = COMPARE(s[N], t[N]) */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixT(tregs, sz, _VT);

	cond = op & 0xF;
	mask = 0;
	for (i = 0; i < n; i++)
	{
		ir_emit(IROP_FCmpVfpuBit, cond | (i << 4), sregs[i], tregs[i], 0);
		mask |= (1 << i);
	}
	ir_emit(IROP_FCmpVfpuAggregate, mask, 0, 0, 0);
}

void ir_comp_Vcmov(void *jit, u32 op)
{
	VectorSize sz;
	int n, tf, imm3, i;
	u8 sregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&ir_js) || js_has_d_prefix(&ir_js))
		DISABLE;

	/* Vector conditional move
	 * imm3 >= 6: d[N] = VFPU_CC[N] == tf ? s[N] : d[N]
	 * imm3 < 6:  d[N] = VFPU_CC[imm3] == tf ? s[N] : d[N] */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);
	tf = (op >> 19) & 1;
	imm3 = (op >> 16) & 7;

	for (i = 0; i < n; ++i)
	{
		/* Simplification: Disable if overlap unsafe */
		if (!IsLaneSafeAllowS(dregs[i], i, n, sregs, 0, NULL))
			DISABLE;
	}
	if (imm3 < 6)
	{
		int i;

		/* Test one bit of CC. This bit decides whether none or all subregisters are copied. */
		for (i = 0; i < n; i++)
			ir_emit(IROP_FCmovVfpuCC, dregs[i], sregs[i], (imm3) | ((!tf) << 7), 0);
	}
	else
	{
		int i;

		/* Look at the bottom four bits of CC to individually decide if the subregisters should be copied. */
		for (i = 0; i < n; i++)
			ir_emit(IROP_FCmovVfpuCC, dregs[i], sregs[i], (i) | ((!tf) << 7), 0);
	}
}

void ir_comp_Viim(void *jit, u32 op)
{
	s32 imm;
	u8 dreg[4];

	if (js_has_unknown_prefix(&ir_js))
		DISABLE;

	/* Vector integer immediate
	 * d[0] = (float)imm */

	imm = (s16)(op & 0xFFFF);
	GetVectorRegsPrefixD(dreg, V_Single, _VT);
	ir_emit_float(dreg[0], (float)imm);
	ApplyPrefixD(dreg, V_Single, _VT);
}

void ir_comp_Vfim(void *jit, u32 op)
{
	float fval;
	u8 dreg[4];

	if (js_has_unknown_prefix(&ir_js))
		DISABLE;

	/* Vector half-float immediate
	 * d[0] = (float)imm */

	fval = Float16ToFloat32((u16)(op & 0xFFFF));

	GetVectorRegsPrefixD(dreg, V_Single, _VT);
	ir_emit_float(dreg[0], fval);
	ApplyPrefixD(dreg, V_Single, _VT);
}

void ir_comp_Vcst(void *jit, u32 op)
{
	int conNum, vd, n;
	VectorSize sz;
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js))
		DISABLE;

	/* Vector constant
	 * d[N] = CONST */

	conNum = (op >> 16) & 0x1f;
	vd = _VD;

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixD(dregs, sz, vd);

	if (IsVec4(sz, dregs))
	{
		ir_emit_float(IRVTEMP_0, cst_constants[conNum]);
		ir_emit(IROP_Vec4Shuffle, dregs[0], IRVTEMP_0, 0, 0);
	}
	else if (IsVec3of4(sz, dregs) && ir_opts.preferVec4)
	{
		ir_emit_float(IRVTEMP_0, cst_constants[conNum]);
		ir_emit(IROP_Vec4Shuffle, IRVTEMP_0, IRVTEMP_0, 0, 0);
		ir_emit(IROP_Vec4Blend, dregs[0], dregs[0], IRVTEMP_0, 0x7);
	}
	else
	{
		int i;

		for (i = 0; i < n; i++)
		{
			/* Most of the time, materializing a float is slower than copying from another float. */
			if (i == 0)
				ir_emit_float(dregs[i], cst_constants[conNum]);
			else
				ir_emit(IROP_FMov, dregs[i], dregs[0], 0, 0);
		}
	}
	ApplyPrefixD(dregs, sz, vd);
}

/* Very heavily used by FF:CC. Should be replaced by a fast approximation instead of
 * calling the math library. */
void ir_comp_VRot(void *jit, u32 op)
{
	int vd, vs, imm, n, sineLane, cosineLane, i;
	VectorSize sz;
	bool negSin, broadcastSine, hasSine, hasCosine;
	char d[4] = { '0', '0', '0', '0' };
	u8 dregs[4];
	u8 sreg[4];

	if (!js_has_no_prefix(&ir_js))
	{
		/* Prefixes work strangely for this:
		 *  * They never apply to cos (whether d or s prefixes.)
		 *  * They mostly apply to sin/0, e.g. 0:1, M, or |x|. */
		DISABLE;
	}

	/* Vector rotation matrix (weird prefixes)
	 * d[N] = SINCOSVAL(s[0], imm[N])
	 * The imm selects: cos index, sin index, 0 or sin for others, sin sign flip. */

	vd = _VD;
	vs = _VS;
	imm = (op >> 16) & 0x1f;
	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	sineLane = (imm >> 2) & 3;
	cosineLane = imm & 3;
	negSin = (imm & 0x10) ? true : false;
	broadcastSine = sineLane == cosineLane;

	if (broadcastSine)
	{
		int i;

		for (i = 0; i < 4; i++)
			d[i] = 's';
	}
	d[sineLane] = 's';
	d[cosineLane] = 'c';

	GetVfpuRegs(dregs, sz, vd);
	GetVfpuRegs(sreg, V_Single, vs);

	/* With both a sine and a cosine lane and no overlap, one call computes both. */
	hasSine = false;
	hasCosine = false;
	for (i = 0; i < n; i++)
	{
		hasSine = hasSine || d[i] == 's';
		hasCosine = hasCosine || d[i] == 'c';
	}
	if (hasSine && hasCosine && IsOverlapSafe(n, dregs, 1, sreg, 0, NULL))
	{
		int i;

		if (!broadcastSine && dregs[cosineLane] == dregs[sineLane] + 1 && (dregs[sineLane] & 1) == 0)
		{
			int i;

			/* The pair is in place (and aligned, as a Vec2), so write it directly. */
			ir_emit(IROP_FSinCos, dregs[sineLane], sreg[0], 0, 0);
			if (negSin)
				ir_emit(IROP_FNeg, dregs[sineLane], dregs[sineLane], 0, 0);
			for (i = 0; i < n; i++)
			{
				if (d[i] == '0')
					ir_emit_float(dregs[i], 0.0f);
			}
			return;
		}
		ir_emit(IROP_FSinCos, IRVTEMP_0, sreg[0], 0, 0);
		if (negSin)
			ir_emit(IROP_FNeg, IRVTEMP_0, IRVTEMP_0, 0, 0);
		for (i = 0; i < n; i++)
		{
			if (d[i] == 's')
				ir_emit(IROP_FMov, dregs[i], IRVTEMP_0, 0, 0);
			else if (d[i] == 'c')
				ir_emit(IROP_FMov, dregs[i], IRVTEMP_0 + 1, 0, 0);
			else
				ir_emit_float(dregs[i], 0.0f);
		}
		return;
	}

	/* If there's overlap, sin is calculated without it, but cosine uses the result.
	 * This corresponds with prefix handling, where cosine doesn't get in prefixes. */
	if (broadcastSine || !IsOverlapSafe(n, dregs, 1, sreg, 0, NULL))
	{
		ir_emit(IROP_FSin, IRVTEMP_0, sreg[0], 0, 0);
		if (negSin)
			ir_emit(IROP_FNeg, IRVTEMP_0, IRVTEMP_0, 0, 0);
	}

	for (i = 0; i < n; i++)
	{
		switch (d[i])
		{
		case '0':
			ir_emit_float(dregs[i], 0.0f);
			break;
		case 's':
			if (broadcastSine || !IsOverlapSafe(n, dregs, 1, sreg, 0, NULL))
				ir_emit(IROP_FMov, dregs[i], IRVTEMP_0, 0, 0);
			else
			{
				ir_emit(IROP_FSin, dregs[i], sreg[0], 0, 0);
				if (negSin)
					ir_emit(IROP_FNeg, dregs[i], dregs[i], 0, 0);
			}
			break;
		case 'c':
			if (IsOverlapSafe(n, dregs, 1, sreg, 0, NULL))
				ir_emit(IROP_FCos, dregs[i], sreg[0], 0, 0);
			else
			{
				/* The cosine is taken of what the source lane got: the sine, or zero. */
				int srcLane = 0;

				while (dregs[srcLane] != sreg[0])
					srcLane++;
				if (broadcastSine || srcLane == sineLane)
					ir_emit(IROP_FCos, dregs[i], IRVTEMP_0, 0, 0);
				else
					ir_emit_float(dregs[i], 1.0f);
			}
			break;
		}
	}
}

void ir_comp_Vsgn(void *jit, u32 op)
{
	VectorSize sz;
	int n, i;
	u8 sregs[4];
	u8 dregs[4];
	u8 tempregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&ir_js))
		DISABLE;

	/* Vector extract sign
	 * d[N] = signum(s[N]) */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	for (i = 0; i < n; ++i)
	{
		if (!IsLaneSafeAllowS(dregs[i], -1, n, sregs, 0, NULL))
			tempregs[i] = IRVTEMP_0 + i;
		else
			tempregs[i] = dregs[i];
	}

	for (i = 0; i < n; ++i)
		ir_emit(IROP_FSign, tempregs[i], sregs[i], 0, 0);

	for (i = 0; i < n; ++i)
	{
		if (dregs[i] != tempregs[i])
			ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
	}

	ApplyPrefixD(dregs, sz, _VD);
}

void ir_comp_Vocp(void *jit, u32 op)
{
	VectorSize sz;
	int n;
	u8 sregs[4];
	u8 tregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&ir_js) || (ir_js.prefixS & VFPU_NEGATE(1, 1, 1, 1)) != 0)
		DISABLE;

	/* Vector one's complement
	 * d[N] = 1.0 - s[N] */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);

	/* This is a hack that modifies prefixes.  We eat them later, so just overwrite.
	 * S prefix forces the negate flags. */
	ir_js.prefixS |= 0x000F0000;
	/* T prefix forces constants on and regnum to 1.
	 * That means negate still works, and abs activates a different constant. */
	ir_js.prefixT = (ir_js.prefixT & ~0x000000FF) | 0x00000055 | 0x0000F000;

	GetVectorRegsPrefixS(sregs, sz, _VS);
	/* There's no bits for t, so just reuse s.  It'll be constants only. */
	GetVectorRegsPrefixT(tregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	if (IsVec4(sz, dregs) && IsVec4(sz, sregs) && IsVec4(sz, tregs))
		ir_emit(IROP_Vec4Add, dregs[0], tregs[0], sregs[0], 0);
	else if (IsVec3of4(sz, dregs) && IsVec3of4(sz, sregs) && IsVec3of4(sz, tregs) && ir_opts.preferVec4)
	{
		ir_emit(IROP_Vec4Add, IRVTEMP_0, tregs[0], sregs[0], 0);
		ir_emit(IROP_Vec4Blend, dregs[0], dregs[0], IRVTEMP_0, 0x7);
	}
	else
	{
		u8 tempregs[4];
		int i;

		for (i = 0; i < n; ++i)
		{
			if (!IsLaneSafeAllowS(dregs[i], -1, n, sregs, 0, NULL))
				tempregs[i] = IRVTEMP_0 + i;
			else
				tempregs[i] = dregs[i];
		}

		for (i = 0; i < n; ++i)
			ir_emit(IROP_FAdd, tempregs[i], tregs[i], sregs[i], 0);
		for (i = 0; i < n; ++i)
		{
			if (dregs[i] != tempregs[i])
				ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
		}
	}

	ApplyPrefixD(dregs, sz, _VD);
}

/* Of a color: the top bits of 8, and where they go */
typedef struct Channel
{
	u8 srcShift;
	u8 bits;
	u8 destShift;
} Channel;

void ir_comp_ColorConv(void *jit, u32 op)
{
	static const Channel c4444[] = { { 4, 4, 0 }, { 12, 4, 4 }, { 20, 4, 8 }, { 28, 4, 12 } };
	static const Channel c5551[] = { { 3, 5, 0 }, { 11, 5, 5 }, { 19, 5, 10 }, { 31, 1, 15 } };
	static const Channel c5650[] = { { 3, 5, 0 }, { 10, 6, 5 }, { 19, 5, 11 } };
	const Channel *channels;
	int numChannels, nOut, w;
	VectorSize outsize;
	u8 sregs[4];
	u8 dregs[4];

	if (js_has_unknown_prefix(&ir_js) || !IsPrefixWithinSize(ir_js.prefixS, GetVecSize(op)) || js_has_t_prefix(&ir_js))
		DISABLE;

	/* Vector color conversion
	 * d[N] = ConvertTo16(s[N*2]) | (ConvertTo16(s[N*2+1]) << 16)
	 * Four 8888 colors from a quad, whatever the size. Each channel keeps its top bits. */

	switch ((op >> 16) & 3)
	{
	case 1:
		channels = c4444;
		numChannels = 4;
		break;
	case 2:
		channels = c5551;
		numChannels = 4;
		break;
	case 3:
		channels = c5650;
		numChannels = 3;
		break;
	default: INVALIDOP;
	}

	outsize = GetVecSize(op) == V_Single ? V_Single : V_Pair;
	nOut = GetNumVectorElements(outsize);

	GetVectorRegsPrefixS(sregs, V_Quad, _VS);
	GetVectorRegsPrefixD(dregs, outsize, _VD);

	/* Through temps, since d may overlap s. */
	for (w = 0; w < nOut; w++)
	{
		bool first = true;
		int k;

		for (k = 0; k < 2; k++)
		{
			int c;

			ir_emit(IROP_FMovToGPR, IRTEMP_0, sregs[w * 2 + k], 0, 0);
			for (c = 0; c < numChannels; c++)
			{
				const Channel *ch = &channels[c];

				ir_emit(IROP_ShrImm, IRTEMP_1, IRTEMP_0, ch->srcShift, 0);
				if (ch->srcShift + ch->bits < 32)
					ir_emit(IROP_AndConst, IRTEMP_1, IRTEMP_1, 0, (1 << ch->bits) - 1);
				if (ch->destShift + k * 16 != 0)
					ir_emit(IROP_ShlImm, IRTEMP_1, IRTEMP_1, ch->destShift + k * 16, 0);
				if (first)
				{
					ir_emit(IROP_Mov, IRTEMP_2, IRTEMP_1, 0, 0);
					first = false;
				}
				else
					ir_emit(IROP_Or, IRTEMP_2, IRTEMP_2, IRTEMP_1, 0);
			}
		}
		ir_emit(IROP_FMovFromGPR, IRVTEMP_0 + w, IRTEMP_2, 0, 0);
	}
	for (w = 0; w < nOut; w++)
		ir_emit(IROP_FMov, dregs[w], IRVTEMP_0 + w, 0, 0);

	ApplyPrefixD(dregs, outsize, _VD);
}

void ir_comp_Vbfy(void *jit, u32 op)
{
	VectorSize sz;
	int n, i, subop;
	u8 sregs[4];
	u8 dregs[4];
	u8 tempregs[4];

	/* An S prefix would be for the first of the two operands only. */
	if (js_has_unknown_prefix(&ir_js) || js_has_s_prefix(&ir_js) || js_has_t_prefix(&ir_js))
		DISABLE;

	/* Vector butterfly operation
	 * vbfy2: d[0] = s[0] + s[2], d[1] = s[1] + s[3], d[2] = s[0] - s[2], d[3] = s[1] - s[3]
	 * vbfy1: d[N*2] = s[N*2] + s[N*2+1], d[N*2+1] = s[N*2] - s[N*2+1] */

	sz = GetVecSize(op);
	n = GetNumVectorElements(sz);
	if (n != 2 && n != 4)
	{
		/* Bad instructions */
		INVALIDOP;
	}

	GetVectorRegsPrefixS(sregs, sz, _VS);
	GetVectorRegsPrefixD(dregs, sz, _VD);

	for (i = 0; i < n; ++i)
	{
		if (!IsLaneSafeAllowS(dregs[i], -1, n, sregs, 0, NULL))
			tempregs[i] = IRVTEMP_0 + i;
		else
			tempregs[i] = dregs[i];
	}

	subop = (op >> 16) & 0x1F;
	if (subop == 3 && n == 4)
	{
		/* vbfy2 */
		ir_emit(IROP_FAdd, tempregs[0], sregs[0], sregs[2], 0);
		ir_emit(IROP_FAdd, tempregs[1], sregs[1], sregs[3], 0);
		ir_emit(IROP_FSub, tempregs[2], sregs[0], sregs[2], 0);
		ir_emit(IROP_FSub, tempregs[3], sregs[1], sregs[3], 0);
	}
	else if (subop == 2)
	{
		/* vbfy1 */
		ir_emit(IROP_FAdd, tempregs[0], sregs[0], sregs[1], 0);
		ir_emit(IROP_FSub, tempregs[1], sregs[0], sregs[1], 0);
		if (n == 4)
		{
			ir_emit(IROP_FAdd, tempregs[2], sregs[2], sregs[3], 0);
			ir_emit(IROP_FSub, tempregs[3], sregs[2], sregs[3], 0);
		}
	}
	else
		INVALIDOP;

	for (i = 0; i < n; ++i)
	{
		if (tempregs[i] != dregs[i])
			ir_emit(IROP_FMov, dregs[i], tempregs[i], 0, 0);
	}

	ApplyPrefixD(dregs, sz, _VD);
}
