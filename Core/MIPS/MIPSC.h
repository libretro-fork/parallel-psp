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

#include "ppsspp_config.h"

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

/* fcr0, which can only be read */
#define MIPS_FCR0_VALUE 0x00003351

/* Where the x86 jits put registers that they have no room for */
#define NUM_X86_FPU_TEMPS 16

/* Two of the registers have names for their bits as an integer. */
#ifdef __GNUC__
#define MIPS_ANONYMOUS_UNION __extension__ union
#else
#define MIPS_ANONYMOUS_UNION union
#endif

/* The jits take offsets into this, and know that the registers up to fpcond come one after the
 * other: the IR counts them from r[0]. */
typedef struct MIPSState {
	u32 r[32];
	MIPS_ANONYMOUS_UNION {
		float f[32];
		u32 fi[32];
		s32 fs[32];
	};
	/* In the order of voffset */
	MIPS_ANONYMOUS_UNION {
		float v[128];
		u32 vi[128];
	};
	/* Temporaries of the jits aren't written back, so they have no place here. These are for the
	 * IR interpreter, which needs some that stick around between ops: from index 192 on. */
	u32 t[16];
	/* If these get mysterious values, check the VFPU regcache code. From 208 on */
	u32 vfpuCtrl[16];
	float vt[16];  /* 224 */
	/* ARM64 wants lo and hi to be aligned to 64 bits. */
	u32 padLoHi;   /* 240 */
	u32 pc;
	u32 lo;
	u32 hi;
	u32 fcr31;     /* the FPU's control register */
	u32 fpcond;    /* its condition flag */
	/* In states with the rest of a thread's */
	u32 pad;
	u32 nextPC;
	/* Cycles until the next event. It is here for the jits to reach. */
	int downcount;
	bool inDelaySlot;
	int llBit;     /* ll/sc */
	u32 temp;      /* for the jits, when they need more registers than they have */
	u32 mxcsrTemp;
	u64 saved_flags;
	/* Can be used to count basic blocks before crashes, etc. */
	u32 debugCount;
	/* For JitBranchLog */
	u32 intBranchExit;
	u32 jitBranchExit;
	u32 savedPC;
#ifdef _MSC_VER
	__declspec(align(16)) u32 vcmpResult[4];
#else
	u32 vcmpResult[4] __attribute__((aligned(16)));
#endif
	float sincostemp[2];
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)
	float tempValues[NUM_X86_FPU_TEMPS];
#endif
} MIPSState;

#ifdef __cplusplus
extern "C" {
#endif

extern MIPSState mipsr4k;
/* The one that is being compiled or run */
extern MIPSState *currentMIPS;

/* The code in a range has changed: the jit forgets it before execution begins again. */
void mips_invalidate_icache(u32 address, u32 length);
/* The same right away, for when none of it is running. */
void mips_invalidate_icache_now(u32 address, u32 length);

/* The instruction of the guest's at an address, and not what the jit has there. With original, not
 * what a function was replaced with either. 0 where there is no memory. */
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
/* Where each of the VFPU's registers is. Games use columns a whole lot more than rows, so those are
 * in one piece in memory, and a 4x4 matrix as well. */
extern const u8 voffset[128];
/* The other way around */
extern const u8 fromvoffset[128];
/* The CPU is busy for that long. */
void mips_eat_cycles(int cycles);
/* A store conditional after a load linked fails now. */
void mips_clear_ll(void);
/* Runs the CPU until that tick, or until the core state changes. */
void mips_run_until(u64 ticks);

/* Everything as at power on, emulated by the one of CPU_CORE_* */
void mips_reset(int core);
void mips_shutdown(void);
/* Another one from here on, and all the same otherwise */
void mips_set_core(int core);
struct PointerWrap;
void mips_do_state(struct PointerWrap *p);
/* A load keeps the jit's blocks between these two: it checks them against the loaded memory itself
 * once the whole state is in. */
void mips_keep_jit_on_load(bool keep);
bool mips_has_default_prefix(const MIPSState *mips);

/* The guest's rounding mode and flush-to-zero flag (fcr31 bits 0-1 and 24) are emulated by putting
 * the *host* FPU into the matching mode, since we do the arithmetic with plain host float ops.
 * That mode must not be left on while running anything that isn't emulating a guest instruction -
 * HLE syscalls, replacement functions, the GPU - so an emulation loop applies it on entry and
 * restores it before calling out, the way the JITs do (see Jit::ApplyRoundingMode).
 * Apply is cheap when the guest is in the default mode (by far the common case): it does nothing. */
void mips_rounding_apply(const MIPSState *mips);
void mips_rounding_restore(void);

#ifdef __cplusplus
}
#endif
