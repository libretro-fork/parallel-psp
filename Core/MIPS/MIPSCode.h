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

/* The guest's instructions: their fields, what they do, and the core's own among them. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/MIPS/MIPSC.h"

/* Unlike on the PPC, opcode 0 is not unused and thus we have to choose another fake
 * opcode to represent JIT blocks and other emu hacks.
 * I've chosen 0x68000000. */
#define MIPS_EMUHACK_OPCODE     0x68000000
#define MIPS_EMUHACK_MASK       0xFC000000
#define MIPS_JITBLOCK_MASK      0xFF000000
#define MIPS_EMUHACK_VALUE_MASK 0x00FFFFFF

/* There are 2 bits available for sub-opcodes, 0x03000000. */
#define EMUOP_RUNBLOCK         0  /* Runs a JIT block */
#define EMUOP_RETKERNEL        1  /* Returns to the simulated PSP kernel from a thread */
#define EMUOP_CALL_REPLACEMENT 2

#define MIPS_EMUHACK_CALL_REPLACEMENT (MIPS_EMUHACK_OPCODE | (EMUOP_CALL_REPLACEMENT << 24))

/* The last two for one sub-opcode only. */
#define MIPS_IS_EMUHACK(op)     (((op) & 0xFC000000) == MIPS_EMUHACK_OPCODE)
#define MIPS_IS_RUNBLOCK(op)    (((op) & 0xFF000000) == MIPS_EMUHACK_OPCODE)
#define MIPS_IS_REPLACEMENT(op) (((op) & 0xFF000000) == MIPS_EMUHACK_CALL_REPLACEMENT)

/* Invalid branch target address */
#define INVALIDTARGET 0xFFFFFFFF

/* The instructions to make are in MIPSC.h. */
#define MIPS_GET_OP(op)   (((op)>>26) & 0x3F)
#define MIPS_GET_FUNC(op) ((op) & 0x3F)
#define MIPS_GET_SA(op)   (((op)>>6) & 0x1F)

#define MIPS_GET_RS(op) ((enum MIPSGPReg)(((op)>>21) & 0x1F))
#define MIPS_GET_RT(op) ((enum MIPSGPReg)(((op)>>16) & 0x1F))
#define MIPS_GET_RD(op) ((enum MIPSGPReg)(((op)>>11) & 0x1F))

#define MIPS_GET_FS(op) (((op)>>11) & 0x1F)
#define MIPS_GET_FT(op) (((op)>>16) & 0x1F)
#define MIPS_GET_FD(op) (((op)>>6 ) & 0x1F)

#define MIPS_GET_VD(op) ((op) & 0x7F)
#define MIPS_GET_VS(op) (((op)>>8) & 0x7F)
#define MIPS_GET_VT(op) (((op)>>16) & 0x7F)

/* What mips_op_flags has. */
#define CONDTYPE_MASK   0x00000007
#define CONDTYPE_EQ     0x00000001
#define CONDTYPE_NE     0x00000002
#define CONDTYPE_LEZ    0x00000003
#define CONDTYPE_GTZ    0x00000004
#define CONDTYPE_LTZ    0x00000005
#define CONDTYPE_GEZ    0x00000006

#define CONDTYPE_FPUFALSE   CONDTYPE_EQ
#define CONDTYPE_FPUTRUE    CONDTYPE_NE

/* as long as the other flags are checked,
 * there is no way to misinterpret these
 * as CONDTYPE_X */
#define MEMTYPE_MASK    0x00000007ULL
#define MEMTYPE_BYTE    0x00000001ULL
#define MEMTYPE_HWORD   0x00000002ULL
#define MEMTYPE_WORD    0x00000003ULL
#define MEMTYPE_FLOAT   0x00000004ULL
#define MEMTYPE_VQUAD   0x00000005ULL

#define IS_CONDMOVE     0x00000008ULL
#define DELAYSLOT       0x00000010ULL
#define BAD_INSTRUCTION 0x00000020ULL
#define LIKELY          0x00000040ULL
#define IS_CONDBRANCH   0x00000080ULL
#define IS_JUMP         0x00000100ULL

#define IN_RS           0x00000200ULL
#define IN_RS_ADDR      (0x00000400ULL | IN_RS)
#define IN_RS_SHIFT     (0x00000800ULL | IN_RS)
#define IN_RT           0x00001000ULL
#define IN_SA           0x00002000ULL
#define IN_IMM16        0x00004000ULL
#define IN_IMM26        0x00008000ULL
#define IN_MEM          0x00010000ULL
#define IN_OTHER        0x00020000ULL
#define IN_FPUFLAG      0x00040000ULL
#define IN_VFPU_CC      0x00080000ULL

#define OUT_RT          0x00100000ULL
#define OUT_RD          0x00200000ULL
#define OUT_RA          0x00400000ULL
#define OUT_MEM         0x00800000ULL
#define OUT_OTHER       0x01000000ULL
#define OUT_FPUFLAG     0x02000000ULL
#define OUT_VFPU_CC     0x04000000ULL
#define OUT_EAT_PREFIX  0x08000000ULL

#define VFPU_NO_PREFIX  0x10000000ULL
#define OUT_VFPU_PREFIX 0x20000000ULL
#define IS_VFPU         0x40000000ULL
#define IS_FPU          0x80000000ULL

#define IN_FS           0x000100000000ULL
#define IN_FT           0x000200000000ULL
#define IN_LO           0x000400000000ULL
#define IN_HI           0x000800000000ULL

#define OUT_FD          0x001000000000ULL
#define OUT_FS          0x002000000000ULL
#define OUT_LO          0x004000000000ULL
#define OUT_HI          0x008000000000ULL

#define IN_VS           0x010000000000ULL
#define IN_VT           0x020000000000ULL
#define OUT_FT          0x040000000000ULL

#define OUT_VD          0x100000000000ULL

#define IS_SYSCALL      0x200000000000ULL

/* The conditions of vcmp */
enum VCondition {
	VC_FL,
	VC_EQ,
	VC_LT,
	VC_LE,
	VC_TR,
	VC_NE,
	VC_GE,
	VC_GT,
	VC_EZ,
	VC_EN,
	VC_EI,
	VC_ES,
	VC_NZ,
	VC_NN,
	VC_NI,
	VC_NS
};

/* fcr31, the FPU control/status register, in the standard MIPS layout: bits 0-1 are the
 * rounding mode, 2-6 the sticky Flags, 7-11 the trap Enables, 12-16 the per-instruction Cause,
 * 23 the condition flag (mirrored in fpcond) and 24 flush-to-zero. Each of the three 5-bit
 * fields holds the IEEE exceptions in the same order (inexact, underflow, overflow, divide by
 * zero, invalid operation); only divide by zero is implemented so far, and only in the interpreter. */
#define FCR31_FLAG_DIV_BY_ZERO   (1 << 5)
#define FCR31_ENABLE_DIV_BY_ZERO (1 << 10)
#define FCR31_CAUSE_DIV_BY_ZERO  (1 << 15)

#ifdef __cplusplus
extern "C" {
#endif

/* What it does. BAD_INSTRUCTION if it isn't one. */
u64 mips_op_flags(u32 op);

/* Where the instruction goes, or INVALIDTARGET. */
u32 mips_jump_target(u32 address);
/* Only of a branch that is always taken, or never. */
u32 mips_sure_branch_target(u32 address);

#ifdef __cplusplus
}
#endif
