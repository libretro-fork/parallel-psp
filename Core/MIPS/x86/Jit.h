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


/* The jit for x86: compiles the guest's code straight to that of the CPU, block by block. */

#ifndef CORE_MIPS_X86_JIT_H
#define CORE_MIPS_X86_JIT_H

#include "Common/x64Emitter.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/MIPSTables.h"

#ifdef __cplusplus
extern "C" {
#endif

extern JitState x86_js;
extern JitOptions x86_jo;

/* The guest's instructions, by COMPILE_* */
#define X(name) void x86_comp_##name(void *jit, u32 op);
COMPILE_LIST(X)
#undef X

/* What the functions of the instructions share */

/* Everything back to the state in memory */
void x86_flush_all(void);
/* Only the VFPU's prefixes */
void x86_flush_prefixes(void);
/* offset: more cycles than were counted */
void x86_write_downcount(int offset);
/* To the host's mode, before calls of its functions, and back. force: also if the game never set another */
void x86_restore_rounding(bool force);
void x86_apply_rounding(bool force);
/* fcr31: what it's set to, 0xFFFFFFFF if that's not known */
void x86_update_rounding(u32 fcr31);

/* flags: DELAYSLOT_* */
void x86_compile_delay_slot(int flags);
/* The next instruction was compiled along with this one. */
void x86_eat_instruction(u32 op);

/* The end of a block. The state has to be in memory. */
void x86_write_exit(u32 destination, int exit_num);
void x86_write_exit_reg(X64Reg reg);
void x86_write_syscall_exit(void);

/* A call that leaves the registers as they are, for a function that leaves MXCSR alone. Its parameters are set up
 * already, their registers are never in use. */
void x86_call_leaf(const void *func);

/* For the operands the other way round */
CCFlags x86_swap_cc(CCFlags cc);

#ifdef __cplusplus
}
#endif

/* For what SSE instructions read from memory */
#define ALIGNED16_CONST(type, name) CODE_ALIGNED16(const type, name)

#define COMP_GENERIC(op) x86_comp_Generic(NULL, op)

#endif
