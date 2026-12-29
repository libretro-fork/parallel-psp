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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/BitScan.h"
#include "Core/MIPS/IR/IRAnalysis.h"
#include "Core/MIPS/IR/IRPassSimplify.h"
#include "Core/MIPS/MIPSVFPUUtils.h"

/* What a pass keeps about the instructions: kept for the next block. */
static void *scratch;
static size_t scratch_size;

static void *get_scratch(size_t size)
{
	if (size > scratch_size)
	{
		free(scratch);
		size += size / 2;
		scratch = malloc(size);
		scratch_size = scratch ? size : 0;
	}
	return scratch;
}

static u32 evaluate(u32 a, u32 b, int op)
{
	switch (op)
	{
	case IROP_Add: case IROP_AddConst: return a + b;
	case IROP_Sub: case IROP_SubConst: return a - b;
	case IROP_And: case IROP_AndConst: return a & b;
	case IROP_Or: case IROP_OrConst: return a | b;
	case IROP_Xor: case IROP_XorConst: return a ^ b;
	/* MIPS (and the interpreter) only look at the low 5 bits of a variable shift amount. */
	case IROP_Shr: case IROP_ShrImm: return a >> (b & 31);
	case IROP_Sar: case IROP_SarImm: return (u32)((s32)a >> (b & 31));
	case IROP_Ror: case IROP_RorImm: return rotate_right32(a, b);
	case IROP_Shl: case IROP_ShlImm: return a << (b & 31);
	case IROP_Slt: case IROP_SltConst: return (s32)a < (s32)b;
	case IROP_SltU: case IROP_SltUConst: return a < b;
	default: return (u32)-1;
	}
}

static u32 evaluate_unary(u32 a, int op)
{
	switch (op)
	{
	case IROP_Not: return ~a;
	case IROP_Neg: return 0 - a;
	case IROP_BSwap16: return ((a & 0xFF00FF00) >> 8) | ((a & 0x00FF00FF) << 8);
	case IROP_BSwap32: return swap_bytes32(a);
	case IROP_Ext8to32: return (u32)(s8)a;
	case IROP_Ext16to32: return (u32)(s16)a;
	case IROP_ReverseBits: return reverse_bits32(a);
	case IROP_Clz: return clz32(a);
	default: return (u32)-1;
	}
}

static int with_const(int op)
{
	switch (op)
	{
	case IROP_Add: return IROP_AddConst;
	case IROP_Sub: return IROP_SubConst;
	case IROP_And: return IROP_AndConst;
	case IROP_Or: return IROP_OrConst;
	case IROP_Xor: return IROP_XorConst;
	case IROP_Slt: return IROP_SltConst;
	case IROP_SltU: return IROP_SltUConst;
	default: return IROP_Bad;
	}
}

static int shift_with_imm(int op)
{
	switch (op)
	{
	case IROP_Shl: return IROP_ShlImm;
	case IROP_Shr: return IROP_ShrImm;
	case IROP_Ror: return IROP_RorImm;
	case IROP_Sar: return IROP_SarImm;
	default: return IROP_Bad;
	}
}

static INLINE void swap_regs(IRReg *a, IRReg *b)
{
	const IRReg t = *a;

	*a = *b;
	*b = t;
}

void ir_optimize_fp_moves(ir_code_t *code)
{
	IRInst prev;
	int i, count = 0;

	memset(&prev, 0, sizeof(prev));
	prev.op = IROP_Nop;
	for (i = 0; i < code->count; i++)
	{
		IRInst inst = code->inst[i];

		/* FMovToGPR a0, f12
		 * FMovFromGPR f14, a0
		 * to
		 * FMovToGPR a0, f12
		 * FMov f14, f12 */
		if (inst.op == IROP_FMovFromGPR && prev.op == IROP_FMovToGPR && prev.dest == inst.src1)
		{
			inst.op = IROP_FMov;
			inst.src1 = prev.src1;
		}
		prev = inst;
		/* Skip it entirely if it's just a copy to and back. */
		if (inst.op != IROP_FMov || inst.dest != inst.src1)
			code->inst[count++] = inst;
	}
	code->count = count;
}

/* The two halves of an access that isn't aligned, one after the other, as one access. True if they are that. */
static bool combine_halves(const IRInst *inst, const IRInst *end, ir_code_t *out, const IROptions *opts,
	int match_op, int match_off, int replace_op, int replace_off)
{
	const IRInst *next = inst + 1;
	const int dest = inst->dest;

	if (next == end || next->op != match_op || next->dest != inst->dest || next->src1 != inst->src1)
		return false;
	/* A load into its own base changes the address the second half reads from. */
	if (replace_op == IROP_Load32 && inst->dest == inst->src1)
		return false;
	if (inst->constant + match_off != next->constant)
		return false;

	if (opts->unalignedLoadStore)
	{
		ir_write(out, replace_op, dest, inst->src1, 0, inst->constant + replace_off);
		return true;
	}
	if (replace_op != IROP_Load32)
		return false;

	/* We can still combine to a simpler set of two loads.
	 * We start by isolating the address and shift amount. */

	/* IRTEMP_LR_ADDR = rs + imm */
	ir_write(out, IROP_AddConst, IRTEMP_LR_ADDR, inst->src1, 0, inst->constant + replace_off);
	/* IRTEMP_LR_SHIFT = (addr & 3) * 8 */
	ir_write(out, IROP_AndConst, IRTEMP_LR_SHIFT, IRTEMP_LR_ADDR, 0, 3);
	ir_write(out, IROP_ShlImm, IRTEMP_LR_SHIFT, IRTEMP_LR_SHIFT, 3, 0);
	/* IRTEMP_LR_ADDR = addr & 0xfffffffc */
	ir_write(out, IROP_AndConst, IRTEMP_LR_ADDR, IRTEMP_LR_ADDR, 0, 0xFFFFFFFC);
	/* IRTEMP_LR_VALUE = low_word, dest = high_word */
	ir_write(out, IROP_Load32, dest, IRTEMP_LR_ADDR, 0, 0);
	ir_write(out, IROP_Load32, IRTEMP_LR_VALUE, IRTEMP_LR_ADDR, 0, 4);

	/* Now we just need to adjust and combine dest and IRTEMP_LR_VALUE.
	 * dest >>= shift (putting its bits in the right spot.) */
	ir_write(out, IROP_Shr, dest, dest, IRTEMP_LR_SHIFT, 0);
	/* We can't shift by 32, so we compromise by shifting twice. */
	ir_write(out, IROP_ShlImm, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, 8, 0);
	/* IRTEMP_LR_SHIFT = 24 - shift */
	ir_write(out, IROP_Neg, IRTEMP_LR_SHIFT, IRTEMP_LR_SHIFT, 0, 0);
	ir_write(out, IROP_AddConst, IRTEMP_LR_SHIFT, IRTEMP_LR_SHIFT, 0, 24);
	/* IRTEMP_LR_VALUE <<= (24 - shift) */
	ir_write(out, IROP_Shl, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_SHIFT, 0);

	/* At this point the values are aligned, and we just merge. */
	ir_write(out, IROP_Or, dest, dest, IRTEMP_LR_VALUE, 0);
	return true;
}

/* The word a half is of, and how far it is shifted */
static void write_half_prolog(ir_code_t *out, const IRInst *inst)
{
	/* IRTEMP_LR_ADDR = rs + imm */
	ir_write(out, IROP_AddConst, IRTEMP_LR_ADDR, inst->src1, 0, inst->constant);
	/* IRTEMP_LR_SHIFT = (addr & 3) * 8 */
	ir_write(out, IROP_AndConst, IRTEMP_LR_SHIFT, IRTEMP_LR_ADDR, 0, 3);
	ir_write(out, IROP_ShlImm, IRTEMP_LR_SHIFT, IRTEMP_LR_SHIFT, 3, 0);
	/* IRTEMP_LR_ADDR = addr & 0xfffffffc (for stores, later) */
	ir_write(out, IROP_AndConst, IRTEMP_LR_ADDR, IRTEMP_LR_ADDR, 0, 0xFFFFFFFC);
	/* IRTEMP_LR_VALUE = RAM(IRTEMP_LR_ADDR) */
	ir_write(out, IROP_Load32, IRTEMP_LR_VALUE, IRTEMP_LR_ADDR, 0, 0);
}

/* IRTEMP_LR_SHIFT = 24 - shift, or back */
static void write_reverse_shift(ir_code_t *out)
{
	ir_write(out, IROP_Neg, IRTEMP_LR_SHIFT, IRTEMP_LR_SHIFT, 0, 0);
	ir_write(out, IROP_AddConst, IRTEMP_LR_SHIFT, IRTEMP_LR_SHIFT, 0, 24);
}

/* Whether the next one is such a half too, with the same base and alignment. */
static INLINE bool another_half(const IRInst *next, const IRInst *end, const IRInst *inst)
{
	return next != end && next->op == inst->op && next->src1 == inst->src1 && (next->constant & 3) == (inst->constant & 3);
}

void ir_remove_load_store_left_right(const ir_code_t *in, ir_code_t *out, const IROptions *opts)
{
	const IRInst *inst = in->inst;
	const IRInst *end = in->inst + in->count;
	/* The interpreter can handle these instructions directly, so don't break "half" instructions up for it.
	 * Of course, we still want to combine if possible. */
	const bool keep_halves = opts->optimizeForInterpreter;

	out->count = 0;
	/* TODO: Reorder or look ahead to combine? */
	for (; inst < end; inst++)
	{
		const IRInst *next = inst + 1;
		bool src1_dirty, reversed;

		switch (inst->op)
		{
		case IROP_Load32Left:
			if (combine_halves(inst, end, out, opts, IROP_Load32Right, -3, IROP_Load32, -3))
			{
				inst++;
				continue;
			}
			if (keep_halves)
				break;

			write_half_prolog(out, inst);
			/* dest &= (0x00ffffff >> shift)
			 * Alternatively, could shift to a wall and back (but would require two shifts each way.) */
			ir_write(out, IROP_SetConst, IRTEMP_LR_MASK, 0, 0, 0x00ffffff);
			ir_write(out, IROP_Shr, IRTEMP_LR_MASK, IRTEMP_LR_MASK, IRTEMP_LR_SHIFT, 0);
			ir_write(out, IROP_And, inst->dest, inst->dest, IRTEMP_LR_MASK, 0);
			write_reverse_shift(out);
			/* IRTEMP_LR_VALUE <<= (24 - shift) */
			ir_write(out, IROP_Shl, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_SHIFT, 0);
			/* dest |= IRTEMP_LR_VALUE */
			ir_write(out, IROP_Or, inst->dest, inst->dest, IRTEMP_LR_VALUE, 0);

			src1_dirty = inst->dest == inst->src1;
			for (; !src1_dirty && another_half(next, end, inst); next++)
			{
				/* IRTEMP_LR_VALUE = RAM(IRTEMP_LR_ADDR + offsetDelta) */
				ir_write(out, IROP_Load32, IRTEMP_LR_VALUE, IRTEMP_LR_ADDR, 0, next->constant - inst->constant);

				/* dest &= IRTEMP_LR_MASK */
				ir_write(out, IROP_And, next->dest, next->dest, IRTEMP_LR_MASK, 0);
				/* IRTEMP_LR_VALUE <<= (24 - shift) */
				ir_write(out, IROP_Shl, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_SHIFT, 0);
				/* dest |= IRTEMP_LR_VALUE */
				ir_write(out, IROP_Or, next->dest, next->dest, IRTEMP_LR_VALUE, 0);

				src1_dirty = next->dest == inst->src1;
			}
			inst = next - 1;
			continue;

		case IROP_Load32Right:
			if (combine_halves(inst, end, out, opts, IROP_Load32Left, 3, IROP_Load32, 0))
			{
				inst++;
				continue;
			}
			if (keep_halves)
				break;

			write_half_prolog(out, inst);
			/* IRTEMP_LR_VALUE >>= shift */
			ir_write(out, IROP_Shr, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_SHIFT, 0);
			write_reverse_shift(out);
			/* dest &= (0xffffff00 << (24 - shift))
			 * Alternatively, could shift to a wall and back (but would require two shifts each way.) */
			ir_write(out, IROP_SetConst, IRTEMP_LR_MASK, 0, 0, 0xffffff00);
			ir_write(out, IROP_Shl, IRTEMP_LR_MASK, IRTEMP_LR_MASK, IRTEMP_LR_SHIFT, 0);
			ir_write(out, IROP_And, inst->dest, inst->dest, IRTEMP_LR_MASK, 0);
			/* dest |= IRTEMP_LR_VALUE */
			ir_write(out, IROP_Or, inst->dest, inst->dest, IRTEMP_LR_VALUE, 0);

			/* Building display lists sometimes involves a bunch of lwr in a row.
			 * We can generate more optimal code by combining. */
			reversed = true;
			src1_dirty = inst->dest == inst->src1;
			for (; !src1_dirty && another_half(next, end, inst); next++)
			{
				/* IRTEMP_LR_VALUE = RAM(IRTEMP_LR_ADDR + offsetDelta) */
				ir_write(out, IROP_Load32, IRTEMP_LR_VALUE, IRTEMP_LR_ADDR, 0, next->constant - inst->constant);

				if (reversed)
					write_reverse_shift(out);
				reversed = false;
				/* IRTEMP_LR_VALUE >>= IRTEMP_LR_SHIFT */
				ir_write(out, IROP_Shr, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_SHIFT, 0);
				/* dest &= IRTEMP_LR_MASK */
				ir_write(out, IROP_And, next->dest, next->dest, IRTEMP_LR_MASK, 0);
				/* dest |= IRTEMP_LR_VALUE */
				ir_write(out, IROP_Or, next->dest, next->dest, IRTEMP_LR_VALUE, 0);

				src1_dirty = next->dest == inst->src1;
			}
			inst = next - 1;
			continue;

		case IROP_Store32Left:
			if (combine_halves(inst, end, out, opts, IROP_Store32Right, -3, IROP_Store32, -3))
			{
				inst++;
				continue;
			}
			if (keep_halves)
				break;

			write_half_prolog(out, inst);
			/* IRTEMP_LR_VALUE &= 0xffffff00 << shift */
			ir_write(out, IROP_SetConst, IRTEMP_LR_MASK, 0, 0, 0xffffff00);
			ir_write(out, IROP_Shl, IRTEMP_LR_MASK, IRTEMP_LR_MASK, IRTEMP_LR_SHIFT, 0);
			ir_write(out, IROP_And, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_MASK, 0);
			write_reverse_shift(out);
			/* IRTEMP_LR_VALUE |= rt >> (24 - shift) */
			ir_write(out, IROP_Shr, IRTEMP_LR_MASK, inst->dest, IRTEMP_LR_SHIFT, 0);
			ir_write(out, IROP_Or, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_MASK, 0);
			ir_write(out, IROP_Store32, IRTEMP_LR_VALUE, IRTEMP_LR_ADDR, 0, 0);
			continue;

		case IROP_Store32Right:
			if (combine_halves(inst, end, out, opts, IROP_Store32Left, 3, IROP_Store32, 0))
			{
				inst++;
				continue;
			}
			if (keep_halves)
				break;

			write_half_prolog(out, inst);
			/* IRTEMP_LR_VALUE &= 0x00ffffff << (24 - shift) */
			ir_write(out, IROP_SetConst, IRTEMP_LR_MASK, 0, 0, 0x00ffffff);
			write_reverse_shift(out);
			ir_write(out, IROP_Shr, IRTEMP_LR_MASK, IRTEMP_LR_MASK, IRTEMP_LR_SHIFT, 0);
			ir_write(out, IROP_And, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_MASK, 0);
			write_reverse_shift(out);
			/* IRTEMP_LR_VALUE |= rt << shift */
			ir_write(out, IROP_Shl, IRTEMP_LR_MASK, inst->dest, IRTEMP_LR_SHIFT, 0);
			ir_write(out, IROP_Or, IRTEMP_LR_VALUE, IRTEMP_LR_VALUE, IRTEMP_LR_MASK, 0);
			ir_write(out, IROP_Store32, IRTEMP_LR_VALUE, IRTEMP_LR_ADDR, 0, 0);
			continue;

		default:
			break;
		}
		ir_write_inst(out, *inst);
	}
}

/* What registers are known to be. A value is only written to its register once something reads that. */
typedef struct known_regs
{
	ir_code_t *out;
	u32 value[256];
	bool known[256];
	/* Whether the known value has been written to the reg. */
	bool written[256];
} known_regs_t;

static INLINE void reg_set(known_regs_t *regs, IRReg reg, u32 value)
{
	/* Setting the value it already holds doesn't need writing again. */
	if (!regs->known[reg] || regs->value[reg] != value)
		regs->written[reg] = false;
	regs->known[reg] = true;
	regs->value[reg] = value;
}

/* The register is read: what is known is written to it, and stays known. */
static INLINE void reg_read(known_regs_t *regs, IRReg reg)
{
	if (regs->known[reg] && !regs->written[reg])
	{
		ir_write(regs->out, IROP_SetConst, reg, 0, 0, regs->value[reg]);
		regs->written[reg] = true;
	}
}

/* The register is written. To be called after what is read has been. */
static INLINE void reg_write(known_regs_t *regs, IRReg reg)
{
	if (reg != 0)
		regs->known[reg] = false;
}

static INLINE void reg_write_read(known_regs_t *regs, IRReg dest, IRReg src)
{
	reg_read(regs, src);
	reg_write(regs, dest);
}

static INLINE void reg_write_read2(known_regs_t *regs, IRReg dest, IRReg src1, IRReg src2)
{
	reg_read(regs, src1);
	reg_read(regs, src2);
	reg_write(regs, dest);
}

/* Writes all that isn't yet. With keep the values stay known (for a conditional exit), otherwise they're forgotten
 * (anything may change them after a barrier). */
static void regs_flush(known_regs_t *regs, bool keep)
{
	int i = 1;

	while (i < 256)
	{
		const bool *next;

		if (regs->known[i])
		{
			reg_read(regs, (IRReg)i);
			regs->known[i] = keep;
		}

		/* Most of the time, lots are not.  This speeds it up a lot. */
		next = i < 255 ? (const bool *)memchr(&regs->known[i + 1], 1, 255 - i) : NULL;
		if (!next)
			break;
		i = (int)(next - regs->known);
	}
}

/* Whether that exit is taken: 1 or 0, -1 if it isn't known */
static int exit_taken(const known_regs_t *regs, const IRInst *inst)
{
	const s32 value = (s32)regs->value[inst->src1];

	if (!regs->known[inst->src1])
		return -1;
	switch (inst->op)
	{
	case IROP_ExitToConstIfEq: return regs->known[inst->src2] ? value == (s32)regs->value[inst->src2] : -1;
	case IROP_ExitToConstIfNeq: return regs->known[inst->src2] ? value != (s32)regs->value[inst->src2] : -1;
	case IROP_ExitToConstIfGtZ: return value > 0;
	case IROP_ExitToConstIfGeZ: return value >= 0;
	case IROP_ExitToConstIfLtZ: return value < 0;
	case IROP_ExitToConstIfLeZ: return value <= 0;
	default: return -1;
	}
}

void ir_propagate_constants(const ir_code_t *in, ir_code_t *out)
{
	known_regs_t regs;
	int i;

	out->count = 0;
	regs.out = out;
	memset(regs.known, 0, sizeof(regs.known));
	memset(regs.written, 0, sizeof(regs.written));
	regs.known[0] = true;
	regs.written[0] = true;
	regs.value[0] = 0;

	for (i = 0; i < in->count; i++)
	{
		IRInst inst = in->inst[i];
		bool symmetric = true;
		u32 value;
		int taken;

		/* Those that go on after the switch are written as they are. */
		switch (inst.op)
		{
		case IROP_SetConst:
			reg_set(&regs, inst.dest, inst.constant);
			continue;

		case IROP_Sub:
			if (regs.known[inst.src1] && regs.value[inst.src1] == 0 && !regs.known[inst.src2])
			{
				/* Morph into a Neg. */
				reg_write_read(&regs, inst.dest, inst.src2);
				ir_write(out, IROP_Neg, inst.dest, inst.src2, 0, 0);
				continue;
			}
			if (inst.src1 == inst.src2)
			{
				/* Seen sometimes, yet another way of producing zero. */
				reg_set(&regs, inst.dest, 0);
				continue;
			}
			/* fallthrough */
		case IROP_Slt:
		case IROP_SltU:
			symmetric = false;
			/* fallthrough */
		case IROP_Add:
		case IROP_And:
		case IROP_Or:
		case IROP_Xor:
			/* Regularize, for the add/or check below. */
			if (symmetric && inst.src2 == inst.dest && inst.src1 != inst.src2)
				swap_regs(&inst.src1, &inst.src2);
			if (regs.known[inst.src1] && regs.known[inst.src2])
			{
				reg_set(&regs, inst.dest, evaluate(regs.value[inst.src1], regs.value[inst.src2], inst.op));
				continue;
			}
			if (inst.op == IROP_And && ((regs.known[inst.src1] && regs.value[inst.src1] == 0) ||
				(regs.known[inst.src2] && regs.value[inst.src2] == 0)))
			{
				reg_set(&regs, inst.dest, 0);
				continue;
			}
			if (symmetric && regs.known[inst.src1])
				swap_regs(&inst.src1, &inst.src2);
			if (regs.known[inst.src2])
			{
				value = regs.value[inst.src2];
				reg_write_read(&regs, inst.dest, inst.src1);
				if (value == 0 && (inst.op == IROP_Add || inst.op == IROP_Sub || inst.op == IROP_Or || inst.op == IROP_Xor))
				{
					/* Add / Sub / Or / Xor with zero is just a Mov.  Add / Or are most common. */
					if (inst.dest != inst.src1)
						ir_write(out, IROP_Mov, inst.dest, inst.src1, 0, 0);
				}
				else
					ir_write(out, with_const(inst.op), inst.dest, inst.src1, 0, value);
				continue;
			}
			reg_write_read2(&regs, inst.dest, inst.src1, inst.src2);
			break;

		case IROP_Neg:
		case IROP_Not:
		case IROP_BSwap16:
		case IROP_BSwap32:
		case IROP_Ext8to32:
		case IROP_Ext16to32:
		case IROP_ReverseBits:
		case IROP_Clz:
			if (regs.known[inst.src1])
			{
				reg_set(&regs, inst.dest, evaluate_unary(regs.value[inst.src1], inst.op));
				continue;
			}
			reg_write_read(&regs, inst.dest, inst.src1);
			break;

		case IROP_AddConst:
		case IROP_SubConst:
		case IROP_AndConst:
		case IROP_OrConst:
		case IROP_XorConst:
		case IROP_SltConst:
		case IROP_SltUConst:
			/* And 0 is otherwise set to 0.  Happens when optimizing lwl. */
			if (inst.op == IROP_AndConst && inst.constant == 0)
			{
				reg_set(&regs, inst.dest, 0);
				continue;
			}
			if (regs.known[inst.src1])
			{
				reg_set(&regs, inst.dest, evaluate(regs.value[inst.src1], inst.constant, inst.op));
				continue;
			}
			reg_write_read(&regs, inst.dest, inst.src1);
			if (inst.constant == 0 && (inst.op == IROP_AddConst || inst.op == IROP_SubConst || inst.op == IROP_OrConst || inst.op == IROP_XorConst))
			{
				/* Convert an Add/Sub/Or/Xor with a constant zero to a Mov (just like with reg zero.) */
				if (inst.dest != inst.src1)
					ir_write(out, IROP_Mov, inst.dest, inst.src1, 0, 0);
				continue;
			}
			break;

		case IROP_Shl:
		case IROP_Shr:
		case IROP_Ror:
		case IROP_Sar:
			if (regs.known[inst.src1] && regs.known[inst.src2])
			{
				reg_set(&regs, inst.dest, evaluate(regs.value[inst.src1], regs.value[inst.src2], inst.op));
				continue;
			}
			if (regs.known[inst.src2])
			{
				value = regs.value[inst.src2] & 31;
				reg_write_read(&regs, inst.dest, inst.src1);
				if (value != 0)
					ir_write(out, shift_with_imm(inst.op), inst.dest, inst.src1, value, 0);
				else if (inst.dest != inst.src1)
					ir_write(out, IROP_Mov, inst.dest, inst.src1, 0, 0);
				continue;
			}
			reg_write_read2(&regs, inst.dest, inst.src1, inst.src2);
			break;

		case IROP_ShlImm:
		case IROP_ShrImm:
		case IROP_RorImm:
		case IROP_SarImm:
			if (regs.known[inst.src1])
			{
				reg_set(&regs, inst.dest, evaluate(regs.value[inst.src1], inst.src2, inst.op));
				continue;
			}
			reg_write_read(&regs, inst.dest, inst.src1);
			break;

		case IROP_Mov:
			if (inst.dest == inst.src1)
				continue;
			if (regs.known[inst.src1])
			{
				reg_set(&regs, inst.dest, regs.value[inst.src1]);
				continue;
			}
			reg_write(&regs, inst.dest);
			break;

		case IROP_Mult:
		case IROP_MultU:
		case IROP_Madd:
		case IROP_MaddU:
		case IROP_Msub:
		case IROP_MsubU:
		case IROP_Div:
		case IROP_DivU:
			reg_read(&regs, inst.src1);
			reg_read(&regs, inst.src2);
			break;

		case IROP_MovZ:
		case IROP_MovNZ:
			/* The dest is read, then maybe written. */
			reg_read(&regs, inst.dest);
			reg_write_read2(&regs, inst.dest, inst.src1, inst.src2);
			break;

		case IROP_Min:
		case IROP_Max:
			reg_write_read2(&regs, inst.dest, inst.src1, inst.src2);
			break;

		case IROP_FMovFromGPR:
			if (regs.known[inst.src1])
			{
				ir_write(out, IROP_SetConstF, inst.dest, 0, 0, regs.value[inst.src1]);
				continue;
			}
			break;

		case IROP_FMovToGPR:
		case IROP_MfHi:
		case IROP_MfLo:
			reg_write(&regs, inst.dest);
			break;

		case IROP_MtHi:
		case IROP_MtLo:
			reg_read(&regs, inst.src1);
			break;

		case IROP_Store8:
		case IROP_Store16:
		case IROP_Store32:
		case IROP_Store32Left:
		case IROP_Store32Right:
		case IROP_Store32Conditional:
			reg_read(&regs, inst.dest);
			if (regs.known[inst.src1])
			{
				value = regs.value[inst.src1] + inst.constant;
				/* sc also writes its value reg, with the result. */
				if (inst.op == IROP_Store32Conditional)
					reg_write(&regs, inst.dest);
				ir_write(out, inst.op, inst.dest, 0, 0, value);
				continue;
			}
			if (inst.op == IROP_Store32Conditional)
				reg_write(&regs, inst.dest);
			break;

		case IROP_StoreFloat:
		case IROP_StoreVec4:
		case IROP_LoadFloat:
		case IROP_LoadVec4:
		case IROP_ValidateAddress8:
		case IROP_ValidateAddress16:
		case IROP_ValidateAddress32:
		case IROP_ValidateAddress128:
			if (regs.known[inst.src1])
			{
				ir_write(out, inst.op, inst.dest, 0, 0, regs.value[inst.src1] + inst.constant);
				continue;
			}
			break;

		case IROP_Load8:
		case IROP_Load8Ext:
		case IROP_Load16:
		case IROP_Load16Ext:
		case IROP_Load32:
		case IROP_Load32Linked:
			if (regs.known[inst.src1])
			{
				/* Read the address first, as the dest may be the base (lui v0, hi; lw v0, lo(v0)). */
				value = regs.value[inst.src1] + inst.constant;
				reg_write(&regs, inst.dest);
				ir_write(out, inst.op, inst.dest, 0, 0, value);
				continue;
			}
			reg_write(&regs, inst.dest);
			break;

		case IROP_Load32Left:
		case IROP_Load32Right:
			/* These merge into the dest, so it's read, then written. */
			reg_read(&regs, inst.dest);
			if (regs.known[inst.src1])
			{
				value = regs.value[inst.src1] + inst.constant;
				reg_write(&regs, inst.dest);
				ir_write(out, inst.op, inst.dest, 0, 0, value);
				continue;
			}
			reg_write(&regs, inst.dest);
			break;

		case IROP_SetPC:
			if (regs.known[inst.src1])
			{
				ir_write(out, IROP_SetPCConst, 0, 0, 0, regs.value[inst.src1]);
				continue;
			}
			break;

		case IROP_FAdd:
		case IROP_FMul:
			/* Regularize, to help x86 backends (add.s r0, r1, r0 -> add.s r0, r0, r1) */
			if (inst.src2 == inst.dest && inst.src1 != inst.src2)
				swap_regs(&inst.src1, &inst.src2);
			break;

		/* What only has to do with FPRs, or with none, doesn't need any of the values. */
		case IROP_SetConstF:
		case IROP_Downcount:
		case IROP_SetPCConst:
		case IROP_FSub:
		case IROP_FDiv:
		case IROP_FNeg:
		case IROP_FAbs:
		case IROP_FMov:
		case IROP_FRound:
		case IROP_FTrunc:
		case IROP_FCeil:
		case IROP_FFloor:
		case IROP_FCvtSW:
		case IROP_FCvtScaledWS:
		case IROP_FCvtScaledSW:
		case IROP_FSin:
		case IROP_FCos:
		case IROP_FSqrt:
		case IROP_FRSqrt:
		case IROP_FRecip:
		case IROP_FAsin:
		case IROP_FVSqrt:
		case IROP_FExp2:
		case IROP_FLog2:
		case IROP_FHalfToFloat:
		case IROP_FSinCos:
		case IROP_FMin:
		case IROP_FMax:
		case IROP_FSign:
		case IROP_FSat0_1:
		case IROP_FSatMinus1_1:
		case IROP_Vec4Init:
		case IROP_Vec4Mov:
		case IROP_Vec4Add:
		case IROP_Vec4Sub:
		case IROP_Vec4Mul:
		case IROP_Vec4Div:
		case IROP_Vec4Dot:
		case IROP_Vec4Scale:
		case IROP_Vec4Shuffle:
		case IROP_Vec4Blend:
		case IROP_Vec4Neg:
		case IROP_Vec4Abs:
		case IROP_Vec4Pack31To8:
		case IROP_Vec4Pack32To8:
		case IROP_Vec2Pack32To16:
		case IROP_Vec4Unpack8To32:
		case IROP_Vec2Unpack16To32:
		case IROP_Vec2Unpack16To31:
		case IROP_Vec2Pack31To16:
		case IROP_Vec4DuplicateUpperBitsAndShift1:
		case IROP_RestoreRoundingMode:
		case IROP_ApplyRoundingMode:
		case IROP_UpdateRoundingMode:
			break;

		case IROP_SetCtrlVFPU:
		case IROP_SetCtrlVFPUFReg:
			reg_write(&regs, (IRReg)(IRREG_VFPU_CTRL_BASE + inst.dest));
			break;

		case IROP_SetCtrlVFPUReg:
			if (regs.known[inst.src1])
			{
				inst.op = IROP_SetCtrlVFPU;
				inst.constant = regs.value[inst.src1];
				inst.src1 = 0;
			}
			reg_read(&regs, inst.src1);
			reg_write(&regs, (IRReg)(IRREG_VFPU_CTRL_BASE + inst.dest));
			break;

		case IROP_FCvtWS:
			/* TODO: Actually, this should just use the currently set rounding mode.
			 * Move up with FCvtSW when that's implemented. */
			reg_read(&regs, IRREG_FCR31);
			break;

		case IROP_FpCondFromReg:
			reg_write_read(&regs, IRREG_FPCOND, inst.src1);
			break;
		case IROP_FpCondToReg:
			if (regs.known[IRREG_FPCOND])
			{
				reg_set(&regs, inst.dest, regs.value[IRREG_FPCOND]);
				continue;
			}
			reg_write(&regs, inst.dest);
			break;
		case IROP_FpCtrlFromReg:
			reg_write_read(&regs, IRREG_FCR31, inst.src1);
			reg_write(&regs, IRREG_FPCOND);
			break;
		case IROP_FpCtrlToReg:
			reg_write_read2(&regs, inst.dest, IRREG_FPCOND, IRREG_FCR31);
			break;

		case IROP_FCmp:
			reg_write(&regs, IRREG_FPCOND);
			break;

		case IROP_VfpuCtrlToReg:
			reg_write_read(&regs, inst.dest, (IRReg)(IRREG_VFPU_CTRL_BASE + inst.src1));
			break;

		case IROP_FCmpVfpuBit:
			reg_write(&regs, IRREG_VFPU_CC);
			break;

		case IROP_FCmovVfpuCC:
			reg_read(&regs, IRREG_VFPU_CC);
			break;

		case IROP_FCmpVfpuAggregate:
			reg_write_read(&regs, IRREG_VFPU_CC, IRREG_VFPU_CC);
			break;

		case IROP_ExitToConstIfEq:
		case IROP_ExitToConstIfNeq:
		case IROP_ExitToConstIfGtZ:
		case IROP_ExitToConstIfGeZ:
		case IROP_ExitToConstIfLtZ:
		case IROP_ExitToConstIfLeZ:
			taken = exit_taken(&regs, &inst);
			/* This is a bit common for the first cycle of loops.
			 * Reduce bloat by skipping on fail, and const exit on pass. */
			if (taken == 0)
				continue;
			if (taken == 1)
			{
				/* Nothing after it is ever run. */
				regs_flush(&regs, false);
				ir_write(out, IROP_ExitToConst, 0, 0, 0, inst.constant);
				return;
			}
			/* Only exits when taken, so the values stay known after. */
			regs_flush(&regs, true);
			break;

		case IROP_ExitToReg:
			if (regs.known[inst.src1])
			{
				/* This happens sometimes near loops.
				 * Prefer ExitToConst to allow block linking. */
				value = regs.value[inst.src1];
				regs_flush(&regs, false);
				ir_write(out, IROP_ExitToConst, 0, 0, 0, value);
				continue;
			}
			regs_flush(&regs, false);
			break;

		default:
			/* CallReplacement, Break, Syscall, Interpret, ExitToConst: anything may be read. */
			regs_flush(&regs, false);
			/* And what that writes isn't known anymore. */
			if (ir_dest_gpr(&inst) >= 0)
				reg_write(&regs, inst.dest);
			break;
		}
		ir_write_inst(out, inst);
	}
	regs_flush(&regs, false);
}

/* A write of a register. We track these both to rename regs and to purge dead stores. */
typedef struct written_reg
{
	/* Index of the instruction */
	int index;
	/* Register this instruction wrote to, 32 and up for FPRs. */
	s16 reg;
	/* Only other than -1 when it's a Mov, equivalent reg at this point. */
	s16 src_reg;
	/* Whether the dest reg is read by any Exit. */
	bool read_by_exit;
	/* How many FPRs, 0 for a GPR */
	u8 fprs;
} written_reg_t;

static bool writes_fprs(const IRInst *inst, const written_reg_t *check)
{
	int i;

	for (i = 0; i < check->fprs; i++)
	{
		if (ir_writes_fpr(inst, check->reg - 32 + i))
			return true;
	}
	return false;
}

static bool reads_fprs(const IRInst *inst, const written_reg_t *check, bool *directly)
{
	bool result = false;
	int i;

	*directly = true;
	for (i = 0; i < check->fprs; i++)
	{
		bool lane_directly;

		if (ir_reads_fpr(inst, check->reg - 32 + i, &lane_directly))
		{
			result = true;
			if (!lane_directly)
			{
				*directly = false;
				break;
			}
		}
	}
	return result;
}

/* An operand that has some of the registers, but isn't of the same ones */
static bool mismatched(const written_reg_t *check, IRReg reg, char type)
{
	const int first = reg + 32;
	const int count = type == 'V' ? 4 : type == '2' ? 2 : type == 'F' ? 1 : 0;

	return count != 0 && first + count > check->reg && first < check->reg + check->fprs &&
		(first != check->reg || count != check->fprs);
}

/* A Mov 0, 0 is taken out at the end. */
static INLINE void nuke(IRInst *inst)
{
	inst->op = IROP_Mov;
	inst->dest = 0;
	inst->src1 = 0;
}

void ir_purge_temps(ir_code_t *code)
{
	const int count = code->count;
	written_reg_t *checks = (written_reg_t *)get_scratch((count + 1) * sizeof(*checks));
	/* The last index at which each reg was modified, and read */
	int last_written[256], last_read[256];
	int num_checks = 0;
	int i, j, ch, kept;

	if (!checks)
		return;
	memset(last_written, -1, sizeof(last_written));
	memset(last_read, -1, sizeof(last_read));

	for (i = 0; i < count; i++)
	{
		IRInst inst = code->inst[i];
		const IRMeta *meta = &ir_meta[inst.op];
		const bool has_src3 = (meta->flags & (IRFLAG_SRC3 | IRFLAG_SRC3DST)) != 0;
		written_reg_t *add;
		IRReg regs[16];
		int dest, num;

		/* Check if we can optimize by running through all the writes we've previously found. Those that were
		 * optimized, or that something depends on, get reg 0 and go. */
		for (ch = 0, kept = 0; ch < num_checks; ch++)
		{
			written_reg_t *check = &checks[ch];
			IRInst *writer = &code->inst[check->index];
			bool directly;

			if (ir_reads_gpr(&inst, check->reg, &directly))
			{
				/* If this reads from the reg, we either depend on it or we can fold or swap.
				 * That's determined below. */

				/* If this reads and writes the reg (e.g. MovZ, Load32Left), we can't just swap. */
				const bool mutates = (meta->flags & IRFLAG_SRC3DST) != 0 && meta->types[0] == 'G' && inst.dest == check->reg;

				if (!mutates && directly && check->src_reg >= 0 && last_written[check->src_reg] < check->index)
				{
					/* Replace with the src_reg instead.  This happens with non-nice delay slots.
					 * We're changing "Mov A, B; Add C, C, A" to "Mov A, B; Add C, C, B" here.
					 * src_reg should only be set when it was a Mov. */
					if (meta->types[1] == 'G' && inst.src1 == check->reg)
						inst.src1 = (IRReg)check->src_reg;
					if (meta->types[2] == 'G' && inst.src2 == check->reg)
						inst.src2 = (IRReg)check->src_reg;
					if (has_src3 && meta->types[0] == 'G' && inst.dest == check->reg)
						inst.dest = (IRReg)check->src_reg;

					/* If the Mov modified the same reg as this instruction, we can't optimize from it anymore.
					 * We can also optimize it out since we've essentially moved now. */
					if (inst.dest == check->reg)
					{
						check->reg = 0;
						nuke(writer);
					}
				}
				else if (inst.op == IROP_Mov && i == check->index + 1 &&
					!((ir_meta[writer->op].flags & IRFLAG_SRC3DST) != 0 && ir_meta[writer->op].types[0] == 'G' && writer->dest == check->reg))
				{
					/* As long as the previous inst wasn't modifying its dest reg, and this is a Mov, we can swap.
					 * We're changing "Add A, B, C; Mov B, A" to "Add B, B, C; Mov A, B" here. */

					/* This happens with lwl/lwr temps.  Replace the original dest. */
					if (ir_dest_gpr(writer) == check->reg)
						writer->dest = inst.dest;
					last_written[inst.dest] = check->index;
					/* If it's being read from (by inst now), we can't optimize out. */
					check->reg = 0;
					/* And swap the args for this mov, since we changed the other dest.  We'll optimize this out later. */
					swap_regs(&inst.dest, &inst.src1);
				}
				/* Legitimately read from, so we can't optimize out.
				 * Unless this is an exit and a temp not read directly by the exit. */
				else if ((meta->flags & IRFLAG_EXIT) == 0 || check->read_by_exit || directly)
					check->reg = 0;
			}
			else if (check->fprs >= 1 && reads_fprs(&inst, check, &directly))
			{
				/* If one or the other is a Vec, they must match. */
				const bool mismatch = mismatched(check, inst.src1, meta->types[1]) || mismatched(check, inst.src2, meta->types[2]) ||
					(has_src3 && mismatched(check, inst.dest, meta->types[0]));

				if (directly && !mismatch && check->src_reg >= 32 && last_written[check->src_reg] < check->index)
				{
					/* This is probably not worth doing unless we can get rid of a temp. */
					if (!check->read_by_exit)
					{
						/* Replace every F operand that reads it (it might be read twice). */
						const IRReg reg = (IRReg)(check->reg - 32);
						const IRReg src_reg = (IRReg)(check->src_reg - 32);

						if (meta->types[1] == 'F' && inst.src1 == reg)
							inst.src1 = src_reg;
						if (meta->types[2] == 'F' && inst.src2 == reg)
							inst.src2 = src_reg;
						if (has_src3 && meta->types[0] == 'F' && inst.dest == reg)
							inst.dest = src_reg;

						/* If this also writes the reg, the check ends here. A full overwrite leaves the
						 * original write dead, since every read in between now uses src_reg. */
						if (writes_fprs(&inst, check))
						{
							if (ir_dest_fprs(&inst, regs) == check->fprs && inst.dest + 32 == check->reg)
								nuke(writer);
							check->reg = 0;
						}
					}
					else
						check->reg = 0;
				}
				else if ((inst.op == IROP_FMov || inst.op == IROP_Vec4Mov) && !mismatch)
				{
					/* A swap could be profitable if this is a temp, and maybe in other cases.
					 * These can happen a lot from mask regs, etc.
					 * But make sure no other changes happened between, nor that its dest was read. */
					bool swap = !check->read_by_exit;

					for (j = 0; j < check->fprs; j++)
						swap = swap && last_written[inst.dest + 32 + j] < check->index && last_read[inst.dest + 32 + j] <= check->index;

					if (swap)
					{
						writer->dest = inst.dest;
						for (j = 0; j < check->fprs; j++)
							last_written[inst.dest + 32 + j] = check->index;
						/* Swap the dest and src1 so we can optimize this out later, maybe. */
						swap_regs(&inst.dest, &inst.src1);
					}
					/* If it's being read from (by inst now), we can't optimize out. */
					check->reg = 0;
				}
				/* Legitimately read from, so we can't optimize out. */
				else if ((meta->flags & IRFLAG_EXIT) == 0 || check->read_by_exit || directly)
					check->reg = 0;
			}
			else if (check->read_by_exit && (meta->flags & IRFLAG_EXIT) != 0)
			{
				/* This is an exit, and the reg is read by any exit.  Clear it. */
				check->reg = 0;
			}
			else if (ir_dest_gpr(&inst) == check->reg)
			{
				/* Clobbered, we can optimize out.
				 * This happens sometimes with temporaries used for constant addresses. */
				nuke(writer);
				check->reg = 0;
			}
			else if (check->fprs >= 1 && writes_fprs(&inst, check))
			{
				/* If we've clobbered it, and with full overlap, it goes. Sometimes this happens for non-temps,
				 * i.e. vmmov + vinit last row. If there's only some overlap, we simply cannot optimize. */
				if (ir_dest_fprs(&inst, regs) == check->fprs && inst.dest + 32 == check->reg)
					nuke(writer);
				check->reg = 0;
			}

			if (check->reg != 0)
			{
				if (kept != ch)
					checks[kept] = *check;
				kept++;
			}
		}
		num_checks = kept;

		add = &checks[num_checks];
		add->index = i;
		add->src_reg = -1;
		add->fprs = 0;

		dest = ir_dest_gpr(&inst);
		if (dest > 0)
		{
			last_written[dest] = i;
			add->reg = (s16)dest;
			if (dest >= IRTEMP_0 && dest <= IRTEMP_LR_SHIFT)
			{
				/* Check that it's not a barrier instruction (like CallReplacement). Don't want to even consider optimizing those. */
				if (!(meta->flags & IRFLAG_BARRIER))
				{
					/* Unlike other registers, these don't need to persist between blocks.
					 * So we consider them not read unless proven read. */
					add->read_by_exit = false;
					/* If this is a copy, we might be able to optimize out the copy. */
					if (inst.op == IROP_Mov)
						add->src_reg = inst.src1;
					num_checks++;
				}
			}
			/* Those above might sometimes be implicitly read/written by other instructions.
			 * And these do more than write the reg (the store, and LLBIT), so they must stay. */
			else if (dest < IRTEMP_0 && inst.op != IROP_Store32Conditional && inst.op != IROP_Load32Linked)
			{
				add->read_by_exit = true;
				num_checks++;
			}
		}

		num = ir_read_gprs(&inst, regs);
		if (num == -1)
		{
			for (j = 0; j < 256; j++)
				last_read[j] = i;
		}
		else
		{
			for (j = 0; j < num; j++)
				last_read[regs[j]] = i;
			num = ir_read_fprs(&inst, regs);
			for (j = 0; j < num; j++)
				last_read[regs[j] + 32] = i;
		}

		num = ir_dest_fprs(&inst, regs);
		for (j = 0; j < num; j++)
			last_written[regs[j] + 32] = i;

		if (num > 0)
		{
			dest = regs[0] + 32;
			add->reg = (s16)dest;
			add->fprs = (u8)num;
			if (dest < IRTEMP_0)
			{
				/* Standard FPU or VFPU reg. */
				add->read_by_exit = true;
				num_checks++;
			}
			else if (dest >= IRVTEMP_PFX_S + 32 && dest < IRVTEMP_PFX_S + 32 + 16)
			{
				/* These are temporary regs and not read by exits. */
				add->read_by_exit = false;
				if (inst.op == IROP_FMov || inst.op == IROP_Vec4Mov)
					add->src_reg = inst.src1 + 32;
				num_checks++;
			}
		}

		code->inst[i] = inst;
	}

	/* Since we're done with the instructions, all remaining can be nuked. */
	for (ch = 0; ch < num_checks; ch++)
	{
		if (!checks[ch].read_by_exit)
			nuke(&code->inst[checks[ch].index]);
	}

	for (i = 0, kept = 0; i < count; i++)
	{
		const IRInst inst = code->inst[i];

		if (inst.op != IROP_Mov || inst.dest != 0 || inst.src1 != 0)
			code->inst[kept++] = inst;
	}
	code->count = kept;
}

/* The size of what it reads or writes at src1 + constant, 0 if it does neither */
static int access_size(int op, bool *is_write)
{
	*is_write = false;
	switch (op)
	{
	case IROP_Store8:
	/* These explicitly do not require alignment, so validate as an 8-bit operation. */
	case IROP_Store32Left:
	case IROP_Store32Right:
		*is_write = true;
		/* fallthrough */
	case IROP_Load8:
	case IROP_Load8Ext:
	case IROP_Load32Left:
	case IROP_Load32Right:
		return 1;

	case IROP_Store16:
		*is_write = true;
		/* fallthrough */
	case IROP_Load16:
	case IROP_Load16Ext:
		return 2;

	case IROP_Store32:
	case IROP_Store32Conditional:
	case IROP_StoreFloat:
		*is_write = true;
		/* fallthrough */
	case IROP_Load32:
	case IROP_Load32Linked:
	case IROP_LoadFloat:
		return 4;

	case IROP_StoreVec4:
		*is_write = true;
		/* fallthrough */
	case IROP_LoadVec4:
		return 16;

	default:
		return 0;
	}
}

/* An address that has been checked, in a list of those with the same base */
typedef struct validated
{
	u32 constant;
	int size;
	int next;
} validated_t;

void ir_apply_memory_validation(const ir_code_t *in, ir_code_t *out)
{
	validated_t *checks = (validated_t *)get_scratch((in->count + 1) * sizeof(*checks));
	/* The first of a base, -1 if there is none */
	int heads[256];
	int num_checks = 0;
	int sp_lower = 0, sp_upper = -1;
	bool sp_write = false, sp_modified = false, flushed_sp = false;
	bool is_write;
	int i;

	out->count = 0;
	for (i = 0; i < in->count; i++)
	{
		const IRInst *inst = &in->inst[i];
		const int size = access_size(inst->op, &is_write);

		/* Note: we only combine word aligned accesses. */
		if (size == 4 && inst->src1 == MIPS_REG_SP)
		{
			/* No good if it was modified and then we did more accesses.  Can't combine.
			 * And others might cross boundaries or something.  Uncommon. */
			if (sp_modified || (int)inst->constant < 0 || (int)inst->constant >= 0x4000)
			{
				sp_upper = -1;
				break;
			}

			sp_lower = MIN(sp_lower, (int)inst->constant);
			sp_upper = MAX(sp_upper, (int)inst->constant + size);
			sp_write = sp_write || is_write;
		}

		/* A barrier (Interpret, CallReplacement) may write any GPR.
		 * We only care if it changes after we start combining. */
		if (ir_dest_gpr(inst) == MIPS_REG_SP || (ir_meta[inst->op].flags & IRFLAG_BARRIER) != 0)
			sp_modified = sp_modified || sp_upper != -1;
	}

	memset(heads, -1, sizeof(heads));
	for (i = 0; i < in->count; i++)
	{
		const IRInst *inst = &in->inst[i];
		const int size = access_size(inst->op, &is_write);

		if (size == 4 && inst->src1 == MIPS_REG_SP && sp_upper != -1)
		{
			if (!flushed_sp)
			{
				ir_write(out, IROP_ValidateAddress32, 0, MIPS_REG_SP, sp_write, sp_lower);
				if (sp_upper > sp_lower + 4)
					ir_write(out, IROP_ValidateAddress32, 0, MIPS_REG_SP, sp_write, sp_upper - 4);
				flushed_sp = true;
			}
		}
		else if (size != 0)
		{
			int at = checks ? heads[inst->src1] : -1;

			while (at != -1 && checks[at].constant != inst->constant)
				at = checks[at].next;
			if (at == -1 || checks[at].size < size)
			{
				const int op = size == 1 ? IROP_ValidateAddress8 : size == 2 ? IROP_ValidateAddress16 :
					size == 4 ? IROP_ValidateAddress32 : IROP_ValidateAddress128;

				ir_write(out, op, 0, inst->src1, is_write, inst->constant);
				if (at != -1)
					checks[at].size = size;
				else if (checks)
				{
					checks[num_checks].constant = inst->constant;
					checks[num_checks].size = size;
					checks[num_checks].next = heads[inst->src1];
					heads[inst->src1] = num_checks++;
				}
			}
		}

		if ((ir_meta[inst->op].flags & IRFLAG_BARRIER) != 0)
		{
			/* Interpret runs an arbitrary instruction and CallReplacement a whole function, so
			 * either can write any GPR - no address we validated earlier can be trusted after one. */
			memset(heads, -1, sizeof(heads));
		}
		/* Wipe out all the already done checks if this was modified. */
		else if (ir_dest_gpr(inst) >= 0)
			heads[inst->dest] = -1;

		/* Always write out the original.  We're only adding. */
		ir_write_inst(out, *inst);
	}
}

/* Which FPRs are used as vectors, by their first one */
typedef struct vec4_state
{
	bool is_vec4[256];
	bool is_used[256];
	bool is_dirty[256];
} vec4_state_t;

static void update_vec4(vec4_state_t *vec, char type, IRReg reg)
{
	int i, count = 0;

	switch (type)
	{
	case 'F': count = 1; break;
	case '2': count = 2; break;
	case 'V': count = 4; break;
	default: return;
	}
	vec->is_vec4[reg & ~3] = type == 'V';
	for (i = 0; i < count; i++)
		vec->is_used[reg + i] = true;
}

static INLINE bool overlapped(int r1, int l1, int r2, int l2)
{
	return r1 < r2 + l2 && r1 + l1 > r2;
}

/* A vector register that isn't used yet in this block, 0 if there is none.
 * Note: even if the instruction uses it to write, that should be fine. */
static int find_temp_vec4(const vec4_state_t *vec)
{
	int r;

	for (r = IRVTEMP_PFX_S; r < IRVTEMP_0 + 4; r += 4)
	{
		if (!vec->is_used[r] && !vec->is_used[r + 1] && !vec->is_used[r + 2] && !vec->is_used[r + 3])
			return r;
	}
	return 0;
}

static bool used_later_as_vec4(const IRInst *inst, const IRInst *end, int reg)
{
	while (++inst < end)
	{
		const char *types = ir_meta[inst->op].types;

		if ((types[0] == 'V' && inst->dest == reg) || (types[1] == 'V' && inst->src1 == reg) || (types[2] == 'V' && inst->src2 == reg))
			return true;
	}
	return false;
}

/* The lane of dest from temp, which has it in the first one. */
static void write_blend_lane(ir_code_t *out, vec4_state_t *vec, int dest, int temp, u32 mask)
{
	ir_write(out, IROP_Vec4Shuffle, temp, temp, 0, 0);
	ir_write(out, IROP_Vec4Blend, dest & ~3, dest & ~3, temp, mask);
	vec->is_dirty[dest & ~3] = true;
}

/* For a SIMD backend. The interpreter has no flushes to avoid, and would only get more instructions to dispatch. */
void ir_reduce_vec4_flush(const ir_code_t *in, ir_code_t *out)
{
	const IRInst *at = in->inst;
	const IRInst *end = in->inst + in->count;
	vec4_state_t vec;

	out->count = 0;
	memset(&vec, 0, sizeof(vec));
	for (; at < end; at++)
	{
		IRInst inst = *at;
		const IRMeta *meta = &ir_meta[inst.op];
		/* The vector dest is a lane of, and which one */
		const int dest_vec = inst.dest & ~3;
		const int lane = inst.dest & 3;
		bool skip = false;
		u32 mask;
		int temp;

		if ((meta->flags & (IRFLAG_EXIT | IRFLAG_BARRIER)) != 0)
		{
			memset(vec.is_vec4, 0, sizeof(vec.is_vec4));
			ir_write_inst(out, inst);
			continue;
		}

		switch (inst.op)
		{
		case IROP_SetConstF:
			if (vec.is_vec4[dest_vec] && (temp = find_temp_vec4(&vec)) != 0)
			{
				/* Check if we're setting multiple in a row, this is a bit common. */
				mask = 1 << lane;
				while (at + 1 < end && at[1].op == IROP_SetConstF && (at[1].dest & ~3) == dest_vec && at[1].constant == inst.constant)
				{
					at++;
					mask |= 1 << (at->dest & 3);
				}

				if (inst.constant == 0)
					ir_write(out, IROP_Vec4Init, temp, VEC4_AllZERO, 0, 0);
				else if (inst.constant == 0x3F800000)
					ir_write(out, IROP_Vec4Init, temp, VEC4_AllONE, 0, 0);
				else if (inst.constant == 0xBF800000)
					ir_write(out, IROP_Vec4Init, temp, VEC4_AllMinusONE, 0, 0);
				else
				{
					ir_write(out, IROP_SetConstF, temp, 0, 0, inst.constant);
					ir_write(out, IROP_Vec4Shuffle, temp, temp, 0, 0);
				}
				ir_write(out, IROP_Vec4Blend, dest_vec, dest_vec, temp, mask);
				vec.is_dirty[dest_vec] = true;
				continue;
			}
			break;

		case IROP_FMovFromGPR:
			if (vec.is_vec4[dest_vec] && (temp = find_temp_vec4(&vec)) != 0)
			{
				ir_write(out, IROP_FMovFromGPR, temp, inst.src1, 0, 0);
				write_blend_lane(out, &vec, inst.dest, temp, 1 << lane);
				continue;
			}
			break;

		case IROP_LoadFloat:
			if (vec.is_vec4[dest_vec] && vec.is_dirty[dest_vec] && used_later_as_vec4(at, end, dest_vec) && (temp = find_temp_vec4(&vec)) != 0)
			{
				ir_write(out, inst.op, temp, inst.src1, inst.src2, inst.constant);
				write_blend_lane(out, &vec, inst.dest, temp, 1 << lane);
				continue;
			}
			break;

		case IROP_StoreFloat:
			if (vec.is_vec4[dest_vec] && vec.is_dirty[dest_vec] && used_later_as_vec4(at, end, dest_vec) && (temp = find_temp_vec4(&vec)) != 0)
			{
				ir_write(out, IROP_FMov, temp, inst.dest, 0, 0);
				ir_write(out, inst.op, temp, inst.src1, inst.src2, inst.constant);
				continue;
			}
			break;

		case IROP_FMov:
			if (!vec.is_vec4[dest_vec])
				break;
			if (dest_vec == (inst.src1 & ~3))
			{
				/* Oh, actually a shuffle? */
				const int shift = lane * 2;

				ir_write(out, IROP_Vec4Shuffle, dest_vec, dest_vec, (VFPU_SWIZZLE(0, 1, 2, 3) & ~(3 << shift)) | ((inst.src1 & 3) << shift), 0);
				vec.is_dirty[dest_vec] = true;
				continue;
			}
			if (lane == (inst.src1 & 3))
			{
				/* We can turn this directly into a blend, since it's the same lane. */
				ir_write(out, IROP_Vec4Blend, dest_vec, dest_vec, inst.src1 & ~3, 1 << lane);
				vec.is_dirty[dest_vec] = true;
				continue;
			}
			if (vec.is_vec4[inst.src1 & ~3] && (temp = find_temp_vec4(&vec)) != 0)
			{
				/* For this, we'll need a temporary to move to the right lane. */
				const int from = inst.src1 & 3;

				ir_write(out, IROP_Vec4Shuffle, temp, inst.src1 & ~3, VFPU_SWIZZLE(from, from, from, from), 0);
				ir_write(out, IROP_Vec4Blend, dest_vec, dest_vec, temp, 1 << lane);
				vec.is_dirty[dest_vec] = true;
				continue;
			}
			break;

		case IROP_FAdd:
		case IROP_FSub:
		case IROP_FMul:
		case IROP_FDiv:
			if (vec.is_vec4[dest_vec] && vec.is_dirty[dest_vec] && used_later_as_vec4(at, end, dest_vec) &&
				!overlapped(dest_vec, 4, inst.src1, 1) && !overlapped(dest_vec, 4, inst.src2, 1) && (temp = find_temp_vec4(&vec)) != 0)
			{
				ir_write(out, inst.op, temp, inst.src1, inst.src2, 0);
				write_blend_lane(out, &vec, inst.dest, temp, 1 << lane);
				update_vec4(&vec, 'F', inst.src1);
				update_vec4(&vec, 'F', inst.src2);
				continue;
			}
			break;

		case IROP_Vec4Dot:
			if ((overlapped(inst.dest, 1, inst.src1, 4) || overlapped(inst.dest, 1, inst.src2, 4)) && (temp = find_temp_vec4(&vec)) != 0)
			{
				ir_write(out, inst.op, temp, inst.src1, inst.src2, inst.constant);
				if (used_later_as_vec4(at, end, dest_vec))
				{
					/* Broadcast to other lanes if needed. */
					if (lane != 0)
						ir_write(out, IROP_Vec4Shuffle, temp, temp, 0, 0);
					ir_write(out, IROP_Vec4Blend, dest_vec, dest_vec, temp, 1 << lane);
					/* It's overlapped, so it'll get marked as Vec4 and used anyway. */
					vec.is_dirty[dest_vec] = true;
					inst.dest = IRREG_INVALID;
				}
				else
					ir_write(out, IROP_FMov, inst.dest, temp, 0, 0);
				skip = true;
			}
			break;

		case IROP_Vec4Scale:
			if ((overlapped(inst.src2, 1, inst.src1, 4) || overlapped(inst.src2, 1, inst.dest, 4) ||
				(vec.is_vec4[inst.src2 & ~3] && used_later_as_vec4(at, end, inst.src2 & ~3))) && (temp = find_temp_vec4(&vec)) != 0)
			{
				ir_write(out, IROP_FMov, temp, inst.src2, 0, 0);
				ir_write(out, inst.op, inst.dest, inst.src1, temp, inst.constant);
				skip = true;
				inst.src2 = IRREG_INVALID;
			}
			break;

		default:
			break;
		}

		if (inst.src1 != IRREG_INVALID)
			update_vec4(&vec, meta->types[1], inst.src1);
		if (inst.src2 != IRREG_INVALID)
			update_vec4(&vec, meta->types[2], inst.src2);
		if (inst.dest != IRREG_INVALID)
		{
			if ((meta->flags & IRFLAG_SRC3) == 0 && (meta->types[0] == 'F' || meta->types[0] == '2' || meta->types[0] == 'V'))
				vec.is_dirty[dest_vec] = meta->types[0] == 'V';
			update_vec4(&vec, meta->types[0], inst.dest);
		}

		if (!skip)
			ir_write_inst(out, inst);
	}
}

/* What the block stored or loaded, and the register that has it */
typedef struct known_memory
{
	u32 offset;
	IRReg base;
	IRReg value;
	u8 size;
	/* The value reg's: G = GPR, F = FPR, V = Vec4 of FPRs. */
	char kind;
} known_memory_t;

static char kind_of(int op)
{
	switch (op)
	{
	case IROP_LoadFloat: case IROP_StoreFloat: return 'F';
	case IROP_LoadVec4: case IROP_StoreVec4: return 'V';
	default: return 'G';
	}
}

/* That register isn't what it was. Returns how many are left. */
static int forget_reg(known_memory_t *known, int count, int reg, bool fpr)
{
	int i, kept = 0;

	for (i = 0; i < count; i++)
	{
		const known_memory_t *k = &known[i];

		if (fpr ? k->kind != 'G' && reg >= k->value && reg < k->value + (k->kind == 'V' ? 4 : 1) :
			k->base == reg || (k->kind == 'G' && k->value == reg))
			continue;
		known[kept++] = *k;
	}
	return kept;
}

/* This optimizes away redundant loads-after-stores, which are surprisingly not that uncommon.
 * Replaces a load of what the block stored or loaded earlier with a register move, as long as
 * nothing in between may have changed the memory, the address reg, or the reg holding the value. */
void ir_optimize_loads_after_stores(ir_code_t *code)
{
	const int count = code->count;
	known_memory_t *known = (known_memory_t *)get_scratch((count + 1) * sizeof(*known));
	int num_known = 0;
	int i, j;

	if (!known)
		return;

	code->count = 0;
	for (i = 0; i < count; i++)
	{
		const IRInst inst = code->inst[i];
		const u32 flags = ir_meta[inst.op].flags;
		const char kind = kind_of(inst.op);
		bool is_write;
		const int size = access_size(inst.op, &is_write);
		const bool plain = size != 0 && inst.op != IROP_Load32Left && inst.op != IROP_Load32Right && inst.op != IROP_Load32Linked &&
			inst.op != IROP_Store32Left && inst.op != IROP_Store32Right && inst.op != IROP_Store32Conditional;
		const u32 address = inst.constant & 0x3FFFFFFF;
		IRReg dest_fprs[4];
		int num;

		j = num_known;
		if (plain && !is_write)
		{
			for (j = 0; j < num_known; j++)
			{
				if (known[j].base == inst.src1 && known[j].offset == inst.constant && known[j].size == size)
					break;
			}
		}
		if (j < num_known)
		{
			const known_memory_t *k = &known[j];

			switch (inst.op)
			{
			case IROP_Load8: ir_write(code, IROP_AndConst, inst.dest, k->value, 0, 0xFF); break;
			case IROP_Load8Ext: ir_write(code, IROP_Ext8to32, inst.dest, k->value, 0, 0); break;
			case IROP_Load16: ir_write(code, IROP_AndConst, inst.dest, k->value, 0, 0xFFFF); break;
			case IROP_Load16Ext: ir_write(code, IROP_Ext16to32, inst.dest, k->value, 0, 0); break;
			default:
				if (kind == k->kind && inst.dest == k->value)
					break;
				if (kind == 'V')
					ir_write(code, IROP_Vec4Mov, inst.dest, k->value, 0, 0);
				else if (kind == 'G')
					ir_write(code, k->kind == 'G' ? IROP_Mov : IROP_FMovToGPR, inst.dest, k->value, 0, 0);
				else
					ir_write(code, k->kind == 'G' ? IROP_FMovFromGPR : IROP_FMov, inst.dest, k->value, 0, 0);
				break;
			}
		}
		else
			ir_write_inst(code, inst);

		if ((flags & IRFLAG_BARRIER) != 0 || ((flags & IRFLAG_EXIT) != 0 && !(inst.op >= IROP_ExitToConstIfEq && inst.op <= IROP_ExitToConstIfLeZ)))
		{
			num_known = 0;
			continue;
		}
		if (is_write)
		{
			/* Keep only what this store can't overlap: the same base, at a disjoint range. */
			int kept = 0;

			for (j = 0; j < num_known; j++)
			{
				const known_memory_t *k = &known[j];

				if (plain && k->base == inst.src1 && (k->offset + k->size <= inst.constant || inst.constant + size <= k->offset))
					known[kept++] = *k;
			}
			num_known = kept;
		}

		/* Anything this writes can't be the address or value of a known access anymore. */
		if (ir_dest_gpr(&inst) >= 0)
			num_known = forget_reg(known, num_known, inst.dest, false);
		num = ir_dest_fprs(&inst, dest_fprs);
		for (j = 0; j < num; j++)
			num_known = forget_reg(known, num_known, dest_fprs[j], true);

		/* Only plain RAM, so a hardware register read after a write isn't skipped. */
		if (!plain || (inst.src1 == MIPS_REG_ZERO && (address < 0x08000000 || address >= 0x0C000000)))
			continue;
		if (is_write || (size >= 4 && !(kind == 'G' && inst.dest == inst.src1)))
		{
			known_memory_t *k = &known[num_known++];

			k->base = inst.src1;
			k->offset = inst.constant;
			k->size = (u8)size;
			k->kind = kind;
			k->value = inst.dest;
		}
	}
}

/* Has instructions that are only for it, and the downcount first so it can assume that it's there. */
void ir_optimize_for_interpreter(ir_code_t *code)
{
	IRInst *insts;
	u32 downcount = 0;
	int first = 0, count = 1;
	int i;

	while (first < code->count && code->inst[first].op != IROP_Downcount)
		first++;
	if (first < code->count)
		downcount = code->inst[first].constant;
	else if (ir_code_reserve(code, code->count + 1))
		code->count++;
	else
		return;
	insts = code->inst;
	memmove(insts + 1, insts, first * sizeof(*insts));
	memset(insts, 0, sizeof(*insts));
	insts[0].op = IROP_Downcount;
	insts[0].constant = downcount;

	for (i = 1; i < code->count; i++)
	{
		IRInst inst = insts[i];
		const IRInst *next = i + 1 < code->count ? &insts[i + 1] : NULL;

		switch (inst.op)
		{
		case IROP_AddConst:
			if (inst.src1 == inst.dest)
				inst.op = IROP_OptAddConst;
			break;
		case IROP_AndConst:
			if (inst.src1 == inst.dest)
				inst.op = IROP_OptAndConst;
			break;
		case IROP_OrConst:
			if (inst.src1 == inst.dest)
				inst.op = IROP_OptOrConst;
			break;
		case IROP_FMovToGPR:
			if (next && next->op == IROP_ShrImm && next->src2 == 8 && next->src1 == next->dest && next->src1 == inst.dest)
			{
				/* Heavily used when writing display lists. */
				inst.op = IROP_OptFMovToGPRShr8;
				i++;
			}
			break;
		case IROP_FMovFromGPR:
			if (next && next->op == IROP_FCvtSW && next->src1 == inst.dest && next->dest == inst.dest)
			{
				inst.op = IROP_OptFCvtSWFromGPR;
				i++;
			}
			break;
		case IROP_ExitToConstIfEq:
		case IROP_ExitToConstIfNeq:
		case IROP_ExitToConstIfGtZ:
		case IROP_ExitToConstIfGeZ:
		case IROP_ExitToConstIfLtZ:
		case IROP_ExitToConstIfLeZ:
			/* With an ExitToConst right after, one op can pick either target. The ExitToConst stays
			 * as the second target's holder. These are in the same order. */
			if (next && next->op == IROP_ExitToConst)
				inst.op = (u8)(IROP_OptExitToConstIfEqElse + (inst.op - IROP_ExitToConstIfEq));
			break;
		default:
			break;
		}
		insts[count++] = inst;
	}
	code->count = count;
}

ir_code_t *ir_optimize(ir_code_t *code, ir_code_t *other, const IROptions *opts)
{
	ir_code_t *t;

#define SWAP_CODE() (t = code, code = other, other = t)
	if (!opts->fastMemory)
	{
		ir_apply_memory_validation(code, other);
		SWAP_CODE();
	}
	ir_remove_load_store_left_right(code, other, opts);
	SWAP_CODE();
	ir_optimize_fp_moves(code);
	ir_propagate_constants(code, other);
	SWAP_CODE();
	ir_purge_temps(code);
	if (opts->preferVec4 && !opts->optimizeForInterpreter)
	{
		ir_reduce_vec4_flush(code, other);
		SWAP_CODE();
	}
	ir_optimize_loads_after_stores(code);
	if (opts->optimizeForInterpreter)
		ir_optimize_for_interpreter(code);
#undef SWAP_CODE
	return code;
}

void ir_optimize_free(void)
{
	free(scratch);
	scratch = NULL;
	scratch_size = 0;
}
