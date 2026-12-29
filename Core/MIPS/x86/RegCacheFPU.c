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
#include <retro_miscellaneous.h>
#include "Common/LogC.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/RegCacheFPU.h"

static const X64Reg allocation_order[] =
{
#if PPSSPP_ARCH(AMD64)
	XMM6, XMM7, XMM8, XMM9, XMM10, XMM11, XMM12, XMM13, XMM14, XMM15, XMM2, XMM3, XMM4, XMM5
#else
	XMM2, XMM3, XMM4, XMM5, XMM6, XMM7
#endif
};

FPURegCache fpr;

/* What it is at the start of every block */
static FPURegCache initial;
static bool initial_ready;
/* Whether the code can reach the registers rip-relative, which is shorter for those of the VFPU */
static bool use_rip;

static void store_reg(int preg);

static OpArg home_of(int preg)
{
	/* 8 bits are enough for these. */
	if (preg < 32)
		return MDisp(CTXREG, preg * 4);
	if (preg < TEMP0)
		return use_rip ? M(&currentMIPS->v[voffset[preg - 32]]) : MIPSSTATE_VAR_ELEM32(v[0], voffset[preg - 32]);
	return use_rip ? M(&currentMIPS->tempValues[preg - TEMP0]) : MIPSSTATE_VAR_ELEM32(tempValues[0], preg - TEMP0);
}

/* The same as an address of the host */
static const float *address_of(int preg)
{
	return preg < TEMP0 ? &currentMIPS->v[voffset[preg - 32]] : &currentMIPS->tempValues[preg - TEMP0];
}

static bool next_to_each_other(int preg, int next)
{
	/* A temporary is never next to one that's none. */
	return (preg < TEMP0) == (next < TEMP0) && address_of(next) == address_of(preg) + 1;
}

void fpr_start(void)
{
	use_rip = RipAccessible(&currentMIPS->v[0]);
	if (!initial_ready)
	{
		int i;

		memset(&initial, 0, sizeof(initial));
		for (i = 0; i < NUM_X_FPREGS; i++)
			memset(initial.xregs[i].mipsRegs, -1, sizeof(initial.xregs[i].mipsRegs));
		for (i = 0; i < NUM_MIPS_FPRS; i++)
			initial.regs[i].location = home_of(i);
		initial_ready = true;
	}
	fpr = initial;
}

void fpr_lock(int p1, int p2, int p3)
{
	fpr.regs[p1].locked++;
	if (p2 != -1)
		fpr.regs[p2].locked++;
	if (p3 != -1)
		fpr.regs[p3].locked++;
}

void fpr_lock_v(int vreg)
{
	fpr.regs[32 + vreg].locked++;
}

static void lock_v_regs(const u8 *v, int n)
{
	int i;

	for (i = 0; i < n; i++)
		fpr.regs[32 + v[i]].locked++;
}

void fpr_release_v(int vreg)
{
	fpr.regs[32 + vreg].locked = 0;
}

void fpr_release_v_regs(const u8 *v, VectorSize sz)
{
	const int n = GetNumVectorElements(sz);
	int i;

	for (i = 0; i < n; i++)
		fpr.regs[32 + v[i]].locked = 0;
}

static void clear_home(int preg)
{
	fpr.regs[preg].location = home_of(preg);
	fpr.regs[preg].away     = false;
	fpr.regs[preg].lane     = 0;
}

static int swap_to_0(int lane)
{
	static const u8 shuffles[4] = { _MM_SHUFFLE(3, 2, 1, 0), _MM_SHUFFLE(3, 2, 0, 1), _MM_SHUFFLE(3, 0, 1, 2), _MM_SHUFFLE(0, 2, 1, 3) };

	return shuffles[lane];
}

/* Each from that one on by itself */
static void store_lanes(X64Reg xr, int first)
{
	int i;

	for (i = first; i < 4; i++)
	{
		const int preg = fpr.xregs[xr].mipsRegs[i];

		if (preg == -1)
			continue;
		if (fpr.xregs[xr].dirty)
		{
			if (i != 0)
				SHUFPS(xr, R(xr), (u8)swap_to_0(i));
			MOVSS_ST(home_of(preg), xr);
		}
		clear_home(preg);
		fpr.xregs[xr].mipsRegs[i] = -1;
	}
}

static void store_reg(int preg)
{
	X64CachedFPReg *xreg;
	X64Reg xr;

	if (!fpr.regs[preg].away)
		return;
	xr   = op_reg(fpr.regs[preg].location);
	xreg = &fpr.xregs[xr];
	if (fpr.regs[preg].lane != 0)
	{
		const int *const pregs = xreg->mipsRegs;
		const int align        = (int)((uintptr_t)address_of(pregs[0]) & 15);
		int together           = 1;
		int i;

		while (together < 4 && pregs[together] != -1 && next_to_each_other(pregs[together - 1], pregs[together]))
			together++;
		if (together == 4 || (together == 2 && (align & 7) == 0))
		{
			if (xreg->dirty)
			{
				const OpArg home = home_of(pregs[0]);

				if (together == 2)
					MOVQ_xmm_ST(home, xr);
				else if (align == 0)
					MOVAPS_ST(home, xr);
				else
					MOVUPS_ST(home, xr);
			}
			for (i = 0; i < together; i++)
			{
				clear_home(pregs[i]);
				xreg->mipsRegs[i] = -1;
			}
		}
		else
			together = 0;
		store_lanes(xr, together);
	}
	else
	{
		xreg->mipsRegs[0] = -1;
		if (xreg->dirty)
			MOVSS_ST(home_of(preg), xr);
		clear_home(preg);
	}
	xreg->dirty = false;
}

void fpr_store_v(int vreg)
{
	store_reg(32 + vreg);
}

static void discard(int preg)
{
	fpr.regs[preg].tempLocked = false;
	if (fpr.regs[preg].away)
	{
		const X64Reg xr = op_reg(fpr.regs[preg].location);

		if (fpr.regs[preg].lane != 0)
		{
			/* The others are stored. TODO: Potentially this could be more optimal (MOVQ or etc.) */
			fpr.xregs[xr].mipsRegs[fpr.regs[preg].lane - 1] = -1;
			store_lanes(xr, 0);
		}
		else
			fpr.xregs[xr].mipsRegs[0] = -1;
		fpr.xregs[xr].dirty = false;
		clear_home(preg);
	}
}

void fpr_discard_v(int vreg)
{
	discard(32 + vreg);
}

void fpr_discard_vs(int vreg)
{
	if (fpr.regs[32 + vreg].away)
	{
		X64CachedFPReg *const xreg = &fpr.xregs[op_reg(fpr.regs[32 + vreg].location)];
		int i;

		for (i = 0; i < 4; i++)
		{
			const int preg = xreg->mipsRegs[i];

			if (preg != -1)
			{
				clear_home(preg);
				fpr.regs[preg].tempLocked = false;
			}
			xreg->mipsRegs[i] = -1;
		}
		xreg->dirty = false;
	}
	else
		fpr.regs[32 + vreg].tempLocked = false;
}

void fpr_release_all(void)
{
	int i;

	for (i = 0; i < NUM_MIPS_FPRS; i++)
		fpr.regs[i].locked = 0;
	for (i = TEMP0; i < NUM_MIPS_FPRS; i++)
		discard(i);
}

void fpr_flush(void)
{
	int i;

	if (!fpr.pendingFlush)
		return;
	for (i = 0; i < NUM_MIPS_FPRS; i++)
		store_reg(i);
	fpr.pendingFlush = false;
}

int fpr_free_x_regs(X64Reg *regs, int n, bool spill)
{
	int found = 0;
	int i;

	fpr.pendingFlush = true;
	for (i = 0; i < (int)ARRAY_SIZE(allocation_order) && found < n; i++)
	{
		if (fpr.xregs[allocation_order[i]].mipsRegs[0] == -1)
			regs[found++] = allocation_order[i];
	}
	/* TODO: Those first that the next instructions don't use */
	for (i = 0; i < (int)ARRAY_SIZE(allocation_order) && found < n && spill; i++)
	{
		const int preg = fpr.xregs[allocation_order[i]].mipsRegs[0];

		/* Those that were free are taken now. */
		if (preg != -1 && !fpr.regs[preg].locked)
		{
			store_reg(preg);
			regs[found++] = allocation_order[i];
		}
	}
	for (i = found; i < n; i++)
		regs[i] = INVALID_REG;
	return found;
}

static X64Reg free_x_reg(void)
{
	X64Reg reg;

	if (fpr_free_x_regs(&reg, 1, true) != 1)
		ERROR_LOG(LOG_JIT, "All floating point registers are locked at %08x", x86_js.compilerPC);
	return reg;
}

void fpr_map(int preg, bool load, bool dirty)
{
	fpr.pendingFlush = true;
	/* TODO: This could be more optimal. Also check flags. */
	if (fpr.regs[preg].lane != 0)
		store_reg(preg);
	if (!fpr.regs[preg].away)
	{
		const X64Reg xr = free_x_reg();

		fpr.xregs[xr].mipsRegs[0] = preg;
		fpr.xregs[xr].dirty       = dirty;
		if (load)
			MOVSS(xr, fpr.regs[preg].location);
		fpr.regs[preg].location = R(xr);
		fpr.regs[preg].lane     = 0;
		fpr.regs[preg].away     = true;
	}
	else if (dirty)
		fpr.xregs[op_reg(fpr.regs[preg].location)].dirty = true;
}

void fpr_map_v(int vreg, int flags)
{
	fpr_map(32 + vreg, (flags & MAP_NOINIT) != MAP_NOINIT, (flags & MAP_DIRTY) != 0);
}

void fpr_map_v_regs(const u8 *v, VectorSize sz, int flags)
{
	const int n = GetNumVectorElements(sz);
	int i;

	/* All of them first, so that none spills another */
	lock_v_regs(v, n);
	for (i = 0; i < n; i++)
		fpr_map_v(v[i], flags);
	if (flags & MAP_NOLOCK)
	{
		/* They can have been locked before. */
		for (i = 0; i < n; i++)
			fpr.regs[32 + v[i]].locked--;
	}
}

/* Whether they are in one register in that order, and nothing else is */
static bool is_mapped_vs(const u8 *v, int n)
{
	const X64Reg xr = fpr_VSX(v);
	int i;

	for (i = 0; i < n; i++)
	{
		if (fpr.regs[32 + v[i]].lane != i + 1 || fpr_VSX(&v[i]) != xr)
			return false;
	}
	for (i = n; i < 4; i++)
	{
		/* TODO: Optimize this case? It happens. */
		if (fpr.xregs[xr].mipsRegs[i] != -1)
			return false;
	}
	return true;
}

static bool can_map_vs(const u8 *v, int n)
{
	int i;

	if (is_mapped_vs(v, n))
		return true;
	/* TODO: Those that are with others only if locked? Not sure if it will be worth breaking them anyway. */
	for (i = 0; i < n; i++)
	{
		if (fpr.regs[32 + v[i]].lane != 0 || fpr.regs[32 + v[i]].locked)
			return false;
	}
	return true;
}

static void load_x(X64Reg xr, int preg)
{
	if (!op_is_this_reg(fpr.regs[preg].location, xr))
		MOVSS(xr, fpr.regs[preg].location);
}

/* Two to four of them into one register, which is returned. None of them is with others or locked. */
static X64Reg load_vs(const u8 *v, int n)
{
	X64Reg xrs[4]  = { INVALID_REG, INVALID_REG, INVALID_REG, INVALID_REG };
	bool loaded[4] = { false, false, false, false };
	int available  = 0;
	int num_loaded = 0;
	int sequential = 1;
	int i;

	for (i = 0; i < n; i++)
	{
		if (fpr.regs[32 + v[i]].away)
		{
			loaded[i] = true;
			xrs[i]    = fpr_VX(v[i]);
			num_loaded++;
			available++;
		}
	}
	/* Others without spilling */
	if (available < n)
	{
		X64Reg free_regs[4];
		const int count = fpr_free_x_regs(free_regs, n - available, false);
		int next        = 0;

		for (i = 0; i < n && next < count; i++)
		{
			if (xrs[i] == INVALID_REG)
			{
				xrs[i] = free_regs[next++];
				available++;
			}
		}
	}
	while (sequential < n && next_to_each_other(32 + v[sequential - 1], 32 + v[sequential]))
		sequential++;

	/* TODO: Not handling the case of some regs avail and some loaded right now. */
	if (available < n && (sequential != n || num_loaded == n || available == 0))
	{
		available = fpr_free_x_regs(xrs, 2, true);
		if (available < 2)
			ERROR_LOG(LOG_JIT, "No registers to load a vector with at %08x", x86_js.compilerPC);
		/* What was loaded can have been spilled. */
		memset(loaded, 0, sizeof(loaded));
		xrs[2]     = INVALID_REG;
		xrs[3]     = INVALID_REG;
		num_loaded = 0;
	}

	/* With one load, unless all would have to be stored for that */
	if (sequential == n && num_loaded < n)
	{
		const int align = (int)((uintptr_t)address_of(32 + v[0]) & 15);
		X64Reg xr       = INVALID_REG;

		/* TODO: What should we do if some are in regs? Better to assemble? */
		for (i = 0; i < n; i++)
			store_reg(32 + v[i]);
		for (i = 0; i < n && xr == INVALID_REG; i++)
			xr = xrs[i];
		if ((align & 7) == 0 && n == 2)
			MOVQ_xmm(xr, fpr_V(v[0]));
		else if (align == 0)
			MOVAPS(xr, fpr_V(v[0]));
		else
			MOVUPS(xr, fpr_V(v[0]));
		return xr;
	}
	if (available >= n)
	{
		static const u8 order[4] = { 3, 1, 2, 0 };

		for (i = 0; i < 4; i++)
		{
			if (order[i] < n && !loaded[order[i]])
				MOVSS(xrs[order[i]], fpr_V(v[order[i]]));
		}
		if (n == 4)
			UNPCKLPS(xrs[1], R(xrs[3])); /* y, w */
		if (n >= 3)
			UNPCKLPS(xrs[0], R(xrs[2])); /* x, z */
		UNPCKLPS(xrs[0], R(xrs[1]));
		return xrs[0];
	}

	/* Three or four with two registers */
	{
		X64Reg xr1 = n == 3 ? xrs[1] : xrs[3];
		X64Reg xr2 = xrs[2];

		for (i = n - 1; i >= 0 && xr1 == INVALID_REG; i--)
		{
			if (xrs[i] != INVALID_REG && xrs[i] != xr2)
			{
				store_reg(32 + v[i]);
				xr1 = xrs[i];
			}
		}
		for (i = n - 1; i >= 0 && xr2 == INVALID_REG; i--)
		{
			if (xrs[i] != INVALID_REG && xrs[i] != xr1)
			{
				store_reg(32 + v[i]);
				xr2 = xrs[i];
			}
		}

		load_x(xr2, 32 + v[2]);
		if (n == 3)
		{
			load_x(xr1, 32 + v[1]);
			SHUFPS(xr1, R(xr2), _MM_SHUFFLE(3, 0, 0, 0));
		}
		else
		{
			load_x(xr1, 32 + v[3]);
			UNPCKLPS(xr2, R(xr1));
			MOVSS(xr1, fpr_V(v[1]));
			SHUFPS(xr1, R(xr2), _MM_SHUFFLE(1, 0, 0, 3));
		}
		MOVSS(xr2, fpr_V(v[0]));
		MOVSS(xr1, R(xr2));
		return xr1;
	}
}

bool fpr_try_map_vs(const u8 *v, VectorSize sz, int flags)
{
	const int n = GetNumVectorElements(sz);
	bool dirty  = (flags & MAP_DIRTY) != 0;

	if (!can_map_vs(v, n))
		return false;
	if (is_mapped_vs(v, n))
	{
		if (dirty)
			fpr.xregs[fpr_VSX(v)].dirty = true;
	}
	else if (n == 1)
	{
		fpr_map_v(v[0], flags);
		if (fpr_VX(v[0]) == INVALID_REG)
			return false;
		fpr.regs[32 + v[0]].lane = 1;
	}
	else
	{
		const X64Reg xr = (flags & MAP_NOINIT) == MAP_NOINIT ? free_x_reg() : load_vs(v, n);
		int i;

		for (i = 0; i < n; i++)
		{
			MIPSCachedFPReg *const reg = &fpr.regs[32 + v[i]];

			if (reg->away)
			{
				/* The one that had it */
				X64CachedFPReg *const old = &fpr.xregs[op_reg(reg->location)];

				if (old != &fpr.xregs[xr])
					old->mipsRegs[0] = -1;
				if (old->dirty)
				{
					dirty      = true;
					old->dirty = false;
				}
			}
			fpr.xregs[xr].mipsRegs[i] = 32 + v[i];
			reg->location             = R(xr);
			reg->lane                 = i + 1;
			reg->away                 = true;
		}
		fpr.xregs[xr].dirty = dirty;
	}
	if (!(flags & MAP_NOLOCK))
		lock_v_regs(v, n);
	return true;
}

void fpr_map_vs(const u8 *v, VectorSize sz, int flags)
{
	if (!fpr_try_map_vs(v, sz, flags))
	{
		const int n = GetNumVectorElements(sz);
		int i;

		/* TODO: Could be more optimal. */
		for (i = 0; i < n; i++)
			store_reg(32 + v[i]);
		if (!fpr_try_map_vs(v, sz, flags))
			ERROR_LOG(LOG_JIT, "A vector's registers are locked at %08x", x86_js.compilerPC);
	}
}

bool fpr_try_map_dirty_in_vs(const u8 *vd, VectorSize vdsz, const u8 *vs, VectorSize vssz)
{
	bool success;

	if (!can_map_vs(vd, GetNumVectorElements(vdsz)) || !can_map_vs(vs, GetNumVectorElements(vssz)))
		return false;
	/* It can still fail if they overlap. */
	success = fpr_try_map_vs(vs, vssz, 0) && fpr_try_map_vs(vd, vdsz, MAP_NOINIT);
	fpr_release_v_regs(vs, vssz);
	fpr_release_v_regs(vd, vdsz);
	return success;
}

bool fpr_try_map_dirty_in_in_vs(const u8 *vd, VectorSize vdsz, const u8 *vs, VectorSize vssz, const u8 *vt, VectorSize vtsz)
{
	bool success;

	if (!can_map_vs(vd, GetNumVectorElements(vdsz)) || !can_map_vs(vs, GetNumVectorElements(vssz)) || !can_map_vs(vt, GetNumVectorElements(vtsz)))
		return false;
	success = fpr_try_map_vs(vs, vssz, 0) && fpr_try_map_vs(vt, vtsz, 0) && fpr_try_map_vs(vd, vdsz, MAP_NOINIT);
	fpr_release_v_regs(vd, vdsz);
	fpr_release_v_regs(vs, vssz);
	fpr_release_v_regs(vt, vtsz);
	return success;
}

void fpr_simple_v(int vreg, int flags)
{
	MIPSCachedFPReg *const reg = &fpr.regs[32 + vreg];
	const X64Reg xr            = fpr_VX(vreg);

	/* By itself in the first lane it can stay. */
	if (reg->lane == 1 && fpr.xregs[xr].mipsRegs[1] == -1)
	{
		if (flags & MAP_DIRTY)
			fpr.xregs[xr].dirty = true;
		reg->lane = 0;
	}
	else if (reg->lane != 0)
	{
		/* It won't be in a register then, so it doesn't matter if it's dirty. */
		if ((flags & MAP_NOINIT) == MAP_NOINIT)
			discard(32 + vreg);
		else
			store_reg(32 + vreg);
	}
	else if (reg->away && (flags & MAP_DIRTY))
		fpr.xregs[xr].dirty = true;
}

void fpr_simple_v_regs(const u8 *v, VectorSize sz, int flags)
{
	const int n = GetNumVectorElements(sz);
	int i;

	/* TODO: Could be more optimal (in case of Discard or etc.) */
	for (i = 0; i < n; i++)
		fpr_simple_v(v[i], flags);
}

void fpr_simple_m_regs(const u8 *v, MatrixSize sz, int flags)
{
	const int n = GetMatrixSide(sz);
	int i, j;

	for (i = 0; i < n; i++)
	{
		for (j = 0; j < n; j++)
			fpr_simple_v(v[j * 4 + i], flags);
	}
}

static bool temp_is_free(int preg)
{
	return !fpr.regs[preg].away && !fpr.regs[preg].tempLocked;
}

int fpr_temp_v(void)
{
	int i;

	fpr.pendingFlush = true;
	for (i = TEMP0; i < NUM_MIPS_FPRS; i++)
	{
		if (temp_is_free(i))
		{
			fpr.regs[i].tempLocked = true;
			return i - 32;
		}
	}
	ERROR_LOG(LOG_JIT, "All temporaries are in use at %08x", x86_js.compilerPC);
	return -1;
}

bool fpr_temp_vs(u8 *v, VectorSize sz)
{
	const int n = GetNumVectorElements(sz);
	int found   = 0;
	int i, j;

	fpr.pendingFlush = true;
	/* Next to each other if possible */
	for (i = TEMP0; i <= NUM_MIPS_FPRS - n; i++)
	{
		int free_ones = 0;

		if (!temp_is_free(i))
			continue;
		while (free_ones < n && temp_is_free(i + free_ones))
			free_ones++;
		if (free_ones == n)
		{
			for (j = 0; j < n; j++)
				v[j] = (u8)(i + j - 32);
			found = n;
			break;
		}
		if (found < n)
			v[found++] = (u8)(i - 32);
	}
	if (found != n)
		return false;
	for (i = 0; i < n; i++)
		fpr.regs[32 + v[i]].tempLocked = true;
	return true;
}

#endif
