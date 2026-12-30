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
#include "Common/LogC.h"
#include "Core/MIPS/ARM64/Arm64Jit.h"
#include "Core/MIPS/ARM64/Arm64RegCacheFPU.h"

enum
{
	FIRST_VREG    = 32,
	FIRST_TEMP    = 32 + 128,
	NUM_TEMPS     = 16,
	NUM_MIPS_FPRS = FIRST_TEMP + NUM_TEMPS,
	/* Those before it are for everyone. */
	FIRST_ARM_FPR = 4,
	NUM_ARM_FPRS  = 32
};

/* The register it's in, or -1 if memory has it */
static s8 where[NUM_MIPS_FPRS];
static bool locked[NUM_MIPS_FPRS];
/* Those that are, or were until a while ago */
static u8 lock_list[NUM_MIPS_FPRS];
static int lock_count;
/* A bit for each: temporaries that were handed out, and registers whose memory is old */
static u32 temps_used;
static u32 dirty;
/* What is in them, or -1 */
static s16 has[NUM_ARM_FPRS];
/* Whether there can be any */
static bool in_use;

void fpr_start(void)
{
	memset(where, -1, sizeof(where));
	memset(has, -1, sizeof(has));
	memset(locked, 0, sizeof(locked));
	lock_count = 0;
	temps_used = 0;
	dirty      = 0;
	in_use     = false;
}

/* These are offsets within the MIPSState structure. First there are the GPRS, then FPRS, then the "VFPURs". */
int fpr_offset(int preg)
{
	if (preg < FIRST_VREG)
		return (32 + preg) * 4;
	return (32 + 32 + voffset[preg - FIRST_VREG]) * 4;
}

int fpr_offset_V(int vreg)
{
	return fpr_offset(vreg + FIRST_VREG);
}

/* Without writing it back */
static void discard(int preg)
{
	if (where[preg] >= 0)
	{
		dirty &= ~(1U << where[preg]);
		has[where[preg]] = -1;
	}
	where[preg]  = -1;
	locked[preg] = false;
}

static void discard_temps(void)
{
	int i;

	for (i = 0; temps_used; i++)
	{
		if (temps_used & (1U << i))
			discard(FIRST_TEMP + i);
		temps_used &= ~(1U << i);
	}
}

void fpr_flush_arm_reg(ARM64Reg reg)
{
	const int index = DecodeReg(reg);
	const int preg  = has[index];

	if (preg < 0)
		return;
	/* Temporaries don't have to be anywhere else. */
	if (dirty & (1U << index) && preg < FIRST_TEMP)
		STR_F(32, INDEX_UNSIGNED, S0 + index, CTXREG, fpr_offset(preg));
	dirty &= ~(1U << index);
	where[preg] = -1;
	has[index]  = -1;
}

void fpr_flush_before_call(void)
{
	int i;

	/* Only the bottom 64 bits of D8-D15 are callee-saved, which is all a single needs. */
	for (i = FIRST_ARM_FPR; i < NUM_ARM_FPRS; i++)
	{
		if (i < 8 || i > 15)
			fpr_flush_arm_reg(S0 + i);
	}
}

static bool is_dirty(int preg)
{
	return where[preg] >= 0 && dirty & (1U << where[preg]);
}

void fpr_flush_all(void)
{
	int i;

	if (!in_use)
		return;
	discard_temps();
	/* Two at once where that's possible. The offset of a pair doesn't reach most of the VFPU's.
	 * TODO: with a pointer to the middle of them it would. */
	for (i = 0; i < 31; i++)
	{
		if (!is_dirty(i) || !is_dirty(i + 1))
			continue;
		STP_F(32, INDEX_SIGNED, S0 + where[i], S0 + where[i + 1], CTXREG, fpr_offset(i));
		discard(i);
		discard(i + 1);
	}
	for (i = FIRST_ARM_FPR; i < NUM_ARM_FPRS; i++)
		fpr_flush_arm_reg(S0 + i);
	in_use = false;
}

ARM64Reg fpr_map(int preg, int flags)
{
	int i;

	in_use = true;
	if (where[preg] < 0)
	{
		for (i = FIRST_ARM_FPR; i < NUM_ARM_FPRS && has[i] >= 0; i++)
			;
		/* TODO: Use age or something to choose which register to spill? */
		if (i == NUM_ARM_FPRS)
		{
			for (i = FIRST_ARM_FPR; i < NUM_ARM_FPRS; i++)
			{
				if (!locked[has[i]] && has[i] < FIRST_TEMP)
					break;
			}
			if (i == NUM_ARM_FPRS)
			{
				ERROR_LOG(LOG_JIT, "Out of spillable registers at PC %08x!!!", arm64_js.compilerPC);
				return INVALID_REG;
			}
			fpr_flush_arm_reg(S0 + i);
		}
		if ((flags & MAP_NOINIT) != MAP_NOINIT && preg < FIRST_TEMP)
			LDR_F(32, INDEX_UNSIGNED, S0 + i, CTXREG, fpr_offset(preg));
		has[i]      = (s16)preg;
		where[preg] = (s8)i;
	}
	if (flags & MAP_DIRTY)
		dirty |= 1U << where[preg];
	return S0 + where[preg];
}

static void spill_lock(int preg)
{
	int i;

	if (locked[preg])
		return;
	locked[preg] = true;
	for (i = 0; i < lock_count; i++)
	{
		if (lock_list[i] == preg)
			return;
	}
	lock_list[lock_count++] = (u8)preg;
}

void fpr_release_locks(void)
{
	while (lock_count > 0)
		locked[lock_list[--lock_count]] = false;
	discard_temps();
}

void fpr_map_in_in(int rd, int rs)
{
	spill_lock(rd);
	spill_lock(rs);
	fpr_map(rd, 0);
	fpr_map(rs, 0);
	locked[rd] = false;
	locked[rs] = false;
}

void fpr_map_dirty_in(int rd, int rs, bool avoid_load)
{
	spill_lock(rd);
	spill_lock(rs);
	fpr_map(rd, !avoid_load || rd == rs ? MAP_DIRTY : MAP_NOINIT);
	fpr_map(rs, 0);
	locked[rd] = false;
	locked[rs] = false;
}

void fpr_map_dirty_in_in(int rd, int rs, int rt, bool avoid_load)
{
	spill_lock(rd);
	spill_lock(rs);
	spill_lock(rt);
	fpr_map(rd, !avoid_load || rd == rs || rd == rt ? MAP_DIRTY : MAP_NOINIT);
	fpr_map(rt, 0);
	fpr_map(rs, 0);
	locked[rd] = false;
	locked[rs] = false;
	locked[rt] = false;
}

void fpr_map_V(int vreg, int flags)
{
	fpr_map(vreg + FIRST_VREG, flags);
}

void fpr_map_in_in_V(int vs, int vt)
{
	fpr_map_in_in(vs + FIRST_VREG, vt + FIRST_VREG);
}

void fpr_map_dirty_in_V(int vd, int vs, bool avoid_load)
{
	fpr_map_dirty_in(vd + FIRST_VREG, vs + FIRST_VREG, avoid_load);
}

void fpr_map_dirty_in_in_V(int vd, int vs, int vt, bool avoid_load)
{
	/* vs first */
	fpr_map_dirty_in_in(vd + FIRST_VREG, vt + FIRST_VREG, vs + FIRST_VREG, avoid_load);
}

void fpr_load_V(ARM64Reg reg, int vreg)
{
	FMOV(reg, fpr_map(vreg + FIRST_VREG, 0));
}

void fpr_spill_lock_V(int vreg)
{
	spill_lock(vreg + FIRST_VREG);
}

void fpr_map_lock_V(const u8 *vregs, VectorSize size, int flags)
{
	const int n = GetNumVectorElements(size);
	int i;

	for (i = 0; i < n; i++)
		fpr_spill_lock_V(vregs[i]);
	for (i = 0; i < n; i++)
		fpr_map_V(vregs[i], flags);
}

int fpr_temp_V(void)
{
	int i;

	in_use = true;
	for (i = 0; i < NUM_TEMPS; i++)
	{
		if (!(temps_used & (1U << i)))
		{
			temps_used |= 1U << i;
			return FIRST_TEMP - FIRST_VREG + i;
		}
	}
	ERROR_LOG(LOG_JIT, "Out of temporary registers at PC %08x", arm64_js.compilerPC);
	return -1;
}

ARM64Reg fpr_R(int preg)
{
	if (where[preg] >= 0)
		return S0 + where[preg];
	ERROR_LOG(LOG_JIT, "Reg %i not in ARM reg. compilerPC = %08x", preg, arm64_js.compilerPC);
	return INVALID_REG;
}

ARM64Reg fpr_V(int vreg)
{
	return fpr_R(vreg + FIRST_VREG);
}

bool fpr_is_mapped(int preg)
{
	return where[preg] >= 0;
}

bool fpr_is_mapped_V(int vreg)
{
	return fpr_is_mapped(vreg + FIRST_VREG);
}

#endif
