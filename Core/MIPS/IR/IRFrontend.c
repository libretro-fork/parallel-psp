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

#include "Common/LogC.h"
#include "Common/Math/float_util.h"
#include "Core/ConfigC.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/IR/IRFrontend.h"
#include "Core/MIPS/IR/IRPassSimplify.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSCode.h"

JitState ir_js;
IROptions ir_opts;
ir_code_t ir_out;
/* What the passes write to in turns with that */
static ir_code_t ir_other;

static const mips_compile_func_t functions[COMPILE_COUNT] = {
	NULL,
#define X(name) ir_comp_##name,
	COMPILE_LIST(X)
#undef X
};

void ir_frontend_init(bool default_prefix, const IROptions *opts)
{
	js_init(&ir_js, default_prefix);
	ir_opts = *opts;
}

void ir_frontend_free(void)
{
	ir_code_free(&ir_out);
	ir_code_free(&ir_other);
	ir_optimize_free();
}

void ir_emit_float(int dest, float value)
{
	ir_emit(IROP_SetConstF, dest, 0, 0, float_to_bits(value));
}

static void flush_prefix(int *flag, int reg, u32 value)
{
	if ((*flag & JIT_PREFIX_DIRTY) != 0)
		ir_emit(IROP_SetCtrlVFPU, reg, 0, 0, value);
	*flag &= ~JIT_PREFIX_DIRTY;
}

void ir_flush_prefix(void)
{
	if (js_prefixes_in_memory(&ir_js))
		return;

	flush_prefix(&ir_js.prefixSFlag, VFPU_CTRL_SPREFIX, ir_js.prefixS);
	flush_prefix(&ir_js.prefixTFlag, VFPU_CTRL_TPREFIX, ir_js.prefixT);
	flush_prefix(&ir_js.prefixDFlag, VFPU_CTRL_DPREFIX, ir_js.prefixD);

	/* If we got here, we must've written prefixes to memory in this block. */
	ir_js.blockWrotePrefixes = true;
}

void ir_eat_instruction(u32 op)
{
	if (mips_op_flags(op) & DELAYSLOT)
		ERROR_LOG(LOG_JIT, "Ate a branch op.");
	if (ir_js.inDelaySlot)
		ERROR_LOG(LOG_JIT, "Ate an instruction inside a delay slot.");

	ir_js.numInstructions++;
	ir_js.compilerPC += 4;
	ir_js.downcountAmount += mips_op_cycles(op);
}

static void compile_op(u32 op)
{
	mips_compile_op(op, functions, NULL, &ir_js);
}

void ir_compile_delay_slot(void)
{
	ir_js.inDelaySlot = true;
	compile_op(mips_instruction_at(ir_js.compilerPC + 4, false));
	ir_js.inDelaySlot = false;
}

/* If the game has never set an interesting rounding mode, we can safely skip these. */
void ir_restore_rounding(void)
{
	if (ir_js.hasSetRounding)
		ir_emit(IROP_RestoreRoundingMode, 0, 0, 0, 0);
}

void ir_apply_rounding(void)
{
	if (ir_js.hasSetRounding)
		ir_emit(IROP_ApplyRoundingMode, 0, 0, 0, 0);
}

void ir_update_rounding(void)
{
	/* We must set hasSetRounding at compile time, or this block will use the wrong rounding mode. */
	ir_js.hasSetRounding = true;
	ir_emit(IROP_UpdateRoundingMode, 0, 0, 0, 0);
}

void ir_comp_ReplacementFunc(void *jit, u32 op)
{
	const int index = op & MIPS_EMUHACK_VALUE_MASK;
	const ReplacementTableEntry *entry = GetReplacementFunc(index);

	if (!entry)
	{
		ERROR_LOG(LOG_HLE, "Invalid replacement op %08x", op);
		return;
	}

	ir_flush_prefix();
	ir_restore_rounding();
	ir_emit(IROP_SetPCConst, 0, 0, 0, ir_js.compilerPC);
	ir_emit(IROP_CallReplacement, IRTEMP_0, 0, 0, index);
	ir_apply_rounding();

	if (entry->flags & (REPFLAG_HOOKENTER | REPFLAG_HOOKEXIT))
	{
		/* Compile the original instruction at this address.  We ignore cycles for hooks. */
		compile_op(mips_instruction_at(ir_js.compilerPC, true));
	}
	else
	{
		/* If IRTEMP_0 was set to 1, it means the replacement needs to run again (sliced.)
		 * This is necessary for replacements that take a lot of cycles. */
		ir_emit(IROP_Downcount, 0, 0, 0, ir_js.downcountAmount);
		ir_emit(IROP_ExitToConstIfNeq, 0, IRTEMP_0, MIPS_REG_ZERO, ir_js.compilerPC);
		ir_emit(IROP_ExitToReg, 0, MIPS_REG_RA, 0, 0);
		ir_js.compiling = false;
	}
}

void ir_comp_Generic(void *jit, u32 op)
{
	const u64 info = mips_op_flags(op);

	ir_flush_prefix();
	ir_emit(IROP_Interpret, 0, 0, 0, op);
	if ((info & IS_VFPU) != 0 && (info & VFPU_NO_PREFIX) == 0)
	{
		/* If it does eat them, it'll happen in mips_compile_op(). */
		if ((info & OUT_EAT_PREFIX) == 0)
			js_prefix_unknown(&ir_js);

		/* Even if DISABLE'd, we want to set this flag so we overwrite. */
		if ((info & OUT_VFPU_PREFIX) != 0)
			ir_js.blockWrotePrefixes = true;
	}
}

void ir_comp_DoNothing(void *jit, u32 op)
{
}

void ir_comp_RunBlock(void *jit, u32 op)
{
	/* This shouldn't be necessary, the dispatcher should catch us before we get here. */
	ERROR_LOG(LOG_JIT, "RunBlock should never be reached!");
}

const ir_code_t *ir_compile(u32 address, u32 *guest_bytes)
{
	ir_opts.fastMemory = config_fast_memory();
	js_begin(&ir_js, address);
	ir_out.count = 0;
	while (ir_js.compiling)
	{
		const u32 op = mips_instruction_at(ir_js.compilerPC, false);

		ir_js.downcountAmount += mips_op_cycles(op);
		compile_op(op);
		ir_js.compilerPC += 4;
		ir_js.numInstructions++;

		/* Code without a branch for this long is most likely none: the jump was a bad one. */
		if (ir_js.compiling && ir_js.numInstructions >= MAX_BLOCK_INSTRUCTIONS)
		{
			ir_emit(IROP_Downcount, 0, 0, 0, ir_js.downcountAmount);
			ir_flush_prefix();
			ir_emit(IROP_ExitToConst, 0, 0, 0, ir_js.compilerPC);
			ir_js.compiling = false;
		}
	}
	*guest_bytes = ir_js.compilerPC - address;
	return ir_optimize(&ir_out, &ir_other, &ir_opts);
}
