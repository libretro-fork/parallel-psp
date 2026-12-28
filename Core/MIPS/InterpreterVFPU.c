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

#include <math.h>
#include <string.h>

#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "Common/LogOnce.h"
#include "Common/Math/float_util.h"
#include "Core/CompatFlags.h"
#include "Core/CoreC.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/Interpreter.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MIPS/MIPSVFPUUtils.h"

#define R(i)  (mips->r[i])
#define V(i)  (mips->v[voffset[i]])
#define VI(i) (mips->vi[voffset[i]])
#define PC    (mips->pc)

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)

/* The bits of each lane */
typedef union
{
	float f[4];
	u32 u[4];
	s32 i[4];
} FloatBits;

/* Preserves NaN in first param, takes sign of equal second param. */
static INLINE float nanmax(float f, float cst)
{
	return f <= cst ? cst : f;
}

/* Preserves NaN in first param, takes sign of equal second param. */
static INLINE float nanmin(float f, float cst)
{
	return f >= cst ? cst : f;
}

/* Preserves NaN in first param, takes sign of equal value in others. */
static INLINE float nanclamp(float f, float lower, float upper)
{
	return nanmin(nanmax(f, lower), upper);
}

/* The ordering the hardware's min/max family compares with: denormals count as zero, so ±0 and
 * every denormal tie with each other, and inf/NaN sort by sign and magnitude (-NaN < -inf < finite
 * < inf < NaN). A tie returns the second operand (cpu/vfpu/minmax_tie, minmax_zero, specials). */
static INLINE s32 vfpu_order_key(float f)
{
	u32 u;
	u32 mag;

	memcpy(&u, &f, sizeof(u));
	mag = u & 0x7FFFFFFF;
	if (mag < 0x00800000)
		mag = 0;
	return (u & 0x80000000) ? -(s32)mag : (s32)mag;
}

static INLINE float vfpu_min(float a, float b)
{
	return vfpu_order_key(a) < vfpu_order_key(b) ? a : b;
}

static INLINE float vfpu_max(float a, float b)
{
	return vfpu_order_key(a) > vfpu_order_key(b) ? a : b;
}

static void swizzle(MIPSState *mips, float *r, u32 data, VectorSize size)
{
	int n, i;

	float origV[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	static const float constantArray[8] = { 0.f, 1.f, 2.f, 0.5f, 3.f, 1.f / 3.f, 0.25f, 1.f / 6.f };

	n = GetNumVectorElements(size);

	for (i = 0; i < n; i++)
		origV[i] = r[i];

	for (i = 0; i < n; i++)
	{
		int regnum = (data >> (i * 2)) & 3;
		int abs = (data >> (8 + i)) & 1;
		int negate = (data >> (16 + i)) & 1;
		int constants = (data >> (12 + i)) & 1;

		if (!constants)
		{
			if (regnum >= n)
			{
				/* We mostly handle this now, but still worth reporting. */
				ERROR_LOG(LOG_CPU, "Invalid VFPU swizzle: %08x: %i / %d at PC = %08x (%08x)", data, regnum, n, mips->pc, mips_instruction_at(mips->pc, false));
			}
			r[i] = origV[regnum];
			if (abs)
				((u32 *)r)[i] = ((u32 *)r)[i] & 0x7FFFFFFF;
		}
		else
			r[i] = constantArray[regnum + (abs << 2)];

		if (negate)
			((u32 *)r)[i] = ((u32 *)r)[i] ^ 0x80000000;
	}
}

static INLINE void ApplyPrefixST(MIPSState *mips, float *r, u32 data, VectorSize size)
{
	/* Mostly there is no prefix. */
	if (data != 0xe4)
		swizzle(mips, r, data, size);
}

static INLINE void ApplySwizzleS(MIPSState *mips, float *v, VectorSize size)
{
	ApplyPrefixST(mips, v, mips->vfpuCtrl[VFPU_CTRL_SPREFIX], size);
}

static INLINE void ApplySwizzleT(MIPSState *mips, float *v, VectorSize size)
{
	ApplyPrefixST(mips, v, mips->vfpuCtrl[VFPU_CTRL_TPREFIX], size);
}

static void saturate(float *v, u32 data, VectorSize size)
{
	int n, i;

	n = GetNumVectorElements(size);
	for (i = 0; i < n; i++)
	{
		int sat = (data >> (i * 2)) & 3;

		if (sat == 1)
			v[i] = vfpu_clamp(v[i], 0.0f, 1.0f);
		else if (sat == 3)
			v[i] = vfpu_clamp(v[i], -1.0f, 1.0f);
	}
}

static INLINE void ApplyPrefixD(MIPSState *mips, float *v, VectorSize size)
{
	const u32 data = mips->vfpuCtrl[VFPU_CTRL_DPREFIX];

	if (data)
		saturate(v, data, size);
}

/* The ops that only apply the prefixes to their last lane (vrcp, vsin, vdiv and friends) take that
 * lane's prefix from position 0, as if it was a one-lane op. If it names any lane but the first, the
 * result lane comes out as zero - not the op of some substitute value, vlog2 and vsqrt give zero too
 * (cpu/vfpu/prefix_sat). Negate, abs and constants there apply normally. */
static bool LastLaneSwizzleInvalid(MIPSState *mips, int ctrl)
{
	const u32 prefix = mips->vfpuCtrl[ctrl];

	return (prefix & 3) != 0 && (prefix & (1 << 12)) == 0;
}

/* The same for the D prefix: its first position goes for the last lane, and the rest for none. */
static void use_last_lane_prefix_d(MIPSState *mips, int lane)
{
	const u32 prefix = mips->vfpuCtrl[VFPU_CTRL_DPREFIX];

	mips->vfpuCtrl[VFPU_CTRL_DPREFIX] = ((prefix & (1 << 8)) << lane) | ((prefix & 3) << (lane + lane));
}

static void RetainInvalidSwizzleST(MIPSState *mips, float *d, VectorSize sz)
{
	/* Somehow it's like a supernan, maybe wires through to zero?
	 * Doesn't apply to all ops. */
	int sPrefix = mips->vfpuCtrl[VFPU_CTRL_SPREFIX];
	int tPrefix = mips->vfpuCtrl[VFPU_CTRL_TPREFIX];
	int n = GetNumVectorElements(sz);
	int i;

	/* TODO: We can probably do some faster check of sPrefix and tPrefix to skip over this loop. */
	for (i = 0; i < n; i++)
	{
		int swizzleS = (sPrefix >> (i + i)) & 3;
		int swizzleT = (tPrefix >> (i + i)) & 3;
		int constS = (sPrefix >> (12 + i)) & 1;
		int constT = (tPrefix >> (12 + i)) & 1;

		if ((swizzleS >= n && !constS) || (swizzleT >= n && !constT))
			d[i] = 0.0f;
	}
}

static void EatPrefixes(MIPSState *mips)
{
	mips->vfpuCtrl[VFPU_CTRL_SPREFIX] = 0xe4; /* passthru */
	mips->vfpuCtrl[VFPU_CTRL_TPREFIX] = 0xe4; /* passthru */
	mips->vfpuCtrl[VFPU_CTRL_DPREFIX] = 0;
}

void Int_VPFX(MIPSState *mips, u32 op)
{
	int data = op & 0x000FFFFF;
	int regnum = (op >> 24) & 3;

	if (regnum == VFPU_CTRL_DPREFIX)
		data &= 0x00000FFF;
	mips->vfpuCtrl[VFPU_CTRL_SPREFIX + regnum] = data;
	PC += 4;
}

void Int_SVQ(MIPSState *mips, u32 op)
{
	int imm = (s16)(op & 0xFFFC);
	int rs = _RS;
	int vt = (((op >> 16) & 0x1f)) | ((op & 1) << 5);

	u32 addr = R(rs) + imm;

	switch (op >> 26)
	{
	case 53: /* lvl.q/lvr.q */
	{
		float d[4];
		int offset;
		bool valid;

		ReadVector(mips, d, V_Quad, vt);
		offset = (addr >> 2) & 3;
		valid = IsValid4AlignedAddress(addr);
		if ((op & 2) == 0)
		{
			int i;

			if (!valid)
				Core_MemoryException(addr, 16, PC, MEMORY_EXCEPTION_READ_WORD, "lvl.q");
			/* It's an LVL */
			for (i = 0; i < offset + 1; i++)
				d[3 - i] = valid ? ReadUnchecked_Float(addr - 4 * i) : 0.0f;
		}
		else
		{
			int i;

			if (!valid)
				Core_MemoryException(addr, 16, PC, MEMORY_EXCEPTION_READ_WORD, "lvr.q");
			/* It's an LVR */
			for (i = 0; i < (3 - offset) + 1; i++)
				d[i] = valid ? ReadUnchecked_Float(addr + 4 * i) : 0.0f;
		}
		WriteVector(mips, d, V_Quad, vt);
	}
	break;

	case 54: /* lv.q */
		/* A quadword access has to be 16-byte aligned, so a misaligned one is simply
		 * rejected - we don't try to carry it out anyway, same as every other path here. */
		if ((addr & 0xF) || !IsValid4AlignedAddress(addr))
		{
			const float zero[4] = { 0 };

			Core_MemoryException(addr, 16, PC, MEMORY_EXCEPTION_READ_WORD, "lv.q");
			WriteVector(mips, zero, V_Quad, vt);
			break;
		}

		WriteVector(mips, (const float *)GetPointerUnchecked(addr), V_Quad, vt);
		break;

	case 61: /* svl.q/svr.q */
	{
		float d[4];
		int offset;

		ReadVector(mips, d, V_Quad, vt);
		offset = (addr >> 2) & 3;
		if ((op & 2) == 0)
		{
			int i;

			if (!IsValid4AlignedAddress(addr))
			{
				Core_MemoryException(addr, 16, PC, MEMORY_EXCEPTION_WRITE_WORD, "svl.q");
				break;
			}
			/* It's an SVL */
			for (i = 0; i < offset + 1; i++)
				WriteUnchecked_Float(d[3 - i], addr - i * 4);
		}
		else
		{
			int i;

			if (!IsValid4AlignedAddress(addr))
			{
				Core_MemoryException(addr, 16, PC, MEMORY_EXCEPTION_WRITE_WORD, "svr.q");
				break;
			}
			/* It's an SVR */
			for (i = 0; i < (3 - offset) + 1; i++)
				WriteUnchecked_Float(d[i], addr + 4 * i);
		}
		break;
	}

	case 62: /* sv.q */
		/* See lv.q above. */
		if ((addr & 0xF) || !IsValid4AlignedAddress(addr))
		{
			Core_MemoryException(addr, 16, PC, MEMORY_EXCEPTION_WRITE_WORD, "sv.q");
			break;
		}
		ReadVector(mips, (float *)GetPointerWriteUnchecked(addr), V_Quad, vt);
		break;

	default:
		break;
	}
	PC += 4;
}

void Int_VMatrixInit(MIPSState *mips, u32 op)
{
	static const float idt[16] = {
		1,0,0,0,
		0,1,0,0,
		0,0,1,0,
		0,0,0,1,
	};
	static const float zero[16] = {
		0,0,0,0,
		0,0,0,0,
		0,0,0,0,
		0,0,0,0,
	};
	static const float one[16] = {
		1,1,1,1,
		1,1,1,1,
		1,1,1,1,
		1,1,1,1,
	};
	int vd = _VD;
	MatrixSize sz = GetMtxSize(op);
	const float *m;

	switch ((op >> 16) & 0xF)
	{
	case 3: m = idt; break; /* vmidt */
	case 6: m = zero; break; /* vmzero */
	case 7: m = one; break; /* vmone */
	default:
		PC += 4;
		EatPrefixes(mips);
		return;
	}

	/* The S prefix generates constants, but only for the final (possibly transposed) row. */
	if (mips->vfpuCtrl[VFPU_CTRL_SPREFIX] & 0xF0F00)
	{
		float prefixed[16];
		int off;
		u32 sprefixRemove, sprefixAdd;

		memcpy(prefixed, m, sizeof(prefixed));

		off = GetMatrixSide(sz) - 1;
		sprefixRemove = VFPU_ANY_SWIZZLE();
		sprefixAdd = 0;
		switch ((op >> 16) & 0xF)
		{
		case 3:
		{
			int constX = off == 0 ? VFPU_CONST_ONE : VFPU_CONST_ZERO;
			int constY = off == 1 ? VFPU_CONST_ONE : VFPU_CONST_ZERO;
			int constZ = off == 2 ? VFPU_CONST_ONE : VFPU_CONST_ZERO;
			int constW = off == 3 ? VFPU_CONST_ONE : VFPU_CONST_ZERO;

			sprefixAdd = VFPU_MAKE_CONSTANTS(constX, constY, constZ, constW);
			break;
		}
		case 6:
			sprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_ZERO, VFPU_CONST_ZERO, VFPU_CONST_ZERO, VFPU_CONST_ZERO);
			break;
		case 7:
			sprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_ONE, VFPU_CONST_ONE, VFPU_CONST_ONE, VFPU_CONST_ONE);
			break;
		default:
			break;
		}
		ApplyPrefixST(mips, &prefixed[off * 4], VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, sprefixRemove, sprefixAdd), V_Quad);
		WriteMatrix(mips, prefixed, sz, vd);
	}
	else
	{
		/* Write mask applies to the final (maybe transposed) row.  Sat causes hang. */
		WriteMatrix(mips, m, sz, vd);
	}
	PC += 4;
	EatPrefixes(mips);
}

void Int_VVectorInit(MIPSState *mips, u32 op)
{
	int vd = _VD;
	VectorSize sz = GetVecSize(op);
	float d[4];

	int constant = VFPU_CONST_ZERO;
	u32 sprefixRemove, sprefixAdd;

	switch ((op >> 16) & 0xF)
	{
	case 6: constant = VFPU_CONST_ZERO; break; /* vzero */
	case 7: constant = VFPU_CONST_ONE; break; /* vone */
	default:
		PC += 4;
		EatPrefixes(mips);
		return;
	}

	/* The S prefix generates constants, but negate is still respected. */
	sprefixRemove = VFPU_ANY_SWIZZLE();
	sprefixAdd = VFPU_MAKE_CONSTANTS(constant, constant, constant, constant);
	ApplyPrefixST(mips, d, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, sprefixRemove, sprefixAdd), sz);

	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);

	EatPrefixes(mips);
	PC += 4;
}

void Int_Viim(MIPSState *mips, u32 op)
{
	int vt = _VT;
	s32 imm = (s16)(op & 0xFFFF);
	u16 uimm16 = (op & 0xFFFF);
	float f[1];
	int type = (op >> 23) & 7;

	if (type == 6)
		f[0] = (float)imm; /* viim */
	else if (type == 7)
		f[0] = Float16ToFloat32((u16)uimm16); /* vfim */
	else
		f[0] = 0;

	ApplyPrefixD(mips, f, V_Single);
	WriteVector(mips, f, V_Single, vt);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vidt(MIPSState *mips, u32 op)
{
	int vd = _VD;
	VectorSize sz = GetVecSize(op);
	float f[4];

	/* The S prefix generates constants, but negate is still respected. */
	int offmask = sz == V_Quad || sz == V_Triple ? 3 : 1;
	int off = vd & offmask;
	/* If it's a pair, the identity starts in a different position. */
	int constX = off == (0 & offmask) ? VFPU_CONST_ONE : VFPU_CONST_ZERO;
	int constY = off == (1 & offmask) ? VFPU_CONST_ONE : VFPU_CONST_ZERO;
	int constZ = off == (2 & offmask) ? VFPU_CONST_ONE : VFPU_CONST_ZERO;
	int constW = off == (3 & offmask) ? VFPU_CONST_ONE : VFPU_CONST_ZERO;

	u32 sprefixRemove = VFPU_ANY_SWIZZLE();
	u32 sprefixAdd = VFPU_MAKE_CONSTANTS(constX, constY, constZ, constW);

	ApplyPrefixST(mips, f, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, sprefixRemove, sprefixAdd), sz);

	ApplyPrefixD(mips, f, sz);
	WriteVector(mips, f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

/* The test really needs some work. */
void Int_Vmmul(MIPSState *mips, u32 op)
{
	float s[16] = { 0 }, t[16] = { 0 }, d[16];

	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	MatrixSize sz = GetMtxSize(op);
	int n = GetMatrixSide(sz);
	bool useAccurateDot;
	int a;
	ReadMatrix(mips, s, sz, vs);
	ReadMatrix(mips, t, sz, vt);

	/* TODO: Always use the more accurate path in interpreter? */
	useAccurateDot = psp_compat_flags()->MoreAccurateVMMUL;
	for (a = 0; a < n; a++)
	{
		int b;

		for (b = 0; b < n; b++)
		{
			union
			{
				float f;
				u32 u;
			} sum = { 0.0f };
			if (a == n - 1 && b == n - 1)
			{
				/* S and T prefixes work on the final (or maybe first, in reverse?) dot. */
				ApplySwizzleS(mips, &s[b * 4], V_Quad);
				ApplySwizzleT(mips, &t[a * 4], V_Quad);
			}

			if (useAccurateDot)
			{
				sum.f = vfpu_dot(&s[b * 4], &t[a * 4]);
				if (my_isnan(sum.f))
					sum.u = 0x7f800001;
				else if ((sum.u & 0x7F800000) == 0)
					sum.u &= 0xFF800000;
			}
			else
			{
				if (a == n - 1 && b == n - 1)
				{
					int c;

					for (c = 0; c < 4; c++)
						sum.f += s[b * 4 + c] * t[a * 4 + c];
				}
				else
				{
					int c;

					for (c = 0; c < n; c++)
						sum.f += s[b * 4 + c] * t[a * 4 + c];
				}
			}

			d[a * 4 + b] = sum.f;
		}
	}

	/* The D prefix applies ONLY to the final element, but sat does work. */
	use_last_lane_prefix_d(mips, n - 1);
	ApplyPrefixD(mips, &d[4 * (n - 1)], V_Quad);
	WriteMatrix(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vmscl(MIPSState *mips, u32 op)
{
	float s[16] = { 0 }, t[4] = { 0 }, d[16];

	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	MatrixSize sz = GetMtxSize(op);
	int n = GetMatrixSide(sz);
	int a, tlane, b;
	u32 tprefixRemove, tprefixAdd;

	ReadMatrix(mips, s, sz, vs);
	ReadVector(mips, t, V_Single, vt);

	for (a = 0; a < n - 1; a++)
	{
		int b;

		for (b = 0; b < n; b++)
			d[a * 4 + b] = s[a * 4 + b] * t[0];
	}

	/* S prefix applies to the last row. */
	ApplySwizzleS(mips, &s[(n - 1) * 4], V_Quad);
	/* T prefix applies only for the last row, and is used per element.
	 * This is like vscl, but instead of zzzz it uses xxxx. */
	tlane = (vt >> 5) & 3;
	t[tlane] = t[0];
	tprefixRemove = VFPU_ANY_SWIZZLE();
	tprefixAdd = VFPU_SWIZZLE(tlane, tlane, tlane, tlane);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);

	for (b = 0; b < n; b++)
		d[(n - 1) * 4 + b] = s[(n - 1) * 4 + b] * t[b];

	/* The D prefix is applied to the last row. */
	ApplyPrefixD(mips, &d[(n - 1) * 4], V_Quad);
	WriteMatrix(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vmmov(MIPSState *mips, u32 op)
{
	float s[16] = { 0 };
	int vd = _VD;
	int vs = _VS;
	MatrixSize sz = GetMtxSize(op);
	int off;

	ReadMatrix(mips, s, sz, vs);
	/* S and D prefixes are applied to the last row. */
	off = GetMatrixSide(sz) - 1;
	ApplySwizzleS(mips, &s[off * 4], V_Quad);
	ApplyPrefixD(mips, &s[off * 4], V_Quad);
	WriteMatrix(mips, s, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vflush(MIPSState *mips, u32 op)
{
	VERBOSE_LOG(LOG_CPU, "vflush");
	PC += 4;
	/* Anything with 0xFC000000 is a nop, but only 0xFFFF0000 retains prefixes. */
	if ((op & 0xFFFF0000) != 0xFFFF0000)
		EatPrefixes(mips);
}

void Int_VV2Op(MIPSState *mips, u32 op)
{
	float s[4], d[4];
	int vd = _VD;
	int vs = _VS;
	int optype = (op >> 16) & 0x1f;
	VectorSize sz = GetVecSize(op);
	u32 n = GetNumVectorElements(sz);
	int i;

	ReadVector(mips, s, sz, vs);
	/* Some of these are prefix hacks (affects constants, etc.) */
	switch (optype)
	{
	case 1:
		ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, 0, VFPU_ABS(1, 1, 1, 1)), sz);
		break;
	case 2:
		ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, 0, VFPU_NEGATE(1, 1, 1, 1)), sz);
		break;
	case 16:
	case 17:
	case 18:
	case 19:
	case 20:
	case 21:
	case 22:
	case 23:
		/* Similar to vdiv. An invalid swizzle here zeroes the result, see below. */
		ApplySwizzleS(mips, &s[n - 1], V_Single);
		break;
	case 24:
	case 26:
		/* Similar to above, but also ignores negate. */
		ApplyPrefixST(mips, &s[n - 1], VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, VFPU_NEGATE(1, 0, 0, 0), 0), V_Single);
		break;
	case 28:
		/* Similar to above, but also ignores negate. */
		ApplyPrefixST(mips, &s[n - 1], VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, VFPU_NEGATE(1, 0, 0, 0), 0), V_Single);
		break;
	default:
		ApplySwizzleS(mips, s, sz);
		break;
	}
	for (i = 0; i < (int)n; i++)
	{
		switch (optype)
		{
		case 0: d[i] = s[i]; break; /* vmov */
		case 1: d[i] = s[i]; break; /* vabs (prefix) */
		case 2: d[i] = s[i]; break; /* vneg (prefix) */
		/* vsat0 changes -0.0 to +0.0, both retain NAN. */
		case 4:
			if (s[i] <= 0)
				d[i] = 0;
			else if (s[i] > 1.0f)
				d[i] = 1.0f;
			else
				d[i] = s[i];
			break; /* vsat0 */
		case 5:
			if (s[i] < -1.0f)
				d[i] = -1.0f;
			else if (s[i] > 1.0f)
				d[i] = 1.0f;
			else
				d[i] = s[i];
			break; /* vsat1 */
		case 16: d[i] = vfpu_rcp(s[i]); break; /* vrcp */
		case 17: d[i] = vfpu_rsqrt(s[i]); break; /* vrsq */

		case 18: d[i] = vfpu_sin(s[i]); break; /* vsin */
		case 19: d[i] = vfpu_cos(s[i]); break; /* vcos */
		case 20: d[i] = vfpu_exp2(s[i]); break; /* vexp2 */
		case 21: d[i] = vfpu_log2(s[i]); break; /* vlog2 */
		case 22: d[i] = vfpu_sqrt(s[i]); break; /* vsqrt */
		case 23: d[i] = vfpu_asin(s[i]); break; /* vasin */
		case 24: d[i] = -vfpu_rcp(s[i]); break; /* vnrcp */
		case 26: d[i] = -vfpu_sin(s[i]); break; /* vnsin */
		case 28: d[i] = vfpu_rexp2(s[i]); break; /* vrexp2 */
		default:
			break;
		}
	}
	/* vsat1 is a prefix hack, so 0:1 doesn't apply.  Others don't process sat at all. */
	switch (optype)
	{
	case 5:
		break;
	case 16:
	case 17:
	case 18:
	case 19:
	case 20:
	case 21:
	case 22:
	case 23:
	case 24:
	case 26:
	case 28:
	{
		if (LastLaneSwizzleInvalid(mips, VFPU_CTRL_SPREFIX))
			d[n - 1] = 0.0f;
		/* Only the last element gets the mask applied. */
		use_last_lane_prefix_d(mips, n - 1);
		ApplyPrefixD(mips, d, sz);
		break;
	}
	default:
		ApplyPrefixD(mips, d, sz);
	}
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vocp(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u32 sprefixAdd, tprefixRemove, tprefixAdd;
	int i;

	ReadVector(mips, s, sz, vs);

	/* S prefix forces the negate flags. */
	sprefixAdd = VFPU_NEGATE(1, 1, 1, 1);
	ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, 0, sprefixAdd), sz);

	/* T prefix forces constants on and regnum to 1.
	 * That means negate still works, and abs activates a different constant. */
	tprefixRemove = VFPU_ANY_SWIZZLE();
	tprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_ONE, VFPU_CONST_ONE, VFPU_CONST_ONE, VFPU_CONST_ONE);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

	for (i = 0; i < GetNumVectorElements(sz); i++)
	{
		/* Always positive NaN.  Note that s is always negated from the registers. */
		d[i] = my_isnan(s[i]) ? float_from_bits(float_to_bits(s[i]) & 0x7FFFFFFF) : t[i] + s[i];
	}
	RetainInvalidSwizzleST(mips, d, sz);
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsocp(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	VectorSize outSize = GetDoubleVectorSizeSafe(sz);
	u32 sprefixRemove, sprefixAdd, tprefixRemove, tprefixAdd;

	if (outSize == V_Invalid)
		outSize = V_Quad;
	ReadVector(mips, s, sz, vs);

	/* S prefix forces negate in even/odd and xxyy swizzle.
	 * abs works, and applies to final position (not source.) */
	sprefixRemove = VFPU_ANY_SWIZZLE() | VFPU_NEGATE(1, 1, 1, 1);
	sprefixAdd = VFPU_SWIZZLE(0, 0, 1, 1) | VFPU_NEGATE(1, 0, 1, 0);
	ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, sprefixRemove, sprefixAdd), outSize);

	/* T prefix forces constants on and regnum to 1, 0, 1, 0.
	 * That means negate still works, and abs activates a different constant. */
	tprefixRemove = VFPU_ANY_SWIZZLE();
	tprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_ONE, VFPU_CONST_ZERO, VFPU_CONST_ONE, VFPU_CONST_ZERO);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), outSize);

	/* Essentially D prefix saturation is forced. */
	d[0] = nanclamp(t[0] + s[0], 0.0f, 1.0f);
	d[1] = nanclamp(t[1] + s[1], 0.0f, 1.0f);
	if (outSize == V_Quad)
	{
		d[2] = nanclamp(t[2] + s[2], 0.0f, 1.0f);
		d[3] = nanclamp(t[3] + s[3], 0.0f, 1.0f);
	}
	WriteVector(mips, d, outSize, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsgn(MIPSState *mips, u32 op)
{
	const u32 sprefix = mips->vfpuCtrl[VFPU_CTRL_SPREFIX];
	float s[4] = { 0 }, t[4], d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u32 tprefixRemove, tprefixAdd;
	int n, i;

	ReadVector(mips, s, sz, vs);

	/* Not sure who would do this, but using abs/neg allows a compare against 3 or -3. */
	tprefixRemove = VFPU_ANY_SWIZZLE();
	tprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_ZERO, VFPU_CONST_ZERO, VFPU_CONST_ZERO, VFPU_CONST_ZERO);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

	n = GetNumVectorElements(sz);
	ApplySwizzleS(mips, s, V_Quad);

	for (i = 0; i < n; i++)
	{
		float diff = s[i] - t[i];

		/* To handle NaNs correctly, we do this with integer hackery. A denormal difference
		 * is zero, like everywhere else on the VFPU. */
		u32 val;
		memcpy(&val, &diff, sizeof(u32));
		/* Compare with a swizzled value out of bounds always produces 0. */
		if ((val & 0x7F800000) == 0 || ((int)((sprefix >> (i * 2)) & 3) >= n && !((sprefix >> (12 + i)) & 1)))
			d[i] = 0.0f;
		else if ((val >> 31) == 0)
			d[i] = 1.0f;
		else
			d[i] = -1.0f;
	}
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vf2i(MIPSState *mips, u32 op)
{
	float s[4];
	int d[4];
	int vd = _VD;
	int vs = _VS;
	int imm = (op >> 16) & 0x1f;
	float mult = (float)(1UL << imm);
	VectorSize sz = GetVecSize(op);
	int i;

	ReadVector(mips, s, sz, vs);
	/* Negate, abs, and constants apply as you'd expect to the bits. */
	ApplySwizzleS(mips, s, sz);
	for (i = 0; i < GetNumVectorElements(sz); i++)
	{
		double sv;

		if (my_isnan(s[i]))
		{
			d[i] = 0x7FFFFFFF;
			continue;
		}
		sv = s[i] * mult; /* (float)0x7fffffff == (float)0x80000000 */
		/* Cap/floor it to 0x7fffffff / 0x80000000 */
		if (sv > (double)0x7fffffff)
			d[i] = 0x7fffffff;
		else if (sv <= (double)(int)0x80000000)
			d[i] = 0x80000000;
		else
		{
			switch ((op >> 21) & 0x1f)
			{
			case 16: d[i] = (int)round_ieee_754(sv); break; /* n */
			case 17: d[i] = s[i] >= 0 ? (int)floor(sv) : (int)ceil(sv); break; /* z */
			case 18: d[i] = (int)ceil(sv); break; /* u */
			case 19: d[i] = (int)floor(sv); break; /* d */
			default: d[i] = 0x7FFFFFFF; break;
			}
		}
	}
	WriteVector(mips, (float *)d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vi2f(MIPSState *mips, u32 op)
{
	int s[4];
	float d[4];
	int vd = _VD;
	int vs = _VS;
	int imm = (op >> 16) & 0x1f;
	float mult = 1.0f / (float)(1UL << imm);
	VectorSize sz = GetVecSize(op);
	int i;

	ReadVector(mips, (float *)s, sz, vs);
	/* Negate, abs, and constants apply as you'd expect to the bits. */
	ApplySwizzleS(mips, (float *)s, sz);
	for (i = 0; i < GetNumVectorElements(sz); i++)
		d[i] = (float)s[i] * mult;
	/* Sat and mask apply normally. */
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vh2f(MIPSState *mips, u32 op)
{
	u32 s[4];
	u32 d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	VectorSize outsize;

	ReadVector(mips, (float *)s, sz, vs);
	ApplySwizzleS(mips, (float *)s, sz);

	outsize = V_Pair;
	switch (sz)
	{
	case V_Single:
		outsize = V_Pair;
		d[0] = vfpu_h2f(s[0] & 0xFFFF);
		d[1] = vfpu_h2f(s[0] >> 16);
		break;
	case V_Pair:
	default:
		/* All other sizes are treated the same. */
		outsize = V_Quad;
		d[0] = vfpu_h2f(s[0] & 0xFFFF);
		d[1] = vfpu_h2f(s[0] >> 16);
		d[2] = vfpu_h2f(s[1] & 0xFFFF);
		d[3] = vfpu_h2f(s[1] >> 16);
		break;
	}
	ApplyPrefixD(mips, (float *)d, outsize);
	WriteVector(mips, (float *)d, outsize, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vf2h(MIPSState *mips, u32 op)
{
	u32 s[4] = { 0 };
	u32 d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	VectorSize outsize;

	ReadVector(mips, (float *)s, sz, vs);
	/* Swizzle can cause V_Single to properly write both components. */
	ApplySwizzleS(mips, (float *)s, V_Quad);
	/* Negate should not actually apply to invalid swizzle. */
	RetainInvalidSwizzleST(mips, (float *)s, V_Quad);

	outsize = V_Single;
	switch (sz)
	{
	case V_Single:
	case V_Pair:
		outsize = V_Single;
		d[0] = vfpu_f2h(s[0]) | ((u32)vfpu_f2h(s[1]) << 16);
		break;
	case V_Triple:
	case V_Quad:
		outsize = V_Pair;
		d[0] = vfpu_f2h(s[0]) | ((u32)vfpu_f2h(s[1]) << 16);
		d[1] = vfpu_f2h(s[2]) | ((u32)vfpu_f2h(s[3]) << 16);
		break;

	default:
		ERROR_LOG(LOG_CPU, "vf2h with invalid elements");
		break;
	}
	ApplyPrefixD(mips, (float *)d, outsize);
	WriteVector(mips, (float *)d, outsize, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vx2i(MIPSState *mips, u32 op)
{
	u32 s[4], d[4] = { 0 };
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	VectorSize oz = sz;
	int i;

	ReadVector(mips, (float *)s, sz, vs);
	ApplySwizzleS(mips, (float *)s, sz);

	/* TODO: Similar to colorconv, invalid swizzle seems to reuse last output. */
	switch ((op >> 16) & 3)
	{
	case 0: /* vuc2i */
		/* Quad is the only option.
		 * This converts 8-bit unsigned to 31-bit signed, swizzling to saturate.
		 * Similar to 5-bit to 8-bit color swizzling, but clamping to INT_MAX. */
		{
			u32 value = s[0];
			int i;

			for (i = 0; i < 4; i++)
			{
				d[i] = (u32)((u32)(value & 0xFF) * 0x01010101UL) >> 1;
				value >>= 8;
			}
			oz = V_Quad;
		}
		break;

	case 1: /* vc2i */
		/* Quad is the only option
		 * Unlike vuc2i, the source and destination are signed so there is no shift.
		 * It lacks the swizzle because of negative values. */
		{
			u32 value = s[0];

			d[0] = (value & 0xFF) << 24;
			d[1] = (value & 0xFF00) << 16;
			d[2] = (value & 0xFF0000) << 8;
			d[3] = (value & 0xFF000000);
			oz = V_Quad;
		}
		break;

	case 2: /* vus2i */
		/* Note: for some reason, this skips swizzle such that 0xFFFF -> 0x7FFF8000 unlike vuc2i. */
		oz = V_Pair;
		switch (sz)
		{
		case V_Quad:
		case V_Triple:
			sz = V_Pair;
			/* Intentional fallthrough. */
			/* fallthrough */
		case V_Pair:
			oz = V_Quad;
			/* Intentional fallthrough. */
			/* fallthrough */
		case V_Single:
			for (i = 0; i < GetNumVectorElements(sz); i++)
			{
				u32 value = s[i];

				d[i * 2] = (value & 0xFFFF) << 15;
				d[i * 2 + 1] = (value & 0xFFFF0000) >> 1;
			}
			break;

		default:
			ERROR_LOG(LOG_CPU, "vus2i with more than 2 elements");
			break;
		}
		break;

	case 3: /* vs2i */
		oz = V_Pair;
		switch (sz)
		{
		case V_Quad:
		case V_Triple:
			sz = V_Pair;
			/* Intentional fallthrough. */
			/* fallthrough */
		case V_Pair:
			oz = V_Quad;
			/* Intentional fallthrough. */
			/* fallthrough */
		case V_Single:
			for (i = 0; i < GetNumVectorElements(sz); i++)
			{
				u32 value = s[i];

				d[i * 2] = (value & 0xFFFF) << 16;
				d[i * 2 + 1] = value & 0xFFFF0000;
			}
			break;

		default:
			ERROR_LOG(LOG_CPU, "vs2i with more than 2 elements");
			break;
		}
		break;

	default:
		break;
	}

	/* Saturation does in fact apply. */
	ApplyPrefixD(mips, (float *)d, oz);
	WriteVector(mips, (float *)d, oz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vi2x(MIPSState *mips, u32 op)
{
	int s[4] = { 0 };
	u32 d[2] = { 0 };
	const int vd = _VD;
	const int vs = _VS;
	const VectorSize sz = GetVecSize(op);
	VectorSize oz;
	int i;

	ReadVector(mips, (float *)s, sz, vs);
	/* Negate, const, etc. apply as expected. */
	ApplySwizzleS(mips, (float *)s, V_Quad);

	/* TODO: Similar to colorconv, invalid swizzle seems to reuse last output. */
	switch ((op >> 16) & 3)
	{
	case 0: /* vi2uc */
		for (i = 0; i < 4; i++)
		{
			int v = s[i];

			if (v < 0)
				v = 0;
			v >>= 23;
			d[0] |= ((u32)v & 0xFF) << (i * 8);
		}
		oz = V_Single;
		break;

	case 1: /* vi2c */
		for (i = 0; i < 4; i++)
		{
			u32 v = s[i];

			d[0] |= (v >> 24) << (i * 8);
		}
		oz = V_Single;
		break;

	case 2: /* vi2us */
	{
		int elems = (GetNumVectorElements(sz) + 1) / 2;
		int i;

		for (i = 0; i < elems; i++)
		{
			int low = s[i * 2];
			int high = s[i * 2 + 1];

			if (low < 0)
				low = 0;
			if (high < 0)
				high = 0;
			low >>= 15;
			high >>= 15;
			d[i] = low | ((u32)high << 16);
		}
		switch (sz)
		{
		case V_Quad: oz = V_Pair; break;
		case V_Triple: oz = V_Pair; break;
		case V_Pair: oz = V_Single; break;
		case V_Single: oz = V_Single; break;
		default:
			oz = V_Single;
			break;
		}
		break;
	}
	case 3: /* vi2s */
	{
		int elems = (GetNumVectorElements(sz) + 1) / 2;
		int i;

		for (i = 0; i < elems; i++)
		{
			u32 low = s[i * 2];
			u32 high = s[i * 2 + 1];

			low >>= 16;
			high >>= 16;
			d[i] = low | (high << 16);
		}
		switch (sz)
		{
		case V_Quad: oz = V_Pair; break;
		case V_Triple: oz = V_Pair; break;
		case V_Pair: oz = V_Single; break;
		case V_Single: oz = V_Single; break;
		default:
			oz = V_Single;
			break;
		}
		break;
	}
	default:
		oz = V_Single;
		break;
	}
	/* D prefix applies as expected. */
	ApplyPrefixD(mips, (float *)d, oz);
	WriteVector(mips, (float *)d, oz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_ColorConv(MIPSState *mips, u32 op)
{
	int vd = _VD;
	int vs = _VS;
	u32 s[4];
	VectorSize isz = GetVecSize(op);
	VectorSize sz = V_Quad;
	u16 colors[4];
	int i;
	u32 ov[2];

	ReadVector(mips, (float *)s, sz, vs);
	ApplySwizzleS(mips, (float *)s, sz);
	/* TODO: Invalid swizzle values almost seem to use the last value converted in a
	 * previous execution of these ops.  It's a bit odd. */
	for (i = 0; i < 4; i++)
	{
		u32 in = s[i];
		u16 col = 0;

		switch ((op >> 16) & 3)
		{
		case 1: /* 4444 */
		{
			int a = ((in >> 24) & 0xFF) >> 4;
			int b = ((in >> 16) & 0xFF) >> 4;
			int g = ((in >> 8) & 0xFF) >> 4;
			int r = ((in) & 0xFF) >> 4;

			col = (a << 12) | (b << 8) | (g << 4) | (r);
			break;
		}
		case 2: /* 5551 */
		{
			int a = ((in >> 24) & 0xFF) >> 7;
			int b = ((in >> 16) & 0xFF) >> 3;
			int g = ((in >> 8) & 0xFF) >> 3;
			int r = ((in) & 0xFF) >> 3;

			col = (a << 15) | (b << 10) | (g << 5) | (r);
			break;
		}
		case 3: /* 565 */
		{
			int b = ((in >> 16) & 0xFF) >> 3;
			int g = ((in >> 8) & 0xFF) >> 2;
			int r = ((in) & 0xFF) >> 3;

			col = (b << 11) | (g << 5) | (r);
			break;
		}
		}
		colors[i] = col;
	}
	ov[0] = (u32)colors[0] | ((u32)colors[1] << 16);
	ov[1] = (u32)colors[2] | ((u32)colors[3] << 16);
	ApplyPrefixD(mips, (float *)ov, V_Pair);
	WriteVector(mips, (const float *)ov, isz == V_Single ? V_Single : V_Pair, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_VDot(MIPSState *mips, u32 op)
{
	float s[4] = { 0 }, t[4] = { 0 };
	float d = 0.0f;
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	VectorSize sz = GetVecSize(op);
	int i;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, V_Quad);
	ReadVector(mips, t, sz, vt);
	ApplySwizzleT(mips, t, V_Quad);

	for (i = 0; i < 4; i++)
		d += s[i] * t[i];
	ApplyPrefixD(mips, &d, V_Single);
	WriteVector(mips, &d, V_Single, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_VHdp(MIPSState *mips, u32 op)
{
	float s[4] = { 0 }, t[4] = { 0 };
	float d;
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	VectorSize sz = GetVecSize(op);
	u32 sprefixRemove, sprefixAdd;
	float sum;
	int i;

	ReadVector(mips, s, sz, vs);
	ReadVector(mips, t, sz, vt);
	ApplySwizzleT(mips, t, V_Quad);

	/* S prefix forces constant 1 for the last element (w for quad.)
	 * Otherwise it is the same as vdot. */
	if (sz == V_Quad)
	{
		sprefixRemove = VFPU_SWIZZLE(0, 0, 0, 3);
		sprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_NONE, VFPU_CONST_NONE, VFPU_CONST_NONE, VFPU_CONST_ONE);
	}
	else if (sz == V_Triple)
	{
		sprefixRemove = VFPU_SWIZZLE(0, 0, 3, 0);
		sprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_NONE, VFPU_CONST_NONE, VFPU_CONST_ONE, VFPU_CONST_NONE);
	}
	else if (sz == V_Pair)
	{
		sprefixRemove = VFPU_SWIZZLE(0, 3, 0, 0);
		sprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_NONE, VFPU_CONST_ONE, VFPU_CONST_NONE, VFPU_CONST_NONE);
	}
	else
	{
		sprefixRemove = VFPU_SWIZZLE(3, 0, 0, 0);
		sprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_ONE, VFPU_CONST_NONE, VFPU_CONST_NONE, VFPU_CONST_NONE);
	}
	ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, sprefixRemove, sprefixAdd), V_Quad);

	sum = 0.0f;
	for (i = 0; i < 4; i++)
		sum += s[i] * t[i];
	d = my_isnan(sum) ? float_from_bits(float_to_bits(sum) & 0x7FFFFFFF) : sum;
	ApplyPrefixD(mips, &d, V_Single);
	WriteVector(mips, &d, V_Single, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vbfy(MIPSState *mips, u32 op)
{
	float s[4] = { 0 }, t[4] = { 0 }, d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);

	ReadVector(mips, s, sz, vs);
	ReadVector(mips, t, sz, vs);

	if (op & 0x10000)
	{
		/* vbfy2
		 * S prefix forces the negate flags (so z and w are negative.) */
		u32 sprefixAdd = VFPU_NEGATE(0, 0, 1, 1);
		u32 tprefixRemove, tprefixAdd;

		ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, 0, sprefixAdd), sz);

		/* T prefix forces swizzle (zwxy.)
		 * That means negate still works, but constants are a bit weird. */
		tprefixRemove = VFPU_ANY_SWIZZLE();
		tprefixAdd = VFPU_SWIZZLE(2, 3, 0, 1);
		ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

		/* Other sizes don't seem completely predictable. */
		if (sz != V_Quad)
			ERROR_LOG_ONCE(vbfy2, LOG_CPU, "vfby2 with incorrect size");
	}
	else
	{
		/* vbfy1
		 * S prefix forces the negate flags (so y and w are negative.) */
		u32 sprefixAdd = VFPU_NEGATE(0, 1, 0, 1);
		u32 tprefixRemove, tprefixAdd;

		ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, 0, sprefixAdd), sz);

		/* T prefix forces swizzle (yxwz.)
		 * That means negate still works, but constants are a bit weird. */
		tprefixRemove = VFPU_ANY_SWIZZLE();
		tprefixAdd = VFPU_SWIZZLE(1, 0, 3, 2);
		ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

		if (sz != V_Quad && sz != V_Pair)
			ERROR_LOG_ONCE(vbfy2, LOG_CPU, "vfby1 with incorrect size");
	}

	d[0] = s[0] + t[0];
	d[1] = s[1] + t[1];
	d[2] = s[2] + t[2];
	d[3] = s[3] + t[3];

	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsrt1(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u32 tprefixRemove, tprefixAdd;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);
	ReadVector(mips, t, sz, vs);

	/* T is force swizzled to yxwz from S. */
	tprefixRemove = VFPU_SWIZZLE(3, 3, 3, 3);
	tprefixAdd = VFPU_SWIZZLE(1, 0, 3, 2);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

	/* Each pair is compared as (y, x) and (w, z), so a tie keeps the lower lane; vsrt3 and
	 * vsrt4 compare the other way round and keep the upper one. */
	d[0] = vfpu_min(t[0], s[0]);
	d[1] = vfpu_max(s[1], t[1]);
	d[2] = vfpu_min(t[2], s[2]);
	d[3] = vfpu_max(s[3], t[3]);
	RetainInvalidSwizzleST(mips, d, sz);
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsrt2(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u32 tprefixRemove, tprefixAdd;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);
	ReadVector(mips, t, sz, vs);

	/* T is force swizzled to wzyx from S. */
	tprefixRemove = VFPU_SWIZZLE(3, 3, 3, 3);
	tprefixAdd = VFPU_SWIZZLE(3, 2, 1, 0);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

	/* Compared as (w, x) and (z, y), ties keep x and y. */
	d[0] = vfpu_min(t[0], s[0]);
	d[1] = vfpu_min(t[1], s[1]);
	d[2] = vfpu_max(s[2], t[2]);
	d[3] = vfpu_max(s[3], t[3]);
	RetainInvalidSwizzleST(mips, d, sz);
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsrt3(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u32 tprefixRemove, tprefixAdd;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);
	ReadVector(mips, t, sz, vs);

	/* T is force swizzled to yxwz from S. */
	tprefixRemove = VFPU_SWIZZLE(3, 3, 3, 3);
	tprefixAdd = VFPU_SWIZZLE(1, 0, 3, 2);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

	/* Compared as (x, y) and (z, w), ties keep y and w. */
	d[0] = vfpu_max(s[0], t[0]);
	d[1] = vfpu_min(t[1], s[1]);
	d[2] = vfpu_max(s[2], t[2]);
	d[3] = vfpu_min(t[3], s[3]);
	RetainInvalidSwizzleST(mips, d, sz);
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsrt4(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u32 tprefixRemove, tprefixAdd;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);
	ReadVector(mips, t, sz, vs);

	/* T is force swizzled to wzyx from S. */
	tprefixRemove = VFPU_SWIZZLE(3, 3, 3, 3);
	tprefixAdd = VFPU_SWIZZLE(3, 2, 1, 0);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

	/* Compared as (x, w) and (y, z), ties keep w and z. */
	d[0] = vfpu_max(s[0], t[0]);
	d[1] = vfpu_max(s[1], t[1]);
	d[2] = vfpu_min(t[2], s[2]);
	d[3] = vfpu_min(t[3], s[3]);
	RetainInvalidSwizzleST(mips, d, sz);
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vcrs(MIPSState *mips, u32 op)
{
	/* half a cross product */
	float s[4] = { 0 }, t[4] = { 0 }, d[4];
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	VectorSize sz = GetVecSize(op);
	u32 sprefixRemove, sprefixAdd, tprefixRemove, tprefixAdd;

	ReadVector(mips, s, sz, vs);
	ReadVector(mips, t, sz, vt);

	/* S prefix forces swizzle (yzx?.)
	 * That means negate still works, but constants are a bit weird. */
	sprefixRemove = VFPU_SWIZZLE(3, 3, 3, 0);
	sprefixAdd = VFPU_SWIZZLE(1, 2, 0, 0);
	ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, sprefixRemove, sprefixAdd), sz);

	/* T prefix forces swizzle (zxy?.) */
	tprefixRemove = VFPU_SWIZZLE(3, 3, 3, 0);
	tprefixAdd = VFPU_SWIZZLE(2, 0, 1, 0);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), sz);

	d[0] = s[0] * t[0];
	d[1] = s[1] * t[1];
	d[2] = s[2] * t[2];
	d[3] = s[3] * t[3];
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vdet(MIPSState *mips, u32 op)
{
	float s[4] = { 0 }, t[4] = { 0 }, d[4];
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	VectorSize sz = GetVecSize(op);
	u32 tprefixRemove, tprefixAdd;

	/* This is normally V_Pair.  Unfilled s/t values are treated as zero. */
	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, V_Quad);
	ReadVector(mips, t, sz, vt);

	/* T prefix forces swizzle for x and y (yx??.)
	 * That means negate still works, but constants are a bit weird.
	 * Note: there is no forced negation here. */
	tprefixRemove = VFPU_SWIZZLE(3, 3, 0, 0);
	tprefixAdd = VFPU_SWIZZLE(1, 0, 0, 0);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);

	d[0] = s[0] * t[0] - s[1] * t[1];
	d[0] += s[2] * t[2] + s[3] * t[3];

	ApplyPrefixD(mips, d, V_Single);
	WriteVector(mips, d, V_Single, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vfad(MIPSState *mips, u32 op)
{
	float s[4] = { 0 }, t[4] = { 0 };
	float d;
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u32 tprefixRemove, tprefixAdd;
	int i;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, V_Quad);

	/* T prefix generates constants, but abs can change the constant. */
	tprefixRemove = VFPU_ANY_SWIZZLE();
	tprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_ONE, VFPU_CONST_ONE, VFPU_CONST_ONE, VFPU_CONST_ONE);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);

	d = 0.0f;
	for (i = 0; i < 4; i++)
		d += s[i] * t[i];
	ApplyPrefixD(mips, &d, V_Single);
	WriteVector(mips, &d, V_Single, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vavg(MIPSState *mips, u32 op)
{
	float s[4] = { 0 }, t[4] = { 0 };
	float d;
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u32 tprefixRemove, tprefixAdd;
	int i;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, V_Quad);

	/* T prefix generates constants, but supports negate. */
	tprefixRemove = VFPU_ANY_SWIZZLE() | VFPU_ABS(1, 1, 1, 1);
	if (sz == V_Single)
		tprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_ZERO, VFPU_CONST_ZERO, VFPU_CONST_ZERO, VFPU_CONST_ZERO);
	else if (sz == V_Pair)
		tprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_HALF, VFPU_CONST_HALF, VFPU_CONST_HALF, VFPU_CONST_HALF);
	else if (sz == V_Triple)
		tprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_THIRD, VFPU_CONST_THIRD, VFPU_CONST_THIRD, VFPU_CONST_THIRD);
	else if (sz == V_Quad)
		tprefixAdd = VFPU_MAKE_CONSTANTS(VFPU_CONST_FOURTH, VFPU_CONST_FOURTH, VFPU_CONST_FOURTH, VFPU_CONST_FOURTH);
	else
		tprefixAdd = 0;
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);

	d = 0.0f;
	for (i = 0; i < 4; i++)
		d += s[i] * t[i];
	ApplyPrefixD(mips, &d, V_Single);
	WriteVector(mips, &d, V_Single, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_VScl(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	VectorSize sz = GetVecSize(op);
	int tlane, n, i;
	u32 tprefixRemove, tprefixAdd;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);

	/* T prefix forces swizzle (zzzz for some reason, so we force V_Quad.)
	 * That means negate still works, but constants are a bit weird. */
	tlane = (vt >> 5) & 3;
	t[tlane] = V(vt);
	tprefixRemove = VFPU_ANY_SWIZZLE();
	tprefixAdd = VFPU_SWIZZLE(tlane, tlane, tlane, tlane);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);

	n = GetNumVectorElements(sz);
	for (i = 0; i < n; i++)
		d[i] = s[i] * t[i];
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vrnds(MIPSState *mips, u32 op)
{
	int vd = _VD;
	int seed = VI(vd);

	/* Swizzles apply a constant value, constants/abs/neg work to vary the seed. */
	ApplySwizzleS(mips, (float *)(&seed), V_Single);
	vrnd_init((u32)seed, mips->vfpuCtrl + VFPU_CTRL_RCX0);
	PC += 4;
	EatPrefixes(mips);
}

void Int_VrndX(MIPSState *mips, u32 op)
{
	FloatBits d;
	int vd = _VD;
	VectorSize sz = GetVecSize(op);
	u32 n = GetNumVectorElements(sz);
	int i;
	/* Values are written in backwards order. */
	for (i = n - 1; i >= 0; i--)
	{
		switch ((op >> 16) & 0x1f)
		{
		case 1: d.u[i] = vrnd_generate(mips->vfpuCtrl + VFPU_CTRL_RCX0); break; /* vrndi */
		case 2: d.u[i] = 0x3F800000 | (vrnd_generate(mips->vfpuCtrl + VFPU_CTRL_RCX0) & 0x007FFFFF); break; /* vrndf1 (>= 1, < 2) */
		case 3: d.u[i] = 0x40000000 | (vrnd_generate(mips->vfpuCtrl + VFPU_CTRL_RCX0) & 0x007FFFFF); break; /* vrndf2 (>= 2, < 4) */
		default: d.u[i] = 0; break;
		}
	}
	/* D prefix is broken and applies to the last element only (mask and sat.) */
	use_last_lane_prefix_d(mips, n - 1);
	ApplyPrefixD(mips, d.f, sz);
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

/* Generates one line of a rotation matrix around one of the three axes */
void Int_Vrot(MIPSState *mips, u32 op)
{
	float d[4] = { 0 };
	int vd = _VD;
	int vs = _VS;
	int imm = (op >> 16) & 0x1f;
	VectorSize sz = GetVecSize(op);
	bool negSin = (imm & 0x10) != 0;
	int sineLane = (imm >> 2) & 3;
	int cosineLane = imm & 3;

	float sine, cosine;
	u32 dprefixRemove;

	if (mips->vfpuCtrl[VFPU_CTRL_SPREFIX] == 0x000E4)
	{
		vfpu_sincos(V(vs), &sine, &cosine);
		if (negSin)
			sine = -sine;
	}
	else
	{
		/* Swizzle on S is a bit odd here, but generally only applies to sine. */
		float s[4] = { 0 };
		u32 sprefixRemove, sprefixAdd;

		ReadVector(mips, s, V_Single, vs);
		sprefixRemove = VFPU_NEGATE(1, 0, 0, 0);
		/* We apply negSin later, not here.  This handles zero a bit better. */
		sprefixAdd = VFPU_NEGATE(0, 0, 0, 0);
		ApplyPrefixST(mips, s, VFPURewritePrefix(mips, VFPU_CTRL_SPREFIX, sprefixRemove, sprefixAdd), V_Single);

		/* Cosine ignores all prefixes, so take the original. */
		cosine = vfpu_cos(V(vs));
		sine = vfpu_sin(s[0]);

		if (negSin)
			sine = -sine;
		RetainInvalidSwizzleST(mips, &sine, V_Single);
	}

	if (sineLane == cosineLane)
	{
		int i;

		for (i = 0; i < 4; i++)
			d[i] = sine;
	}
	else
		d[sineLane] = sine;

	if (((vd >> 2) & 7) == ((vs >> 2) & 7))
	{
		u8 dregs[4] = { 0 };
		int n, i;
		bool written;

		GetVectorRegs(dregs, sz, vd);
		/* Calculate cosine based on sine/zero result.
		 * Only the first n entries of dregs are valid, the rest are still zero - which would
		 * falsely match vs == 0 (S000). */
		n = GetNumVectorElements(sz);
		written = false;
		for (i = 0; i < n; i++)
		{
			if (vs == dregs[i])
			{
				d[cosineLane] = vfpu_cos(d[i]);
				written = true;
				break;
			}
		}
		if (!written)
			d[cosineLane] = cosine;
	}
	else
		d[cosineLane] = cosine;

	/* D prefix works, just not for the cosine lane.
	 * The saturation field is two bits per element (see ApplyPrefixD), the mask field one. */
	dprefixRemove = (3 << (cosineLane * 2)) | (1 << (8 + cosineLane));
	mips->vfpuCtrl[VFPU_CTRL_DPREFIX] &= 0xFFFFF ^ dprefixRemove;
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vtfm(MIPSState *mips, u32 op)
{
	float s[16] = { 0 }, t[4] = { 0 };
	FloatBits d;
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	int ins = (op >> 23) & 3;
	int i;
	int k;

	VectorSize sz = (VectorSize)(ins + 1);
	MatrixSize msz = (MatrixSize)(ins + 1);
	int n = GetNumVectorElements(GetVecSize(op));

	int tn = MIN(n, ins + 1);
	int constX, constY, constZ, constW;
	u32 tprefixRemove, tprefixAdd;

	ReadMatrix(mips, s, msz, vs);
	ReadVector(mips, t, sz, vt);

	for (i = 0; i < ins; i++)
	{
		int k;

		d.f[i] = s[i * 4] * t[0];
		for (k = 1; k < tn; k++)
			d.f[i] += s[i * 4 + k] * t[k];
		if (ins >= n)
			d.f[i] += s[i * 4 + ins];
	}

	/* S and T prefixes apply for the final row only.
	 * The T prefix is used to apply zero/one constants, but abs still changes it. */
	ApplySwizzleS(mips, &s[ins * 4], V_Quad);
	constX = VFPU_CONST_NONE;
	constY = n < 2 ? VFPU_CONST_ZERO : VFPU_CONST_NONE;
	constZ = n < 3 ? VFPU_CONST_ZERO : VFPU_CONST_NONE;
	constW = n < 4 ? VFPU_CONST_ZERO : VFPU_CONST_NONE;
	if (ins >= n)
	{
		if (ins == 1)
			constY = VFPU_CONST_ONE;
		else if (ins == 2)
			constZ = VFPU_CONST_ONE;
		else if (ins == 3)
			constW = VFPU_CONST_ONE;
	}
	tprefixRemove = VFPU_SWIZZLE(0, n < 2 ? 3 : 0, n < 3 ? 3 : 0, n < 4 ? 3 : 0);
	tprefixAdd = VFPU_MAKE_CONSTANTS(constX, constY, constZ, constW);
	ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);

	/* Really this is the operation all rows probably use (with constant wiring.) */
	d.f[ins] = s[ins * 4] * t[0];
	for (k = 1; k < 4; k++)
		d.f[ins] += s[ins * 4 + k] * t[k];

	/* D prefix applies to the last element only. */
	use_last_lane_prefix_d(mips, ins);
	ApplyPrefixD(mips, d.f, sz);
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_SV(MIPSState *mips, u32 op)
{
	s32 imm = (s16)(op & 0xFFFC);
	int vt = ((op >> 16) & 0x1f) | ((op & 3) << 5);
	int rs = _RS;
	u32 addr = R(rs) + imm;

	switch (op >> 26)
	{
	case 50: /* lv.s */
		if (!IsValid4AlignedAddress(addr))
		{
			Core_MemoryException(addr, 4, PC, MEMORY_EXCEPTION_READ_WORD, "lv.s");
			VI(vt) = 0;
			break;
		}
		VI(vt) = ReadUnchecked_U32(addr);
		break;
	case 58: /* sv.s */
		if (!IsValid4AlignedAddress(addr))
		{
			Core_MemoryException(addr, 4, PC, MEMORY_EXCEPTION_WRITE_WORD, "sv.s");
			break;
		}
		WriteUnchecked_U32(VI(vt), addr);
		break;
	default:
		break;
	}
	PC += 4;
}

void Int_Mftv(MIPSState *mips, u32 op)
{
	int imm = op & 0xFF;
	int rt = _RT;

	switch ((op >> 21) & 0x1f)
	{
	case 3: /* mfv / mfvc */
		/* rt = 0, imm = 255 appears to be used as a CPU interlock by some games. */
		if (rt != 0)
		{
			if (imm < 128)
				R(rt) = VI(imm);
			else if (imm < 128 + VFPU_CTRL_MAX)
			{ /* mfvc */
				R(rt) = mips->vfpuCtrl[imm - 128];
			}
			else
			{
				/* ERROR - maybe need to make this value too an "interlock" value? */
			}
		}
		break;

	case 7: /* mtv */
		if (imm < 128)
			VI(imm) = R(rt);
		else if (imm < 128 + VFPU_CTRL_MAX)
		{ /* mtvc */
			u32 mask;
			if (GetVFPUCtrlMask(imm - 128, &mask))
				mips->vfpuCtrl[imm - 128] = (R(rt) & mask) | GetVFPUCtrlSetBits(imm - 128);
		}
		else
		{
			/* ERROR */
		}
		break;

	default:
		break;
	}
	PC += 4;
}

void Int_Vmfvc(MIPSState *mips, u32 op)
{
	int vd = _VD;
	int imm = (op >> 8) & 0x7F;

	if (imm < VFPU_CTRL_MAX)
		VI(vd) = mips->vfpuCtrl[imm];
	else
		VI(vd) = 0;
	PC += 4;
}

void Int_Vmtvc(MIPSState *mips, u32 op)
{
	int vs = _VS;
	int imm = op & 0x7F;

	if (imm < VFPU_CTRL_MAX)
	{
		u32 mask;

		if (GetVFPUCtrlMask(imm, &mask))
			mips->vfpuCtrl[imm] = (VI(vs) & mask) | GetVFPUCtrlSetBits(imm);
	}
	PC += 4;
}

void Int_Vcst(MIPSState *mips, u32 op)
{
	int conNum = (op >> 16) & 0x1f;
	int vd = _VD;

	VectorSize sz = GetVecSize(op);
	float temp[4];

	temp[0] = temp[1] = temp[2] = temp[3] = cst_constants[conNum];
	ApplyPrefixD(mips, temp, sz);
	WriteVector(mips, temp, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vcmp(MIPSState *mips, u32 op)
{
	int vs = _VS;
	int vt = _VT;
	int cond = op & 0xf;
	VectorSize sz = GetVecSize(op);
	int n = GetNumVectorElements(sz);
	float s[4];
	float t[4];
	int cc, or_val, and_val, affected_bits, i;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);
	ReadVector(mips, t, sz, vt);
	ApplySwizzleT(mips, t, sz);
	cc = 0;
	or_val = 0;
	and_val = 1;
	affected_bits = (1 << 4) | (1 << 5); /* 4 and 5 */
	for (i = 0; i < n; i++)
	{
		int c;

		/* These set c to 0 or 1, nothing else. */
		switch (cond)
		{
		case VC_FL: c = 0; break;
		case VC_EQ: c = s[i] == t[i]; break;
		case VC_LT: c = s[i] < t[i]; break;
		case VC_LE: c = s[i] <= t[i]; break;

		case VC_TR: c = 1; break;
		case VC_NE: c = s[i] != t[i]; break;
		case VC_GE: c = s[i] >= t[i]; break;
		case VC_GT: c = s[i] > t[i]; break;

		case VC_EZ: c = s[i] == 0.0f || s[i] == -0.0f; break;
		case VC_EN: c = my_isnan(s[i]); break;
		case VC_EI: c = my_isinf(s[i]); break;
		case VC_ES: c = my_isnanorinf(s[i]); break; /* Tekken Dark Resurrection */

		case VC_NZ: c = s[i] != 0; break;
		case VC_NN: c = !my_isnan(s[i]); break;
		case VC_NI: c = !my_isinf(s[i]); break;
		case VC_NS: c = !(my_isnanorinf(s[i])); break; /* How about t[i] ? */

		default:
			PC += 4;
			EatPrefixes(mips);
			return;
		}
		cc |= (c << i);
		or_val |= c;
		and_val &= c;
		affected_bits |= 1 << i;
	}
	/* Use masking to only change the affected bits */
	mips->vfpuCtrl[VFPU_CTRL_CC] =
		(mips->vfpuCtrl[VFPU_CTRL_CC] & ~affected_bits) |
		((cc | (or_val << 4) | (and_val << 5)) & affected_bits);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vminmax(MIPSState *mips, u32 op)
{
	FloatBits s, t, d;
	int vt = _VT;
	int vs = _VS;
	int vd = _VD;
	VectorSize sz = GetVecSize(op);
	int numElements = GetNumVectorElements(sz);
	int i;

	ReadVector(mips, s.f, sz, vs);
	ApplySwizzleS(mips, s.f, sz);
	ReadVector(mips, t.f, sz, vt);
	ApplySwizzleT(mips, t.f, sz);

	/* If both are zero, take t's sign.
	 * Otherwise: -NAN < -INF < real < INF < NAN (higher mantissa is farther from 0.) */

	switch ((op >> 23) & 3)
	{
	case 2: /* vmin */
		for (i = 0; i < numElements; i++)
		{
			if (my_isnanorinf(s.f[i]) || my_isnanorinf(t.f[i]))
			{
				/* If both are negative, we flip the comparison (not two's compliment.) */
				if (s.i[i] < 0 && t.i[i] < 0)
				{
					/* If at least one side is NAN, we take the highest mantissa bits. */
					d.i[i] = MAX(s.i[i], t.i[i]);
				}
				else
				{
					/* Otherwise, we take the lowest value (negative or lowest mantissa.) */
					d.i[i] = MIN(s.i[i], t.i[i]);
				}
			}
			else
				d.f[i] = MIN(s.f[i], t.f[i]);
		}
		break;
	case 3: /* vmax */
		for (i = 0; i < numElements; i++)
		{
			/* This is the same logic as vmin, just reversed. */
			if (my_isnanorinf(s.f[i]) || my_isnanorinf(t.f[i]))
			{
				if (s.i[i] < 0 && t.i[i] < 0)
					d.i[i] = MIN(s.i[i], t.i[i]);
				else
					d.i[i] = MAX(s.i[i], t.i[i]);
			}
			else
				d.f[i] = MAX(s.f[i], t.f[i]);
		}
		break;
	default:
		PC += 4;
		EatPrefixes(mips);
		return;
	}
	RetainInvalidSwizzleST(mips, d.f, sz);
	ApplyPrefixD(mips, d.f, sz);
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vscmp(MIPSState *mips, u32 op)
{
	FloatBits s, t, d;
	int vt = _VT;
	int vs = _VS;
	int vd = _VD;
	VectorSize sz = GetVecSize(op);
	int n, i;

	ReadVector(mips, s.f, sz, vs);
	ApplySwizzleS(mips, s.f, sz);
	ReadVector(mips, t.f, sz, vt);
	ApplySwizzleT(mips, t.f, sz);
	n = GetNumVectorElements(sz);
	for (i = 0; i < n; i++)
	{
		float a = s.f[i] - t.f[i];

		if (my_isnan(a))
		{
			/* NAN/INF are treated as just larger numbers, as in vmin/vmax. */
			const s32 sOrder = s.i[i] < 0 ? -(s32)(s.u[i] & 0x7FFFFFFF) : s.i[i];
			const s32 tOrder = t.i[i] < 0 ? -(s32)(t.u[i] & 0x7FFFFFFF) : t.i[i];

			d.f[i] = (float)((sOrder > tOrder) - (sOrder < tOrder));
		}
		else
			d.f[i] = (float)((0.0f < a) - (a < 0.0f));
	}
	RetainInvalidSwizzleST(mips, d.f, sz);
	ApplyPrefixD(mips, d.f, sz);
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsge(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vt = _VT;
	int vs = _VS;
	int vd = _VD;
	VectorSize sz = GetVecSize(op);
	int numElements = GetNumVectorElements(sz);
	int i;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);
	ReadVector(mips, t, sz, vt);
	ApplySwizzleT(mips, t, sz);
	for (i = 0; i < numElements; i++)
	{
		if (my_isnan(s[i]) || my_isnan(t[i]))
			d[i] = 0.0f;
		else
			d[i] = s[i] >= t[i] ? 1.0f : 0.0f;
	}
	RetainInvalidSwizzleST(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vslt(MIPSState *mips, u32 op)
{
	float s[4], t[4], d[4];
	int vt = _VT;
	int vs = _VS;
	int vd = _VD;
	VectorSize sz = GetVecSize(op);
	int numElements = GetNumVectorElements(sz);
	int i;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);
	ReadVector(mips, t, sz, vt);
	ApplySwizzleT(mips, t, sz);
	for (i = 0; i < numElements; i++)
	{
		if (my_isnan(s[i]) || my_isnan(t[i]))
			d[i] = 0.0f;
		else
			d[i] = s[i] < t[i] ? 1.0f : 0.0f;
	}
	RetainInvalidSwizzleST(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vcmov(MIPSState *mips, u32 op)
{
	int vs = _VS;
	int vd = _VD;
	int tf = (op >> 19) & 1;
	int imm3 = (op >> 16) & 7;
	VectorSize sz = GetVecSize(op);
	int n = GetNumVectorElements(sz);
	float s[4];
	float d[4];
	int CC;

	ReadVector(mips, s, sz, vs);
	ApplySwizzleS(mips, s, sz);
	/* Not only is D read (as T), but the T prefix applies to it. */
	ReadVector(mips, d, sz, vd);
	ApplySwizzleT(mips, d, sz);

	CC = mips->vfpuCtrl[VFPU_CTRL_CC];

	if (imm3 < 6)
	{
		if (((CC >> imm3) & 1) == !tf)
		{
			int i;

			for (i = 0; i < n; i++)
				d[i] = s[i];
		}
	}
	else if (imm3 == 6)
	{
		int i;

		for (i = 0; i < n; i++)
		{
			if (((CC >> i) & 1) == !tf)
				d[i] = s[i];
		}
	}
	else
		ERROR_LOG(LOG_CPU, "Bad Imm3 in cmov: %d", imm3);
	ApplyPrefixD(mips, d, sz);
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_VecDo3(MIPSState *mips, u32 op)
{
	float s[4], t[4];
	FloatBits d;
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	VectorSize sz = GetVecSize(op);

	/* 0 vadd, 1 vsub, 7 vdiv, and 8 for the one of the other opcode, vmul */
	const int optype = ((op >> 23) & 7) + ((op >> 26) == 25 ? 8 : 0);
	const u32 n = GetNumVectorElements(sz);
	int i;

	ReadVector(mips, s, sz, vs);
	ReadVector(mips, t, sz, vt);
	if (optype != 7)
	{
		ApplySwizzleS(mips, s, sz);
		ApplySwizzleT(mips, t, sz);
	}
	else
	{
		/* The prefix handling of S/T is a bit odd, probably the HW doesn't do it in parallel.
		 * The X prefix is applied to the last element in sz. A swizzle past x zeroes the
		 * result, see below. */
		ApplySwizzleS(mips, &s[n - 1], V_Single);
		ApplySwizzleT(mips, &t[n - 1], V_Single);
	}

	for (i = 0; i < (int)n; i++)
	{
		switch (optype)
		{
		case 0: d.f[i] = s[i] + t[i]; break; /* vadd */
		case 1: d.f[i] = s[i] - t[i]; break; /* vsub */
		case 7: d.f[i] = s[i] / t[i]; break; /* vdiv */
		case 8: d.f[i] = s[i] * t[i]; break; /* vmul */
		}
	}

	/* For vdiv only, the D prefix only applies mask (and like S/T, x applied to last.) */
	if (optype == 7)
	{
		if (LastLaneSwizzleInvalid(mips, VFPU_CTRL_SPREFIX) || LastLaneSwizzleInvalid(mips, VFPU_CTRL_TPREFIX))
			d.f[n - 1] = 0.0f;
		use_last_lane_prefix_d(mips, n - 1);
		ApplyPrefixD(mips, d.f, sz);
	}
	else
	{
		RetainInvalidSwizzleST(mips, d.f, sz);
		ApplyPrefixD(mips, d.f, sz);
	}
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_CrossQuat(MIPSState *mips, u32 op)
{
	float s[4] = { 0 }, t[4] = { 0 }, d[4];
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	VectorSize sz = GetVecSize(op);
	u32 n = GetNumVectorElements(sz);
	u32 tprefixRemove, tprefixAdd;

	ReadVector(mips, s, sz, vs);
	ReadVector(mips, t, sz, vt);

	tprefixRemove = VFPU_ANY_SWIZZLE() | VFPU_NEGATE(1, 1, 1, 1);

	switch (sz)
	{
	case V_Triple: /* vcrsp.t */
	{
		d[0] = s[1] * t[2] - s[2] * t[1];
		d[1] = s[2] * t[0] - s[0] * t[2];

		/* T prefix forces swizzle and negate, can be used to have weird constants. */
		tprefixAdd = VFPU_SWIZZLE(1, 0, 3, 2) | VFPU_NEGATE(0, 1, 0, 0);
		ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);
		ApplySwizzleS(mips, s, V_Quad);
		d[2] = s[0] * t[0] + s[1] * t[1] + s[2] * t[2] + s[3] * t[3];
		break;
	}

	case V_Quad: /* vqmul.q */
	{
		d[0] = s[0] * t[3] + s[1] * t[2] - s[2] * t[1] + s[3] * t[0];
		d[1] = -s[0] * t[2] + s[1] * t[3] + s[2] * t[0] + s[3] * t[1];
		d[2] = s[0] * t[1] - s[1] * t[0] + s[2] * t[3] + s[3] * t[2];

		/* T prefix forces swizzle and negate, can be used to have weird constants. */
		tprefixAdd = VFPU_SWIZZLE(0, 1, 2, 3) | VFPU_NEGATE(1, 1, 1, 0);
		ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);
		ApplySwizzleS(mips, s, sz);
		d[3] = s[0] * t[0] + s[1] * t[1] + s[2] * t[2] + s[3] * t[3];
		break;
	}

	case V_Pair:
		/* t swizzles invalid so the multiply is always zero. */
		d[0] = 0;

		tprefixAdd = VFPU_SWIZZLE(0, 0, 0, 0) | VFPU_NEGATE(0, 0, 0, 0);
		ApplyPrefixST(mips, t, VFPURewritePrefix(mips, VFPU_CTRL_TPREFIX, tprefixRemove, tprefixAdd), V_Quad);
		ApplySwizzleS(mips, s, V_Quad);
		/* It's possible to populate a value by swizzling s[2]. */
		d[1] = s[2] * t[2];
		break;

	case V_Single:
		/* t swizzles invalid so the multiply is always zero. */
		d[0] = 0;
		break;

	default:
		ERROR_LOG(LOG_CPU, "vcrsp/vqmul with invalid elements");
		break;
	}

	/* D prefix applies to the last element only (mask and sat) for pair and larger. */
	if (sz != V_Single)
	{
		use_last_lane_prefix_d(mips, n - 1);
		ApplyPrefixD(mips, d, sz);
	}
	else
	{
		/* Single always seems to write out zero. */
		mips->vfpuCtrl[VFPU_CTRL_DPREFIX] = 0;
	}
	WriteVector(mips, d, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vlgb(MIPSState *mips, u32 op)
{
	/* Vector log binary (extract exponent) */
	FloatBits d, s;
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	int exp, i;

	ReadVector(mips, s.f, sz, vs);
	ApplySwizzleS(mips, s.f, sz);

	exp = (s.u[0] & 0x7F800000) >> 23;
	if (exp == 0xFF)
		d.f[0] = s.f[0];
	else if (exp == 0)
		d.f[0] = float_from_bits(0xFF800000);
	else
		d.f[0] = (float)(exp - 127);

	/* If sz is greater than V_Single, the rest are copied unchanged. */
	for (i = 1; i < GetNumVectorElements(sz); ++i)
		d.u[i] = s.u[i];

	RetainInvalidSwizzleST(mips, d.f, sz);
	ApplyPrefixD(mips, d.f, sz);
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vwbn(MIPSState *mips, u32 op)
{
	FloatBits d, s;
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	u8 exp = (u8)((op >> 16) & 0xFF);
	u32 sigbit, prevExp, mantissa;
	int i;

	ReadVector(mips, s.f, sz, vs);
	ApplySwizzleS(mips, s.f, sz);

	sigbit = s.u[0] & 0x80000000;
	prevExp = (s.u[0] & 0x7F800000) >> 23;
	mantissa = (s.u[0] & 0x007FFFFF) | 0x00800000;
	if (prevExp != 0xFF && prevExp != 0)
	{
		if (exp > prevExp)
		{
			s8 shift = (exp - prevExp) & 0xF;

			mantissa = mantissa >> shift;
		}
		else
		{
			s8 shift = (prevExp - exp) & 0xF;

			mantissa = mantissa << shift;
		}
		d.u[0] = sigbit | (mantissa & 0x007FFFFF) | ((u32)exp << 23);
	}
	else
		d.u[0] = s.u[0] | ((u32)exp << 23);

	/* If sz is greater than V_Single, the rest are copied unchanged. */
	for (i = 1; i < GetNumVectorElements(sz); ++i)
		d.u[i] = s.u[i];

	RetainInvalidSwizzleST(mips, d.f, sz);
	ApplyPrefixD(mips, d.f, sz);
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsbn(MIPSState *mips, u32 op)
{
	FloatBits d, s, t;
	int vd = _VD;
	int vs = _VS;
	int vt = _VT;
	VectorSize sz = GetVecSize(op);
	u8 exp;
	u32 prev;
	int i;

	ReadVector(mips, s.f, sz, vs);
	ApplySwizzleS(mips, s.f, sz);
	ReadVector(mips, t.f, sz, vt);
	ApplySwizzleT(mips, t.f, sz);
	/* Swizzle does apply to the value read as an integer. */
	exp = (u8)(127 + t.i[0]);

	/* Simply replace the exponent bits. */
	prev = s.u[0] & 0x7F800000;
	if (prev != 0 && prev != 0x7F800000)
		d.u[0] = (s.u[0] & ~0x7F800000) | ((u32)exp << 23);
	else
		d.u[0] = s.u[0];

	/* If sz is greater than V_Single, the rest are copied unchanged. */
	for (i = 1; i < GetNumVectorElements(sz); ++i)
		d.u[i] = s.u[i];

	ApplyPrefixD(mips, d.f, sz);
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}

void Int_Vsbz(MIPSState *mips, u32 op)
{
	/* Vector scale by zero (set exp to 0 to extract mantissa) */
	FloatBits d, s;
	int vd = _VD;
	int vs = _VS;
	VectorSize sz = GetVecSize(op);
	int i;

	ReadVector(mips, s.f, sz, vs);
	ApplySwizzleS(mips, s.f, sz);

	/* NAN and denormals pass through. */
	if (my_isnan(s.f[0]) || (s.u[0] & 0x7F800000) == 0)
		d.u[0] = s.u[0];
	else
		d.u[0] = (127 << 23) | (s.u[0] & 0x007FFFFF);

	/* If sz is greater than V_Single, the rest are copied unchanged. */
	for (i = 1; i < GetNumVectorElements(sz); ++i)
		d.u[i] = s.u[i];

	ApplyPrefixD(mips, d.f, sz);
	WriteVector(mips, d.f, sz, vd);
	PC += 4;
	EatPrefixes(mips);
}
