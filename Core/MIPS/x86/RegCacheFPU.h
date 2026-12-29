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


/* The registers of the FPU and the VFPU in those of SSE. FPU registers are numbered 0 to 31, those of the VFPU
 * 32 to 159, and after them there are temporaries: 4 each for the S prefix, the T prefix, the D mask, and for work.
 * Functions with a V take numbers of the VFPU, that is without the 32. Two to four of those can share a register
 * ("VS"): V and VS are different states, and each has functions of its own. */

#ifndef CORE_MIPS_X86_REGCACHEFPU_H
#define CORE_MIPS_X86_REGCACHEFPU_H

#include "Core/MIPS/MIPSVFPUUtils.h"
#include "Core/MIPS/x86/RegCache.h"

#undef MAP_NOINIT

enum
{
	TEMP0         = 32 + 128,
	NUM_MIPS_FPRS = 32 + 128 + NUM_X86_FPU_TEMPS
};

#define NUM_X_FPREGS NUM_X_REGS

typedef struct X64CachedFPReg
{
	int mipsRegs[4]; /* -1 for none. Without SIMD it's the first. */
	bool dirty;
} X64CachedFPReg;

typedef struct MIPSCachedFPReg
{
	OpArg location;
	int lane; /* 0: not in a register with others, else its position + 1 */
	bool away; /* not where it is at home, in the state */
	u8 locked;
	bool tempLocked; /* for temporaries */
} MIPSCachedFPReg;

typedef struct FPURegCache
{
	MIPSCachedFPReg regs[NUM_MIPS_FPRS];
	X64CachedFPReg xregs[NUM_X_FPREGS];
	bool pendingFlush;
} FPURegCache;

enum
{
	MAP_DIRTY  = 1,
	MAP_NOINIT = 2 | MAP_DIRTY,
	/* Only for fpr_map_v_regs and fpr_map_vs */
	MAP_NOLOCK = 4
};

#ifdef __cplusplus
extern "C" {
#endif

/* Save and restore it by assignment, and flush it next. */
extern FPURegCache fpr;

/* At the start of a block, with code_ptr there */
void fpr_start(void);
void fpr_flush(void);

void fpr_map(int preg, bool load, bool dirty);
void fpr_map_v(int vreg, int flags);
/* They are locked too. */
void fpr_map_v_regs(const u8 *v, VectorSize sz, int flags);
/* All in one register. TODO: This may trash XMM0/XMM1 some day. */
void fpr_map_vs(const u8 *v, VectorSize sz, int flags);
/* These fail if it would take storing them, such as when they are in other registers already. */
bool fpr_try_map_vs(const u8 *v, VectorSize sz, int flags);
bool fpr_try_map_dirty_in_vs(const u8 *vd, VectorSize vdsz, const u8 *vs, VectorSize vssz);
bool fpr_try_map_dirty_in_in_vs(const u8 *vd, VectorSize vdsz, const u8 *vs, VectorSize vssz, const u8 *vt, VectorSize vtsz);
/* As V registers again */
void fpr_simple_v(int vreg, int flags);
void fpr_simple_v_regs(const u8 *v, VectorSize sz, int flags);
/* By GetMatrixRegs */
void fpr_simple_m_regs(const u8 *v, MatrixSize sz, int flags);

void fpr_store_v(int vreg);
void fpr_discard_v(int vreg);
/* With those it is together with */
void fpr_discard_vs(int vreg);

/* Until the spill locks are released. -1 if there is none, and for 2 and more false */
int fpr_temp_v(void);
bool fpr_temp_vs(u8 *v, VectorSize sz);

/* Locked ones aren't spilled. Those that aren't needed are -1. */
void fpr_lock(int p1, int p2, int p3);
void fpr_lock_v(int vreg);
void fpr_release_v(int vreg);
void fpr_release_v_regs(const u8 *v, VectorSize sz);
/* And the temporaries */
void fpr_release_all(void);

/* Registers of the CPU that nothing is in, INVALID_REG where there is none. Returns how many there are. */
int fpr_free_x_regs(X64Reg *regs, int n, bool spill);

#ifdef __cplusplus
}
#endif

/* Where they are */
static INLINE OpArg fpr_R(int preg) { return fpr.regs[preg].location; }
static INLINE OpArg fpr_V(int vreg) { return fpr.regs[32 + vreg].location; }
static INLINE OpArg fpr_VS(const u8 *v) { return fpr.regs[32 + v[0]].location; }
/* The registers they are in, INVALID_REG if it's in none */
static INLINE X64Reg fpr_RX(int preg) { return fpr.regs[preg].away ? op_reg(fpr.regs[preg].location) : INVALID_REG; }
static INLINE X64Reg fpr_VX(int vreg) { return fpr_RX(32 + vreg); }
static INLINE X64Reg fpr_VSX(const u8 *v) { return fpr_RX(32 + v[0]); }
static INLINE bool fpr_is_mapped(int preg) { return op_is_reg(fpr.regs[preg].location); }
static INLINE bool fpr_x_in_use(X64Reg reg) { return fpr.xregs[reg].mipsRegs[0] != -1; }

#endif
