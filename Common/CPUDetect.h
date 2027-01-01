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
	bool RiscV_C;
	bool RiscV_V;
	bool RiscV_Zba;
	bool RiscV_Zbb;
	bool RiscV_Zbs;
	bool RiscV_Zfa;

	/* LoongArch */
	bool LOONGARCH_LSX;
} CPUInfo;

extern CPUInfo cpu_info;

/* Fills in cpu_info. Before anything that emits code. */
void cpu_info_detect(void);

#ifdef __cplusplus
}
#endif
