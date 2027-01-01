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

#include "ppsspp_config.h"

#include <string.h>

#include "Common/LogC.h"
#include "Common/Serialize/Serializer.h"
#include "Core/ConfigC.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSTables.h"

/* What a jit has in a save state, at the most */
#define JIT_STATE_MAX 64

static const jit_ops_t *ops;
static void *jit;

void jit_set(const jit_ops_t *new_ops, void *new_jit)
{
	ops = new_ops;
	jit = new_jit;
}

void mips_compile_op(u32 op, const mips_compile_func_t *functions, void *jit, JitState *js)
{
	int index;

	if (op == 0)
		return;
	index = mips_op_compile(op);
	if (index <= 0)
	{
		/* Any caught here are due to games crashing, due to cheats or bugs. */
		ERROR_LOG(LOG_CPU, "mips_compile_op: Invalid instruction %08x", op);
		if (index < 0)
			return;
	}
	else
		functions[index](jit, op);
	if (mips_op_flags(op) & OUT_EAT_PREFIX)
		js_eat_prefix(js);
}

BranchInfo branch_info(u32 pc, u32 op, bool and_link, bool likely)
{
	BranchInfo info;

	info.compilerPC = pc;
	info.op = op;
	info.delaySlotOp = mips_instruction_at(pc + 4, false);
	info.delaySlotInfo = mips_op_flags(info.delaySlotOp);
	info.likely = likely;
	info.andLink = and_link;
	info.delaySlotIsNice = true;
	info.delaySlotIsBranch = (info.delaySlotInfo & (IS_JUMP | IS_CONDBRANCH)) != 0;
	return info;
}

u32 branch_not_taken_target(const BranchInfo *info)
{
	u32 target = info->compilerPC + 8;

	if ((info->delaySlotInfo & (IS_JUMP | IS_CONDBRANCH)) != 0)
	{
		/* If a branch has a j/jr/jal/jalr as a delay slot, that is run if the branch is not taken.
		 * TODO: Technically, in the likely case, we should somehow suppress andLink on this exit. */
		const bool is_jump = (info->delaySlotInfo & IS_JUMP) != 0;

		/* If the delay slot is a branch, likely skips it. */
		if (is_jump || !info->likely)
			target -= 4;

		/* For a branch (not a jump), it actually should try the delay slot and take its target potentially.
		 * This is similar to the VFPU case and has not been seen, so just report it. */
		if (!is_jump && (s16)info->delaySlotOp != (s16)info->op - 1)
			ERROR_LOG(LOG_JIT, "Branch in branch delay slot at %08x with different target", info->compilerPC);
		if (is_jump && info->likely && (info->delaySlotInfo & (OUT_RA | OUT_RD)) != 0)
			ERROR_LOG(LOG_JIT, "Jump in likely branch delay slot with link at %08x", info->compilerPC);
	}
	return target;
}

void jit_compile_at_pc(void)
{
	/* TODO: We could probably check for a bad pc here, and fire an exception. Could spare us from some crashes.
	 * Although, we just tried to load from this address to check for a JIT block, and if we're here, that succeeded.. */
	ops->compile(jit, currentMIPS->pc);
}

/* What JitC.h has for the rest of the core. */

bool jit_exists(void)
{
	return ops != NULL;
}

void jit_create(int core)
{
	if (core == CPU_CORE_IR_INTERPRETER)
		ir_jit_create();
	else if (core == CPU_CORE_JIT)
	{
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64) || PPSSPP_ARCH(ARM) || PPSSPP_ARCH(ARM64) || PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)
		jit_create_native();
#else
		/* There is no recompiler for it. */
		ir_jit_create();
#endif
	}
}

void jit_destroy(void)
{
	const jit_ops_t *old = ops;

	ops = NULL;
	if (old)
		old->destroy(jit);
}

void jit_run(void)
{
	if (ops)
		ops->run(jit);
}

void jit_invalidate(u32 address, u32 length)
{
	if (ops)
		ops->invalidate(jit, address, length);
}

void jit_clear(void)
{
	if (ops)
		ops->clear(jit);
}

void jit_update_fcr31(void)
{
	if (ops && ops->update_fcr31)
		ops->update_fcr31(jit);
}

u32 jit_original_op(u32 op)
{
	return ops ? ops->original_op(jit, op) : op;
}

bool jit_has_code(const void *code)
{
	return ops && ops->has_code && ops->has_code(jit, code);
}

bool jit_is_dispatching(const void *code)
{
	return ops && ops->is_dispatching && ops->is_dispatching(jit, code);
}

const void *jit_crash_handler(void)
{
	return ops && ops->crash_handler ? ops->crash_handler(jit) : NULL;
}

bool jit_describe(const void *code, char *out, size_t size)
{
	return ops && ops->describe && ops->describe(jit, code, out, size);
}

void jit_do_state(PointerWrap *p)
{
	JitState none;

	if (ops)
	{
		ops->do_state(jit, p);
		return;
	}
	/* The same without a jit: one that loads the state assumes this. */
	js_init(&none, mips_has_default_prefix(currentMIPS));
	none.hasSetRounding = 1;
	js_do_state(&none, p);
}

void jit_take_out_blocks(void)
{
	if (ops)
		ops->take_out_blocks(jit);
}

void jit_put_back_blocks(void)
{
	if (ops)
		ops->put_back_blocks(jit);
}

/* The jit's own state, as a savestate holds it: what the blocks were compiled with. Returns its size. */
static size_t get_state(u8 *out)
{
	PointerWrap p;

	memset(out, 0, JIT_STATE_MAX);
	state_write(&p, out, JIT_STATE_MAX);
	ops->do_state(jit, &p);
	return state_offset(&p);
}

/* That before a load */
static u8 load_state[JIT_STATE_MAX];

bool jit_load_begin(const int *replaced, int count)
{
	if (!ops || !jit_blocks_exist())
		return false;
	ops->take_out_blocks(jit);
	jit_blocks_load_begin(replaced, count);
	return get_state(load_state) <= JIT_STATE_MAX;
}

void jit_load_end(bool good, const int *replaced, int count)
{
	u8 now[JIT_STATE_MAX];

	if (good)
		get_state(now);
	/* All blocks go if the jit's own state (VFPU prefixes, rounding) changed. */
	if (good && !memcmp(now, load_state, sizeof(now)))
		jit_blocks_load_end(replaced, count);
	else
		ops->clear(jit);
}
