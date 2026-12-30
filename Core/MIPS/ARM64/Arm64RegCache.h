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

#ifndef CORE_MIPS_ARM64_ARM64REGCACHE_H
#define CORE_MIPS_ARM64_ARM64REGCACHE_H

#include <stddef.h>
#include "Common/Arm64Emitter.h"
#include "Core/MIPS/MIPSC.h"

/* What is in the registers all the time. The callee saves them.
 * W19 to W23 are some of the guest's registers, see Arm64RegCache.c, and X18 is the system's. */
#define DOWNCOUNTREG W24
#define FLAGTEMPREG  X25 /* the flags, during a delay slot */
#define JITBASEREG   X26
#define CTXREG       X27 /* the state */
#define MEMBASEREG   X28 /* the guest's memory */

/* For everyone, also for short calls */
#define SCRATCH1    W16
#define SCRATCH2    W17
#define SCRATCH1_64 X16
#define SCRATCH2_64 X17

/* How a register is mapped: it's going to be written, and what is in it now doesn't matter. */
#define MAP_DIRTY  1
#define MAP_NOINIT (2 | MAP_DIRTY)

/* The integer registers, hi and lo, the FPU's condition and those of the VFPU */
#define NUM_MIPS_GPRS 36

#ifdef __cplusplus
extern "C" {
#endif

/* The upper half of a register is that of the guest's memory if its lower half is an address in there. That's if the
 * guest's memory starts at a multiple of 4 GB. */
extern bool arm64_pointerify;

/* At the start of a block */
void gpr_start(void);
/* The instruction that is compiled */
void gpr_set_pc(u32 pc);

/* The register it's in, which keeps it until the next one is mapped */
ARM64Reg gpr_map(int preg, int flags);
/* The same with the register added to the start of the guest's memory */
ARM64Reg gpr_map_as_pointer(int preg);
/* Several that are needed at once. What is in rd is lost if avoid_load is set, unless it's one of the others too. */
void gpr_map_in_in(int rd, int rs);
void gpr_map_dirty_in(int rd, int rs, bool avoid_load);
void gpr_map_dirty_in_in(int rd, int rs, int rt, bool avoid_load);
/* These stay where they are until the locks are released. Those that aren't needed are MIPS_REG_INVALID. */
void gpr_spill_lock(int r1, int r2, int r3, int r4);
/* A register for something else, until then */
ARM64Reg gpr_lock_temp(void);
void gpr_release_locks(void);

/* Where it is mapped */
ARM64Reg gpr_R(int preg);
ARM64Reg gpr_RPtr(int preg);
bool gpr_is_in_ram(int preg);
bool gpr_is_mapped_as_pointer(int preg);
/* One that was written after all */
void gpr_mark_dirty(ARM64Reg reg);

/* Those that are known. $zr always is. */
void gpr_set_imm(int preg, u64 value);
bool gpr_is_imm(int preg);
u64 gpr_get_imm(int preg);
/* A register that has the value already, else INVALID_REG */
ARM64Reg gpr_try_map_temp_imm(int preg);

/* Forget what it is, which won't be read again. */
void gpr_discard(int preg);
/* Memory has it afterwards. Code of a branch may still use the registers. */
void gpr_flush(int preg);
void gpr_flush_all(void);
/* Only those a function doesn't leave alone */
void gpr_flush_before_call(void);

/* Where it is in the state */
int gpr_offset(int preg);

/* Those that always are in registers, from and to the state */
void gpr_write_load_statics(void);
void gpr_write_save_statics(void);

#ifdef __cplusplus
}
#endif

#endif
