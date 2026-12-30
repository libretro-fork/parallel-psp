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

#ifndef CORE_MIPS_ARM_ARMREGCACHE_H
#define CORE_MIPS_ARM_ARMREGCACHE_H

#include <stddef.h>
#include "Common/ArmEmitter.h"
#include "Core/MIPS/MIPSC.h"

/* What is in the registers all the time. The callee saves them. R1 to R6 and R12 are some of the guest's registers. */
#define DOWNCOUNTREG R7
#define FLAGTEMPREG  R8  /* the flags, during a delay slot */
#define JITBASEREG   R9
#define CTXREG       R10 /* the state */
#define MEMBASEREG   R11 /* the guest's memory */

/* For everyone. The second one is lost with each call. */
#define SCRATCH1 R0
#define SCRATCH2 R14

/* How a register is mapped: it's going to be written, and what is in it now doesn't matter. */
#define MAP_DIRTY  1
#define MAP_NOINIT (2 | MAP_DIRTY)

/* The integer registers, hi and lo, the FPU's condition and those of the VFPU */
#define NUM_MIPS_GPRS 36

#ifdef __cplusplus
extern "C" {
#endif

/* At the start of a block */
void gpr_start(void);
/* The instruction that is compiled */
void gpr_set_pc(u32 pc);

/* The register it's in, which keeps it until the next one is mapped */
ARMReg gpr_map(int preg, int flags);
/* The same with the register added to the start of the guest's memory */
ARMReg gpr_map_as_pointer(int preg);
/* Several that are needed at once. What is in rd is lost if avoid_load is set, unless it's one of the others too. */
void gpr_map_in_in(int rd, int rs);
void gpr_map_dirty_in(int rd, int rs, bool avoid_load);
void gpr_map_dirty_in_in(int rd, int rs, int rt, bool avoid_load);
void gpr_map_dirty_dirty_in(int rd1, int rd2, int rs, bool avoid_load);
void gpr_map_dirty_dirty_in_in(int rd1, int rd2, int rs, int rt, bool avoid_load);
/* These stay where they are until the locks are released. Those that aren't needed are MIPS_REG_INVALID. */
void gpr_spill_lock(int r1, int r2, int r3, int r4);
void gpr_release_locks(void);

/* Where it is mapped */
ARMReg gpr_R(int preg);
ARMReg gpr_RPtr(int preg);
bool gpr_is_in_ram(int preg);

/* Those that are known. $zr always is. */
void gpr_set_imm(int preg, u32 value);
bool gpr_is_imm(int preg);
u32 gpr_get_imm(int preg);
/* A constant to a register of the CPU, with the help of one that is known if that's shorter */
void gpr_write_imm(ARMReg reg, u32 imm);

/* Forget what it is, which won't be read again. */
void gpr_discard(int preg);
/* Memory has them afterwards. Code of a branch may still use the registers. */
void gpr_flush_all(void);
/* Only those a function doesn't leave alone */
void gpr_flush_before_call(void);

/* Where it is in the state */
int gpr_offset(int preg);

#ifdef __cplusplus
}
#endif

#endif
