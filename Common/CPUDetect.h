/* Copyright (C) 2003 Dolphin Project.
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
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */

/* What the CPU can do: the recompilers and emitters pick their instructions by it. */

#pragma once

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct CPUInfo
{
	/* x86 */
	bool bSSE3;
	bool bSSSE3;
	bool bSSE4_1;
	bool bAVX;
	bool bAVX2;
	bool bLZCNT;
	bool bBMI1;
	bool bBMI2;
	bool bBMI2_fast;  /* PEXT and PDEP aren't microcode */

	/* ARM, 32-bit */
	bool bHalf;
	bool bVFPv4;
	bool bIDIVa;

	/* RISC-V */
	bool RiscV_M;
	bool RiscV_A;
	bool RiscV_F;
	bool RiscV_D;
	bool RiscV_C;
	bool RiscV_V;
	bool RiscV_Zicsr;
	bool RiscV_Zba;
	bool RiscV_Zbb;
	bool RiscV_Zbc;
	bool RiscV_Zbs;
	bool RiscV_Zcb;
	bool RiscV_Zfa;
	bool RiscV_Zfh;
	bool RiscV_Zfhmin;
	bool RiscV_Zicond;
	bool RiscV_Zvbb;
	bool RiscV_Zvkb;

	/* LoongArch */
	bool LOONGARCH_CPUCFG;
	bool LOONGARCH_LAM;
	bool LOONGARCH_UAL;
	bool LOONGARCH_FPU;
	bool LOONGARCH_LSX;
	bool LOONGARCH_LASX;
	bool LOONGARCH_CRC32;
	bool LOONGARCH_COMPLEX;
	bool LOONGARCH_CRYPTO;
	bool LOONGARCH_LVZ;
	bool LOONGARCH_LBT_X86;
	bool LOONGARCH_LBT_ARM;
	bool LOONGARCH_LBT_MIPS;
	bool LOONGARCH_PTW;
} CPUInfo;

extern CPUInfo cpu_info;

/* Fills in cpu_info. Before anything that emits code. */
void cpu_info_detect(void);

#ifdef __cplusplus
}
#endif
