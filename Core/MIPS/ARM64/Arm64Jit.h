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


/* The jit for 64-bit ARM: compiles the guest's code straight to that of the CPU, block by block. */

#ifndef CORE_MIPS_ARM64_ARM64JIT_H
#define CORE_MIPS_ARM64_ARM64JIT_H

#include "Common/Arm64Emitter.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/MIPSTables.h"

#ifdef __cplusplus
extern "C" {
#endif

extern JitState arm64_js;

/* The guest's instructions, by COMPILE_* */
#define X(name) void arm64_comp_##name(void *jit, u32 op);
COMPILE_LIST(X)
#undef X

/* What the functions of the instructions share. SCRATCH1 and SCRATCH2 are theirs. */

/* Everything back to the state in memory */
void arm64_flush_all(void);
/* Only the VFPU's prefixes */
void arm64_flush_prefixes(void);
/* offset: more cycles than were counted. The flags say then whether there are any left. */
void arm64_write_downcount(int offset, bool flags);
/* To the host's mode, before calls of its functions, and back. force: also if the game never set another */
void arm64_restore_rounding(bool force);
void arm64_apply_rounding(bool force);
/* fcr31: what it's set to, 0xFFFFFFFF if that's not known */
void arm64_update_rounding(u32 fcr31);
/* Around calls of functions that use the state */
void arm64_save_static_regs(void);
void arm64_load_static_regs(void);
void arm64_mov_to_pc(ARM64Reg reg);

/* flags: DELAYSLOT_* */
void arm64_compile_delay_slot(int flags);
/* The next instruction was compiled along with this one. */
void arm64_eat_instruction(u32 op);

/* The end of a block. The state has to be in memory. */
void arm64_write_exit(u32 destination, int exit_num);
void arm64_write_exit_reg(ARM64Reg reg);
void arm64_write_syscall_exit(void);

/* The guest's address that rs and offset make, in SCRATCH1 */
void arm64_effective_address(int rs, s16 offset);
/* The same if memory isn't all there: branches to what comes after the access if there is none at that address.
 * Their number, up to ARM64_MAX_SKIPS */
#define ARM64_MAX_SKIPS 4
int arm64_safe_address(int rs, s16 offset, ARM64Reg temp, FixupBranch *skips);
/* Either of them, for what is loaded or stored after rs is mapped */
int arm64_float_address(int rs, s16 offset, FixupBranch *skips);
void arm64_skips_done(const FixupBranch *skips, int count);

#ifdef __cplusplus
}
#endif

/* ISO C has no cast of a function to a pointer. */
#define FN(func) ((const void *)(uintptr_t)(func))

#define COMP_GENERIC(op) arm64_comp_Generic(NULL, op)

#endif
