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

/* The guest CPU as system calls see it, for C and C++ alike. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

enum MIPSGPReg {
	MIPS_REG_ZERO=0,
	MIPS_REG_COMPILER_SCRATCH=1,

	MIPS_REG_V0=2,
	MIPS_REG_V1=3,

	MIPS_REG_A0=4,
	MIPS_REG_A1=5,
	MIPS_REG_A2=6,
	MIPS_REG_A3=7,
	MIPS_REG_A4=8,
	MIPS_REG_A5=9,

	MIPS_REG_T0=8,  /* alternate names for A4/A5 */
	MIPS_REG_T1=9,
	MIPS_REG_T2=10,
	MIPS_REG_T3=11,
	MIPS_REG_T4=12,
	MIPS_REG_T5=13,
	MIPS_REG_T6=14,
	MIPS_REG_T7=15,

	MIPS_REG_S0=16,
	MIPS_REG_S1=17,
	MIPS_REG_S2=18,
	MIPS_REG_S3=19,
	MIPS_REG_S4=20,
	MIPS_REG_S5=21,
	MIPS_REG_S6=22,
	MIPS_REG_S7=23,
	MIPS_REG_T8=24,
	MIPS_REG_T9=25,
	MIPS_REG_K0=26,
	MIPS_REG_K1=27,
	MIPS_REG_GP=28,
	MIPS_REG_SP=29,
	MIPS_REG_FP=30,
	MIPS_REG_RA=31,

	/* Not real regs, just for convenience/jit mapping. */
	/* NOTE: These are not the same as the offsets the IR has to use! */
	MIPS_REG_HI = 32,
	MIPS_REG_LO = 33,
	MIPS_REG_FPCOND = 34,
	MIPS_REG_VFPUCC = 35,

	MIPS_REG_INVALID=-1
};

enum {
	VFPU_CTRL_SPREFIX,
	VFPU_CTRL_TPREFIX,
	VFPU_CTRL_DPREFIX,
	VFPU_CTRL_CC,
	VFPU_CTRL_INF4,
	VFPU_CTRL_RSV5,
	VFPU_CTRL_RSV6,
	VFPU_CTRL_REV,
	VFPU_CTRL_RCX0,
	VFPU_CTRL_RCX1,
	VFPU_CTRL_RCX2,
	VFPU_CTRL_RCX3,
	VFPU_CTRL_RCX4,
	VFPU_CTRL_RCX5,
	VFPU_CTRL_RCX6,
	VFPU_CTRL_RCX7,

	VFPU_CTRL_MAX
	/* unknown.... */
};

/* Instructions, for code that the core puts into the guest. */
#define MIPS_MAKE_B(offs)   (0x10000000 | ((offs) & 0xFFFF))
#define MIPS_MAKE_J(addr)   (0x08000000 | ((addr)>>2))
#define MIPS_MAKE_JAL(addr) (0x0C000000 | ((addr)>>2))
#define MIPS_MAKE_JR_RA()   (0x03e00008)
#define MIPS_MAKE_NOP()     (0)
#define MIPS_MAKE_BNEZ(pc, addr, rs) (0x14000000 | (rs << 21) | (u32)(((int)(addr - (pc + 4)) >> 2) & 0xFFFF))
#define MIPS_MAKE_ADDIU(dreg, sreg, immval) ((9 << 26) | ((dreg) << 16) | ((sreg) << 21) | (immval))
#define MIPS_MAKE_LUI(reg, immval) (0x3c000000 | ((reg) << 16) | (immval))
#define MIPS_MAKE_ORI(rt, rs, immval) (0x34000000 | ((rs) << 21) | ((rt) << 16) | (immval))
#define MIPS_MAKE_LW(rt, rs, immval) (0x8c000000 | ((rs) << 21) | ((rt) << 16) | (immval))
#define MIPS_MAKE_SW(rt, rs, immval) (0xac000000 | ((rs) << 21) | ((rt) << 16) | (immval))
#define MIPS_MAKE_BREAK(n) (((n) << 6) | 13)

#ifdef __cplusplus
class MIPSState;
extern "C" {
#else
/* The start of the class in MIPS.h, which checks it. */
typedef struct MIPSState {
	u32 r[32];
	float f[32];
	float v[128];
	u32 t[16];
	u32 vfpuCtrl[16];
	float vt[16];
	u32 padLoHi;
	u32 pc;
	u32 lo;
	u32 hi;
	u32 fcr31;
	u32 fpcond;
	u32 other;
	u32 nextPC;
	int downcount;
	bool inDelaySlot;
	int llBit;
} MIPSState;
#endif

extern MIPSState *currentMIPS;

/* The code in a range has changed: the jit forgets it before execution begins again. */
void mips_invalidate_icache(u32 address, u32 length);
/* The same right away, for when none of it is running. */
void mips_invalidate_icache_now(u32 address, u32 length);

/* The instruction of the guest's at an address, and not what the jit has there. With original, not
 * what a function was replaced with either. The address has to be good. */
u32 mips_instruction_at(u32 address, bool original);

/* The functions in memory that are known, to replace some by ours. */
void mips_functions_reset(void);
/* Finds those in code. to isn't part of it. */
void mips_functions_scan(u32 from, u32 to);
/* The same range is something else now. */
void mips_functions_forget(u32 from, u32 to);
/* Replaces all there are, if the player has that on. */
void mips_functions_replace(void);
void Replacement_Init(void);
void Replacement_Shutdown(void);

u32 mips_pc(void);
void mips_set_pc(u32 pc);
/* A thread's part of the CPU. Without vfpu, the registers of that are left alone. */
struct PSPThreadContext;
void mips_save_context(struct PSPThreadContext *ctx, bool vfpu);
void mips_load_context(const struct PSPThreadContext *ctx, bool vfpu);
/* Where each of the VFPU's registers is. */
extern u8 voffset[128];
/* The CPU is busy for that long. */
void mips_eat_cycles(int cycles);
/* A store conditional after a load linked fails now. */
void mips_clear_ll(void);
/* Runs the CPU until that tick, or until the core state changes. */
void mips_run_until(u64 ticks);

#ifdef __cplusplus
}
#endif
