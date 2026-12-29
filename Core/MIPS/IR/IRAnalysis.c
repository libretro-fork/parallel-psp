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

#include <retro_posix_source.h>

#include <retro_miscellaneous.h>

#include "Core/MIPS/IR/IRAnalysis.h"

/* How many FPRs an operand of this type has, 0 if it isn't one */
static INLINE int fprs_of(char type)
{
	switch (type)
	{
	case 'F': return 1;
	case 'V': return 4;
	case '2': return 2;
	default: return 0;
	}
}

static INLINE bool has_fpr(char type, int first, int reg)
{
	return reg >= first && reg < first + fprs_of(type);
}

static bool reads(const IRInst *inst, const IRMeta *meta, int reg, char type, bool *directly)
{
	const bool found = (meta->types[1] == type && inst->src1 == reg) ||
		(meta->types[2] == type && inst->src2 == reg) ||
		((meta->flags & (IRFLAG_SRC3 | IRFLAG_SRC3DST)) != 0 && meta->types[0] == type && inst->dest == reg);

	if (directly)
		*directly = found;
	return found || (meta->flags & (IRFLAG_EXIT | IRFLAG_BARRIER)) != 0;
}

bool ir_reads_gpr(const IRInst *inst, int reg, bool *directly)
{
	return reads(inst, &ir_meta[inst->op], reg, 'G', directly);
}

bool ir_reads_fpr(const IRInst *inst, int reg, bool *directly)
{
	const IRMeta *meta = &ir_meta[inst->op];

	if (reads(inst, meta, reg, 'F', directly))
		return true;

	/* Vectors aren't read directly here. */
	return has_fpr(meta->types[1], inst->src1, reg) || has_fpr(meta->types[2], inst->src2, reg) ||
		((meta->flags & (IRFLAG_SRC3 | IRFLAG_SRC3DST)) != 0 && has_fpr(meta->types[0], inst->dest, reg));
}

int ir_dest_gpr(const IRInst *inst)
{
	const IRMeta *meta = &ir_meta[inst->op];

	return (meta->flags & IRFLAG_SRC3) == 0 && meta->types[0] == 'G' ? inst->dest : -1;
}

bool ir_writes_fpr(const IRInst *inst, int reg)
{
	const IRMeta *meta = &ir_meta[inst->op];

	return (meta->flags & IRFLAG_SRC3) == 0 && has_fpr(meta->types[0], inst->dest, reg);
}

int ir_dest_fprs(const IRInst *inst, IRReg regs[4])
{
	const IRMeta *meta = &ir_meta[inst->op];
	const int count = (meta->flags & IRFLAG_SRC3) == 0 ? fprs_of(meta->types[0]) : 0;
	int i;

	for (i = 0; i < count; i++)
		regs[i] = (IRReg)(inst->dest + i);
	return count;
}

int ir_read_gprs(const IRInst *inst, IRReg regs[4])
{
	const IRMeta *meta = &ir_meta[inst->op];
	int c = 0;

	/* Exits read every reg that lives on, and barriers may read anything. */
	if ((meta->flags & (IRFLAG_EXIT | IRFLAG_BARRIER)) != 0)
		return -1;
	if (meta->types[1] == 'G')
		regs[c++] = inst->src1;
	if (meta->types[2] == 'G')
		regs[c++] = inst->src2;
	if ((meta->flags & (IRFLAG_SRC3 | IRFLAG_SRC3DST)) != 0 && meta->types[0] == 'G')
		regs[c++] = inst->dest;
	return c;
}

int ir_read_fprs(const IRInst *inst, IRReg regs[16])
{
	const IRMeta *meta = &ir_meta[inst->op];
	int c = 0, i;

	if ((meta->flags & (IRFLAG_EXIT | IRFLAG_BARRIER)) != 0)
		return -1;
	for (i = 0; i < fprs_of(meta->types[1]); i++)
		regs[c++] = (IRReg)(inst->src1 + i);
	for (i = 0; i < fprs_of(meta->types[2]); i++)
		regs[c++] = (IRReg)(inst->src2 + i);
	if ((meta->flags & (IRFLAG_SRC3 | IRFLAG_SRC3DST)) != 0)
	{
		for (i = 0; i < fprs_of(meta->types[0]); i++)
			regs[c++] = (IRReg)(inst->dest + i);
	}
	return c;
}

IRUsage ir_next_gpr_usage(int gpr, const IRSituation *info)
{
	const IRInst *inst = info->instructions + info->currentIndex;
	const int count = MIN(info->numInstructions - info->currentIndex, info->lookaheadCount);
	int i;

	/* Exclude any "special" regs from this logic for now. */
	if (gpr >= 32)
		return IR_USAGE_UNKNOWN;

	for (i = 0; i < count; i++, inst++)
	{
		if (ir_reads_gpr(inst, gpr, NULL))
			return IR_USAGE_READ;
		/* We say WRITE when the current instruction writes.  It's not useful for spilling. */
		if (ir_dest_gpr(inst) == gpr)
			return i == 0 ? IR_USAGE_WRITE : IR_USAGE_CLOBBERED;
	}

	return IR_USAGE_UNUSED;
}

IRUsage ir_next_fpr_usage(int fpr, const IRSituation *info)
{
	const IRInst *inst = info->instructions + info->currentIndex;
	const int count = MIN(info->numInstructions - info->currentIndex, info->lookaheadCount);
	int i;

	/* Let's only pay attention to standard FP regs and temps.
	 * See MIPS.h for these offsets. */
	if (fpr < 0 || (fpr >= 160 && fpr < 192) || fpr >= 208)
		return IR_USAGE_UNKNOWN;

	for (i = 0; i < count; i++, inst++)
	{
		if (ir_reads_fpr(inst, fpr, NULL))
		{
			/* Special case a broadcast that clobbers it. */
			if (inst->op == IROP_Vec4Shuffle && inst->src2 == 0 && inst->dest == inst->src1)
				return inst->src1 == fpr ? IR_USAGE_READ : IR_USAGE_CLOBBERED;

			/* If this is an exit reading a temp, ignore it. */
			if (fpr < IRVTEMP_PFX_S || (ir_meta[inst->op].flags & IRFLAG_EXIT) == 0)
				return IR_USAGE_READ;
		}
		/* We say WRITE when the current instruction writes.  It's not useful for spilling. */
		if (ir_writes_fpr(inst, fpr))
			return i == 0 ? IR_USAGE_WRITE : IR_USAGE_CLOBBERED;
	}

	/* This means we only had exits and hit the end. */
	if (fpr >= IRVTEMP_PFX_S && count == info->numInstructions - info->currentIndex)
		return IR_USAGE_CLOBBERED;

	return IR_USAGE_UNUSED;
}
