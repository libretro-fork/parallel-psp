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


/* The jit for 32-bit ARM: compiles the guest's code straight to that of the CPU, block by block. */

#ifndef CORE_MIPS_ARM_ARMJIT_H
#define CORE_MIPS_ARM_ARMJIT_H

#include "Common/ArmEmitter.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/MIPSTables.h"

#ifdef __cplusplus
extern "C" {
#endif

extern JitState arm_js;

/* The guest's instructions, by COMPILE_* */
#define X(name) void arm_comp_##name(void *jit, u32 op);
COMPILE_LIST(X)
#undef X

/* What the functions of the instructions share. SCRATCH1 and SCRATCH2 are theirs, and calls take R1 too. */

/* Everything back to the state in memory */
void arm_flush_all(void);
/* Only the VFPU's prefixes */
void arm_flush_prefixes(void);
/* offset: more cycles than were counted. The flags say then whether there are any left. */
void arm_write_downcount(int offset);
/* To the host's mode, before calls of its functions, and back. force: also if the game never set another */
void arm_restore_rounding(bool force);
void arm_apply_rounding(bool force);
/* fcr31: what it's set to, 0xFFFFFFFF if that's not known */
void arm_update_rounding(u32 fcr31);
/* Around calls of functions that use the state */
void arm_save_downcount(void);
void arm_restore_downcount(void);
void arm_mov_to_pc(ARMReg reg);

/* flags: DELAYSLOT_* */
void arm_compile_delay_slot(int flags);
/* The next instruction was compiled along with this one. */
void arm_eat_instruction(u32 op);

/* The end of a block. The state has to be in memory. */
void arm_write_exit(u32 destination, int exit_num);
void arm_write_exit_reg(ARMReg reg);
void arm_write_syscall_exit(void);

/* The guest's address that rs and offset make, in SCRATCH1 */
void arm_effective_address(int rs, s16 offset);
/* The same if memory isn't all there: the flags are NEQ if there is some at that address, else EQ. */
void arm_safe_address(int rs, s16 offset);
/* Either of them, for floats, after rs is mapped, with the start of the memory added. True if it's the second, and then
 * what follows is only done if there is memory, until SetCC() says otherwise. */
bool arm_float_address(int rs, s16 offset);

/* The modes of the FPSCR to round with */
enum
{
	ROUND_NEAREST = 0,
	ROUND_UP      = 1,
	ROUND_DOWN    = 2,
	ROUND_CURRENT = 4
};
/* True if that had to be changed: SCRATCH2 has the FPSCR from before then, for VMSR. */
bool arm_set_rounding(int mode);

#ifdef __cplusplus
}
#endif

/* ISO C has no cast of a function to a pointer. */
#define FN(func) ((const void *)(uintptr_t)(func))

#define COMP_GENERIC(op) arm_comp_Generic(NULL, op)

#endif
