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
#if PPSSPP_ARCH(ARM64)

#include <stdio.h>
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/SwitchMemory.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MIPS/ARM64/Arm64Jit.h"
#include "Core/MIPS/ARM64/Arm64RegCache.h"
#include "Core/MIPS/ARM64/Arm64RegCacheFPU.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MemMapC.h"

JitState arm64_js;

static code_space_t space;
/* The dispatcher and what goes with it. Its entries, from the most to do to the least: */
static const u8 *enter_dispatcher;
static const u8 *outer_loop_pc_in_scratch1;
static const u8 *outer_loop;
static const u8 *dispatcher_check_core_state;
static const u8 *dispatcher_pc_in_scratch1;
static const u8 *dispatcher; /* The flags are those of the downcount. */
static const u8 *dispatcher_no_check;
static const u8 *dispatcher_fetch;
/* These are called, and need SCRATCH1 and SCRATCH2. */
static const u8 *save_static_regs;
static const u8 *load_static_regs;
static const u8 *restore_rounding_mode;
static const u8 *apply_rounding_mode;
static const u8 *update_rounding_mode;
/* S0 to an integer, by the guest's rounding mode and 4 with flush-to-zero */
static const u8 *round_s0[8];
static const u8 *crash_handler;
static const u8 *end_of_fixed_code;

static const mips_compile_func_t compile_funcs[COMPILE_COUNT] =
{
	NULL
#define X(name) , arm64_comp_##name
	COMPILE_LIST(X)
#undef X
};

static void load_state(ARM64Reg reg, int offset) { LDR(INDEX_UNSIGNED, reg, CTXREG, offset); }
static void store_state(ARM64Reg reg, int offset) { STR(INDEX_UNSIGNED, reg, CTXREG, offset); }

/* CMP with zero */
static void write_cmp_core_state(void)
{
	MOVP2R(SCRATCH1_64, &coreState);
	LDR(INDEX_UNSIGNED, SCRATCH1, SCRATCH1_64, 0);
	CMP_I(SCRATCH1, 0, false);
}

static void write_rounding_code(void)
{
	static const RoundingMode modes[4] = { ROUND_N, ROUND_Z, ROUND_P, ROUND_M };
	FixupBranch skip, skip2;
	int i;

	/* Nearest, and no flush-to-zero */
	restore_rounding_mode = AlignCode16();
	MRS(SCRATCH2_64, FIELD_FPCR);
	ANDI2R(SCRATCH2, SCRATCH2, ~(7U << 22), INVALID_REG);
	MSR(FIELD_FPCR, SCRATCH2_64);
	RET();

	apply_rounding_mode = AlignCode16();
	load_state(SCRATCH2, (int)offsetof(MIPSState, fcr31));
	TSTI2R(SCRATCH2, 1 << 24, INVALID_REG);
	ANDI2R(SCRATCH2, SCRATCH2, 3, INVALID_REG);
	skip = B_CC(CC_EQ);
	ADDI2R(SCRATCH2, SCRATCH2, 4, INVALID_REG);
	SetJumpTarget(skip);
	/* 0 is what the other one left, and the most common. */
	CMPI2R(SCRATCH2, 0, INVALID_REG);
	skip = B_CC(CC_EQ);
	/* The MIPS bits don't correspond exactly: 0 -> 0, 1 -> 3, 2 -> 1, 3 -> 2 */
	ANDI2R(SCRATCH1, SCRATCH2, 3, INVALID_REG);
	CMPI2R(SCRATCH1, 1, INVALID_REG);
	skip2 = B_CC(CC_NEQ);
	ADDI2R(SCRATCH2, SCRATCH2, 2, INVALID_REG);
	SetJumpTarget(skip2);
	skip2 = B_CC(CC_LE);
	SUBI2R(SCRATCH2, SCRATCH2, 1, INVALID_REG);
	SetJumpTarget(skip2);
	/* Bits 22 and 23 are the rounding mode, 24 is flush to zero. */
	MRS(SCRATCH1_64, FIELD_FPCR);
	ANDI2R(SCRATCH1, SCRATCH1, ~(7U << 22), INVALID_REG);
	ORR_S(SCRATCH1, SCRATCH1, SCRATCH2, ST_LSL, 22);
	MSR(FIELD_FPCR, SCRATCH1_64);
	SetJumpTarget(skip);
	RET();

	/* The function for cvt.w.s */
	update_rounding_mode = AlignCode16();
	load_state(SCRATCH2, (int)offsetof(MIPSState, fcr31));
	TSTI2R(SCRATCH2, 1 << 24, INVALID_REG);
	ANDI2R(SCRATCH2, SCRATCH2, 3, INVALID_REG);
	skip = B_CC(CC_EQ);
	ADDI2R(SCRATCH2, SCRATCH2, 4, INVALID_REG);
	SetJumpTarget(skip);
	MOVP2R(SCRATCH1_64, round_s0);
	LSL(SCRATCH2, SCRATCH2, 3);
	LDR_R(SCRATCH2_64, SCRATCH1_64, SCRATCH2, false);
	MOVP2R(SCRATCH1_64, &arm64_js.currentRoundingFunc);
	STR(INDEX_UNSIGNED, SCRATCH2_64, SCRATCH1_64, 0);
	RET();

	for (i = 0; i < 8; i++)
	{
		round_s0[i] = AlignCode16();
		/* A NaN is 0x7FFFFFFF. */
		FCMP(S0, S0);
		FCVTS(S0, S0, modes[i & 3]);
		skip = B_CC(CC_VC);
		MOVI2R(SCRATCH2, 0x7FFFFFFF);
		FMOV(S0, SCRATCH2);
		SetJumpTarget(skip);
		RET();
	}
}

static void write_fixed_code(void)
{
	FixupBranch to_core_state_check, to_dispatch, bail, bail_core_state, bad_core_state, no_block;
	const u8 *quit_loop, *start;

	code_space_begin(&space, GetMemoryProtectPageSize());
	start = AlignCodePage();

	save_static_regs = AlignCode16();
	store_state(DOWNCOUNTREG, (int)offsetof(MIPSState, downcount));
	gpr_write_save_statics();
	RET();

	load_static_regs = AlignCode16();
	gpr_write_load_statics();
	load_state(DOWNCOUNTREG, (int)offsetof(MIPSState, downcount));
	RET();

	write_rounding_code();

	enter_dispatcher = AlignCode16();
	ABI_PushRegisters(ALL_CALLEE_SAVED, ALL_CALLEE_SAVED_FP);
	MOVP2R(MEMBASEREG, g_memBase);
	MOVP2R(CTXREG, currentMIPS);
	MOVP2R(JITBASEREG, space.region);
	arm64_load_static_regs();
	load_state(SCRATCH1, (int)offsetof(MIPSState, pc));
	outer_loop_pc_in_scratch1 = code_ptr;
	arm64_mov_to_pc(SCRATCH1);
	outer_loop = code_ptr;
	/* That can change the downcount. */
	arm64_save_static_regs();
	arm64_restore_rounding(true);
	QuickCallFunction(SCRATCH1_64, FN(coretiming_advance));
	arm64_apply_rounding(true);
	arm64_load_static_regs();
	to_core_state_check = B();

	/* The flags are those of the downcount: on negative, not carry! */
	dispatcher_check_core_state = code_ptr;
	bail_core_state = B_CC(CC_MI);
	SetJumpTarget(to_core_state_check);
	write_cmp_core_state();
	bad_core_state = B_CC(CC_NEQ);
	to_dispatch = B();

	/* This leaves the flags alone. */
	dispatcher_pc_in_scratch1 = code_ptr;
	arm64_mov_to_pc(SCRATCH1);
	dispatcher = code_ptr;
	bail = B_CC(CC_MI);
	SetJumpTarget(to_dispatch);

	dispatcher_no_check = code_ptr;
	load_state(SCRATCH1, (int)offsetof(MIPSState, pc));
#ifdef MASKED_PSP_MEMORY
	ANDI2R(SCRATCH1, SCRATCH1, 0x3FFFFFFF, INVALID_REG);
#endif
	dispatcher_fetch = code_ptr;
	LDR_R(SCRATCH1, MEMBASEREG, SCRATCH1_64, false);
	LSR(SCRATCH2, SCRATCH1, 24);
	ANDI2R(SCRATCH1, SCRATCH1, 0x00FFFFFF, INVALID_REG);
	CMP_I(SCRATCH2, MIPS_EMUHACK_OPCODE >> 24, false);
	no_block = B_CC(CC_NEQ);
	ADD(SCRATCH1_64, JITBASEREG, SCRATCH1_64);
	BR(SCRATCH1_64);
	SetJumpTarget(no_block);

	arm64_save_static_regs();
	arm64_restore_rounding(true);
	QuickCallFunction(SCRATCH1_64, FN(jit_compile_at_pc));
	arm64_apply_rounding(true);
	arm64_load_static_regs();
	B_TO(dispatcher_no_check);

	SetJumpTarget(bail);
	SetJumpTarget(bail_core_state);
	write_cmp_core_state();
	B_CC_TO(CC_EQ, outer_loop);

	quit_loop = code_ptr;
	SetJumpTarget(bad_core_state);
	arm64_save_static_regs();
	arm64_restore_rounding(true);
	ABI_PopRegisters(ALL_CALLEE_SAVED, ALL_CALLEE_SAVED_FP);
	RET();

	crash_handler = code_ptr;
	MOVP2R(SCRATCH1_64, &coreState);
	MOVI2R(SCRATCH2, CORE_RUNTIME_ERROR);
	STR(INDEX_UNSIGNED, SCRATCH2, SCRATCH1_64, 0);
	B_TO(quit_loop);

	/* So that protecting blocks doesn't change this one's */
	end_of_fixed_code = AlignCodePage();
	FlushIcacheSection(start, code_ptr);
	code_space_end(&space);
}

/* What the instructions share */

void arm64_mov_to_pc(ARM64Reg reg)
{
	store_state(reg, (int)offsetof(MIPSState, pc));
}

void arm64_flush_prefixes(void)
{
	if (js_prefixes_in_memory(&arm64_js))
		return;
	if (arm64_js.prefixSFlag & JIT_PREFIX_DIRTY)
	{
		MOVI2R(SCRATCH1, arm64_js.prefixS);
		store_state(SCRATCH1, (int)offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_SPREFIX]));
		arm64_js.prefixSFlag &= ~JIT_PREFIX_DIRTY;
	}
	if (arm64_js.prefixTFlag & JIT_PREFIX_DIRTY)
	{
		MOVI2R(SCRATCH1, arm64_js.prefixT);
		store_state(SCRATCH1, (int)offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_TPREFIX]));
		arm64_js.prefixTFlag &= ~JIT_PREFIX_DIRTY;
	}
	if (arm64_js.prefixDFlag & JIT_PREFIX_DIRTY)
	{
		MOVI2R(SCRATCH1, arm64_js.prefixD);
		store_state(SCRATCH1, (int)offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_DPREFIX]));
		arm64_js.prefixDFlag &= ~JIT_PREFIX_DIRTY;
	}
	arm64_js.blockWrotePrefixes = true;
}

void arm64_flush_all(void)
{
	gpr_flush_all();
	fpr_flush_all();
	arm64_flush_prefixes();
}

void arm64_save_static_regs(void) { QuickCallFunction(SCRATCH2_64, save_static_regs); }
void arm64_load_static_regs(void) { QuickCallFunction(SCRATCH2_64, load_static_regs); }

void arm64_write_downcount(int offset, bool flags)
{
	const int cycles = arm64_js.downcountAmount + offset;

	if (flags)
		SUBSI2R(DOWNCOUNTREG, DOWNCOUNTREG, cycles, SCRATCH1);
	else
		SUBI2R(DOWNCOUNTREG, DOWNCOUNTREG, cycles, SCRATCH1);
}

/* If the game never set a mode there is nothing to do for these two. */
void arm64_restore_rounding(bool force)
{
	if (force || arm64_js.hasSetRounding)
		QuickCallFunction(SCRATCH2_64, restore_rounding_mode);
}

void arm64_apply_rounding(bool force)
{
	if (force || arm64_js.hasSetRounding)
		QuickCallFunction(SCRATCH2_64, apply_rounding_mode);
}

void arm64_update_rounding(u32 fcr31)
{
	/* This has to be known when the block is compiled, or it uses the wrong one. */
	if (fcr31 & 0x01000003)
		arm64_js.hasSetRounding = true;
	QuickCallFunction(SCRATCH2_64, update_rounding_mode);
}

void arm64_compile_delay_slot(int flags)
{
	const u32 op = mips_instruction_at(arm64_js.compilerPC + 4, false);

	/* Functions leave FLAGTEMPREG alone. */
	if (flags & DELAYSLOT_SAFE)
		MRS(FLAGTEMPREG, FIELD_NZCV);
	arm64_js.inDelaySlot = true;
	mips_compile_op(op, compile_funcs, NULL, &arm64_js);
	arm64_js.inDelaySlot = false;
	if (flags & DELAYSLOT_FLUSH)
		arm64_flush_all();
	if (flags & DELAYSLOT_SAFE)
		MSR(FIELD_NZCV, FLAGTEMPREG);
}

void arm64_eat_instruction(u32 op)
{
	if (mips_op_flags(op) & DELAYSLOT)
		ERROR_LOG(LOG_JIT, "Ate a branch op.");
	if (arm64_js.inDelaySlot)
		ERROR_LOG(LOG_JIT, "Ate an instruction inside a delay slot.");
	arm64_js.numInstructions++;
	arm64_js.compilerPC += 4;
	arm64_js.downcountAmount += mips_op_cycles(op);
}

void arm64_write_exit(u32 destination, int exit_num)
{
	JitBlock *b = arm64_js.curBlock;
	const JitBlock *next;

	/* A bad destination can be meant, as with breaks. */
	arm64_write_downcount(0, true);
	b->exitAddress[exit_num] = destination;
	b->exitPtrs[exit_num]    = code_ptr;

	next = jit_block_at(destination);
	if (next)
	{
		B_TO(next->checkedEntry);
		b->linkStatus[exit_num] = true;
	}
	else
	{
		MOVI2R(SCRATCH1, destination);
		B_TO(dispatcher_pc_in_scratch1);
	}
}

void arm64_write_exit_reg(ARM64Reg reg)
{
	/* TODO: If not fast memory, check for invalid address in reg and trigger exception. */
	arm64_mov_to_pc(reg);
	arm64_write_downcount(0, true);
	/* TODO: shouldn't need an indirect branch here... */
	B_TO(dispatcher);
}

void arm64_write_syscall_exit(void)
{
	arm64_write_downcount(0, true);
	B_TO(dispatcher_check_core_state);
}

void arm64_comp_DoNothing(void *jit, u32 op)
{
}

void arm64_comp_RunBlock(void *jit, u32 op)
{
	/* The dispatcher should catch us before we get here. */
	ERROR_LOG(LOG_JIT, "RunBlock should never be reached!");
}

/* Has the interpreter do it. */
void arm64_comp_Generic(void *jit, u32 op)
{
	const u64 info = mips_op_flags(op);

	arm64_flush_all();
	if (mips_op_function(op))
	{
		arm64_save_static_regs();
		/* TODO: Perhaps keep the rounding mode for interp? Should probably, right? */
		arm64_restore_rounding(false);
		MOVI2R(SCRATCH1, arm64_js.compilerPC);
		arm64_mov_to_pc(SCRATCH1);
		MOVI2R(W0, op);
		QuickCallFunction(SCRATCH2_64, FN(mips_interpret_current));
		arm64_apply_rounding(false);
		arm64_load_static_regs();
	}

	if ((info & IS_VFPU) && !(info & VFPU_NO_PREFIX))
	{
		/* If it does eat them, it'll happen in mips_compile_op. */
		if (!(info & OUT_EAT_PREFIX))
			js_prefix_unknown(&arm64_js);
		/* So that those in memory are written again */
		if (info & OUT_VFPU_PREFIX)
			arm64_js.blockWrotePrefixes = true;
	}
}

/* The first instruction of a function that is replaced, so this returns to ra. Calls that are inlined are handled by jal. */
void arm64_comp_ReplacementFunc(void *jit, u32 op)
{
	const ReplacementTableEntry *const entry = GetReplacementFunc(op & MIPS_EMUHACK_VALUE_MASK);
	const u32 original = mips_instruction_at(arm64_js.compilerPC, true);
	FixupBranch positive, done;

	if (!entry)
	{
		ERROR_LOG(LOG_HLE, "Invalid replacement op %08x at %08x", op, arm64_js.compilerPC);
		return;
	}
	/* From old savestates. It would never end. */
	if (original == op)
	{
		ERROR_LOG(LOG_HLE, "Replacement broken (savestate problem?): %08x at %08x", op, arm64_js.compilerPC);
		return;
	}

	arm64_flush_all();
	arm64_save_static_regs();
	arm64_restore_rounding(false);
	MOVI2R(SCRATCH1, arm64_js.compilerPC);
	arm64_mov_to_pc(SCRATCH1);
	/* It returns how many cycles it took. */
	QuickCallFunction(SCRATCH1_64, FN(entry->replaceFunc));
	arm64_apply_rounding(false);
	arm64_load_static_regs();

	if (entry->flags & (REPFLAG_HOOKENTER | REPFLAG_HOOKEXIT))
	{
		/* The function goes on as it is. Hooks don't take time. */
		mips_compile_op(original, compile_funcs, NULL, &arm64_js);
		return;
	}

	/* If it's negative it comes back here. */
	CMPI2R(W0, 0, INVALID_REG);
	positive = B_CC(CC_GE);
	NEG(W0, W0);
	load_state(W1, (int)offsetof(MIPSState, pc));
	done = B();
	SetJumpTarget(positive);
	load_state(W1, MIPS_REG_RA * 4);
	SetJumpTarget(done);
	SUBS(DOWNCOUNTREG, DOWNCOUNTREG, W0);
	arm64_write_exit_reg(W1);
	arm64_js.compiling = false;
}

/* The blocks */

static void write_block(u32 address, JitBlock *b)
{
	FixupBranch skip;

	js_begin(&arm64_js, address);
	arm64_js.curBlock = b;

	/* From a linked block, with the flags of its downcount: nothing left to run */
	b->checkedEntry = code_ptr;
	MOVI2R(SCRATCH1, arm64_js.blockStart);
	skip = B_CC(CC_GE);
	B_TO(outer_loop_pc_in_scratch1);
	SetJumpTarget(skip);

	b->normalEntry = code_ptr;
	gpr_start();
	fpr_start();

	while (arm64_js.compiling)
	{
		const u32 op = mips_instruction_at(arm64_js.compilerPC, false);

		gpr_set_pc(arm64_js.compilerPC);
		arm64_js.downcountAmount += mips_op_cycles(op);
		mips_compile_op(op, compile_funcs, NULL, &arm64_js);
		arm64_js.compilerPC += 4;
		arm64_js.numInstructions++;

		/* In case we get a bunch of really large jit ops without a lot of branching */
		if (space.region + space.size - code_ptr < 0x800 || arm64_js.numInstructions >= MAX_BLOCK_INSTRUCTIONS)
		{
			arm64_flush_all();
			arm64_write_exit(arm64_js.compilerPC, arm64_js.nextExit++);
			arm64_js.compiling = false;
		}
	}

	b->codeSize     = (u32)(code_ptr - b->normalEntry);
	b->originalSize = arm64_js.numInstructions;
}

static void arm64_clear(void *jit)
{
	jit_blocks_clear();
	/* Breakpoints */
	code_space_clear(&space, end_of_fixed_code - space.region, 0xD4200000);
	FlushIcacheSection(end_of_fixed_code, space.region + space.size);
}

static void arm64_compile(void *jit, u32 address)
{
	bool again;

	if (!IsValid4AlignedAddress(address))
	{
		Core_ExecException(address, address, EXEC_EXCEPTION_JUMP);
		return;
	}

	if (code_space_left(&space) < 0x10000 || jit_blocks_full())
		arm64_clear(jit);
	do
	{
		JitBlock *b;
		const u8 *start;

		code_space_begin(&space, MAX_BLOCK_INSTRUCTIONS * 16);
		start = code_ptr;
		b     = jit_block_add(address);
		write_block(address, b);
		jit_block_finish(b, true);
		FlushIcacheSection(start, code_ptr);
		code_space_end(&space);

		again = js_wrong_assumptions(&arm64_js, address);
		if (again)
			arm64_clear(jit);
	} while (again);
}

/* Code that is there already is written again between these. */
static u8 *patch_before;

static void patch_begin(const u8 *code, int size)
{
	patch_before = code_ptr;
	if (PlatformIsWXExclusive())
		ProtectMemoryPages(code, size, MEM_PROT_READ | MEM_PROT_WRITE);
	code_ptr      = (u8 *)code;
	code_writable = space.writable;
}

static void patch_end(const u8 *code, int size)
{
	FlushIcacheSection(code, code_ptr);
	code_ptr = patch_before;
	if (PlatformIsWXExclusive())
		ProtectMemoryPages(code, size, MEM_PROT_READ | MEM_PROT_EXEC);
}

static void arm64_link(void *jit, u8 *exit, const u8 *entry)
{
	patch_begin(exit, 32);
	/* What was there after it isn't used any more. */
	B_TO(entry);
	patch_end(exit, 32);
}

static void arm64_unlink(void *jit, const u8 *entry, u32 address)
{
	/* Blocks that were linked to it only come through this entry. They go to the dispatcher then: not entirely ideal,
	 * but .. works. */
	patch_begin(entry, 16);
	MOVI2R(SCRATCH1, address);
	B_TO(dispatcher_pc_in_scratch1);
	patch_end(entry, 16);
}

/* For the rest of the core */

static void arm64_destroy(void *jit)
{
	jit_blocks_shutdown();
	code_space_free(&space);
}

static void arm64_run(void *jit)
{
	((void (*)(void))(uintptr_t)enter_dispatcher)();
}

static void arm64_invalidate(void *jit, u32 address, u32 length)
{
	jit_blocks_invalidate(address, length);
}

static void arm64_update_fcr31(void *jit)
{
	arm64_js.currentRoundingFunc = round_s0[currentMIPS->fcr31 & 3];
}

static u32 arm64_original_op(void *jit, u32 op)
{
	return jit_blocks_original_op(op);
}

static void arm64_do_state(void *jit, struct PointerWrap *p)
{
	js_do_state(&arm64_js, p);
}

static void arm64_take_out_blocks(void *jit)
{
	jit_blocks_take_out();
}

static void arm64_put_back_blocks(void *jit)
{
	jit_blocks_put_back();
}

static bool arm64_has_code(void *jit, const void *code)
{
	return code_space_has(&space, code);
}

static bool arm64_is_dispatching(void *jit, const void *code)
{
	return code == dispatcher_fetch;
}

static const void *arm64_crash_handler(void *jit)
{
	return crash_handler;
}

static bool arm64_describe(void *jit, const void *code, char *out, size_t size)
{
	const JitBlock *block;

	if (!code_space_has(&space, code))
		return false;
	block = jit_block_of_code((const u8 *)code);
	if (block)
		snprintf(out, size, "(block at %08x)", block->originalAddress);
	else
		snprintf(out, size, "%s", (const u8 *)code < end_of_fixed_code ? "(dispatcher)" : "(unknown or deleted block)");
	return true;
}

void jit_create_native(void)
{
	static const jit_ops_t arm64_ops =
	{
		arm64_destroy,
		arm64_run,
		arm64_compile,
		arm64_clear,
		arm64_invalidate,
		arm64_update_fcr31,
		arm64_original_op,
		arm64_do_state,
		arm64_take_out_blocks,
		arm64_put_back_blocks,
		arm64_has_code,
		arm64_is_dispatching,
		arm64_crash_handler,
		arm64_describe
	};

	js_init(&arm64_js, mips_has_default_prefix(currentMIPS));
#ifdef MASKED_PSP_MEMORY
	arm64_pointerify = false;
#else
	arm64_pointerify = ((uintptr_t)g_memBase & 0xFFFFFFFF) == 0;
#endif
#ifdef HAVE_SWITCH_CODE
	if (!switch_code_available())
	{
		ir_jit_create();
		return;
	}
#endif
	/* A branch reaches 128 MB. */
	if (!code_space_alloc(&space, 16 * 1024 * 1024))
	{
		ir_jit_create();
		return;
	}
	jit_blocks_init(NULL, space.region, arm64_link, arm64_unlink);
	write_fixed_code();
	arm64_update_fcr31(NULL);
	jit_set(&arm64_ops, NULL);
}

#endif
