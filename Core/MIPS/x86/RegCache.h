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


/* The guest's integer registers in those of the CPU, while a block is compiled */

#ifndef CORE_MIPS_X86_REGCACHE_H
#define CORE_MIPS_X86_REGCACHE_H

#include <stddef.h>
#include "ppsspp_config.h"
#include "Common/x64Emitter.h"
#include "Core/MIPS/MIPSC.h"

/* The first of the FPU's registers, from where a displacement of 8 bits reaches the integer registers too */
#if PPSSPP_ARCH(AMD64)
#define MEMBASEREG RBX
#define CTXREG R14
#define JITBASEREG R15
#define NUM_X_REGS 16
#else
#define CTXREG EBP
#define NUM_X_REGS 8
#endif

/* Scratch for everyone, and one that has 8-bit parts */
#define TEMPREG EAX

#define NUM_MIPS_GPRS 36

#define MIPSSTATE_VAR(x) MDisp(CTXREG, (int)(offsetof(MIPSState, x) - offsetof(MIPSState, f[0])))
/* The one that many further on */
#define MIPSSTATE_VAR_ELEM32(x, i) MDisp(CTXREG, (int)(offsetof(MIPSState, x) - offsetof(MIPSState, f[0]) + (i) * 4))

typedef struct MIPSCachedReg
{
	OpArg location;
	bool away; /* not where it is at home, in the state */
	bool locked;
} MIPSCachedReg;

typedef struct X64CachedReg
{
	int mipsReg;
	bool dirty;
	bool free;
	bool allocLocked;
} X64CachedReg;

typedef struct GPRRegCache
{
	MIPSCachedReg regs[NUM_MIPS_GPRS];
	X64CachedReg xregs[NUM_X_REGS];
} GPRRegCache;

#ifdef __cplusplus
extern "C" {
#endif

/* Save and restore it by assignment. */
extern GPRRegCache gpr;

/* At the start of a block */
void gpr_start(void);

/* Forget what they are, which won't be read again. */
void gpr_discard(int preg);
/* Memory has it afterwards. */
void gpr_flush(void);
/* These registers of the CPU are free, and stay that way. The second can be INVALID_REG. */
void gpr_flush_lock_x(X64Reg reg1, X64Reg reg2);
void gpr_store(int preg);

void gpr_map(int preg, bool load, bool dirty);
/* Not a constant, a register or memory */
void gpr_kill_imm(int preg, bool load, bool dirty);
void gpr_set_imm(int preg, u32 value);

/* Locked ones aren't spilled. Those that aren't needed are MIPS_REG_INVALID. */
void gpr_lock(int p1, int p2, int p3);
void gpr_unlock_all(void);
void gpr_unlock_all_x(void);

#ifdef __cplusplus
}
#endif

/* Where it is */
static INLINE OpArg gpr_R(int preg) { return gpr.regs[preg].location; }
/* The register it is in, INVALID_REG if it's in none */
static INLINE X64Reg gpr_RX(int preg) { return gpr.regs[preg].away ? op_reg(gpr.regs[preg].location) : INVALID_REG; }
/* $zr always is one. */
static INLINE bool gpr_is_imm(int preg) { return op_is_imm(gpr.regs[preg].location); }
static INLINE u32 gpr_get_imm(int preg) { return preg == MIPS_REG_ZERO ? 0 : (u32)gpr.regs[preg].location.offset; }
/* It has a register of the guest, or is locked. */
static INLINE bool gpr_x_in_use(X64Reg reg) { return !gpr.xregs[reg].free || gpr.xregs[reg].allocLocked; }

#endif
