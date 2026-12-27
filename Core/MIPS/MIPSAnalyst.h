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

/* What code does, for the jits and for replacing functions (see MIPSC.h). Instructions are as they are in memory. */

#pragma once

#include <boolean.h>

#include "Core/MIPS/MIPSC.h"

#ifdef __cplusplus
extern "C" {
#endif

/* This tells us if the reg is used within intrs of addr (also includes likely delay slots.) */
bool mips_is_register_used(enum MIPSGPReg reg, u32 addr, int instrs);
/* This tells us if the reg is clobbered within intrs of addr (e.g. it is surely not used.) */
bool mips_is_register_clobbered(enum MIPSGPReg reg, u32 addr, int instrs);

/* Whether the instruction in a branch's delay slot may run before it. Not if it changes one of
 * those registers, or is a branch. */
bool mips_delay_slot_nice_reg(u32 branch, u32 op, enum MIPSGPReg reg1, enum MIPSGPReg reg2);
/* The same for a branch on the VFPU's or FPU's condition. */
bool mips_delay_slot_nice_vfpu(u32 op);
bool mips_delay_slot_nice_fpu(u32 op);
bool mips_is_syscall(u32 op);

#ifdef __cplusplus
}
#endif
