/* The guest CPU as system calls see it, for C and C++ alike. */

#pragma once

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

#ifdef __cplusplus
class MIPSState;
extern "C" {
#else
/* The start of the class in MIPS.h. */
typedef struct MIPSState {
	u32 r[32];
	float f[32];
} MIPSState;
#endif

extern MIPSState *currentMIPS;

/* The code in a range has changed: the jit forgets it before execution begins again. */
void mips_invalidate_icache(u32 address, u32 length);

u32 mips_pc(void);
void mips_set_pc(u32 pc);
/* The CPU is busy for that long. */
void mips_eat_cycles(int cycles);
/* A store conditional after a load linked fails now. */
void mips_clear_ll(void);
/* Runs the CPU until that tick, or until the core state changes. */
void mips_run_until(u64 ticks);

#ifdef __cplusplus
}
#endif
