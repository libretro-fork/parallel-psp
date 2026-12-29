/* Copyright (c) 2016- PPSSPP Project.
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

#pragma once

#include "Core/MIPS/IR/IRInst.h"

typedef struct IRSituation
{
	int lookaheadCount;
	int currentIndex;
	const IRInst *instructions;
	int numInstructions;
} IRSituation;

typedef enum IRUsage
{
	IR_USAGE_UNKNOWN,
	IR_USAGE_UNUSED,
	IR_USAGE_READ,
	IR_USAGE_WRITE,
	IR_USAGE_CLOBBERED
} IRUsage;

#ifdef __cplusplus
extern "C" {
#endif

/* Also true of an exit or a barrier, which may read anything: then directly is false. It may be NULL. */
bool ir_reads_fpr(const IRInst *inst, int reg, bool *directly);
bool ir_reads_gpr(const IRInst *inst, int reg, bool *directly);
bool ir_writes_fpr(const IRInst *inst, int reg);
/* The GPR it writes, -1 if none */
int ir_dest_gpr(const IRInst *inst);
/* These return how many. */
int ir_dest_fprs(const IRInst *inst, IRReg regs[4]);
/* -1 if it may read any. */
int ir_read_gprs(const IRInst *inst, IRReg regs[4]);
int ir_read_fprs(const IRInst *inst, IRReg regs[16]);

IRUsage ir_next_gpr_usage(int gpr, const IRSituation *info);
IRUsage ir_next_fpr_usage(int fpr, const IRSituation *info);

#ifdef __cplusplus
}
#endif
