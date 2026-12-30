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
#if PPSSPP_ARCH(ARM)

#include <stdio.h>
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MIPS/ARM/ArmJit.h"
#include "Core/MIPS/ARM/ArmRegCache.h"
#include "Core/MIPS/ARM/ArmRegCacheFPU.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MemMapC.h"

JitState arm_js;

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
/* These are called, and leave SCRATCH1 alone. */
static const u8 *restore_rounding_mode;
static const u8 *apply_rounding_mode;
static const u8 *crash_handler;
static const u8 *end_of_fixed_code;

static const mips_compile_func_t compile_funcs[COMPILE_COUNT] =
{
	NULL
#define X(name) , arm_comp_##name
	COMPILE_LIST(X)
#undef X
};

static void load_state(ARMReg reg, int offset) { LDR(reg, CTXREG, offset); }
static void store_state(ARMReg reg, int offset) { STR(reg, CTXREG, offset); }

/* CMP with zero */
static void write_cmp_core_state(void)
{
	MOVP2R(SCRATCH1, &coreState);
	LDR(SCRATCH1, SCRATCH1, 0);
	CMP(SCRATCH1, IMM(0));
}

static void write_rounding_code(void)
{
	/* The rounding mode is bits 22 and 23, flush-to-zero bit 24. */
	const Operand2 mode_bits = AssumeMakeOperand2(7 << 22);
	FixupBranch skip;

	/* Nearest, and no flush-to-zero. LR is SCRATCH2. */
	restore_rounding_mode = AlignCode16();
	PUSH(1 << R_LR);
	VMRS(SCRATCH2);
	BIC(SCRATCH2, SCRATCH2, mode_bits);
	VMSR(SCRATCH2);
	POP(1 << R_PC);

	apply_rounding_mode = AlignCode16();
	PUSH(1 << SCRATCH1 | 1 << R_LR);
	load_state(SCRATCH2, (int)offsetof(MIPSState, fcr31));
	TST(SCRATCH2, AssumeMakeOperand2(1 << 24));
	AND(SCRATCH2, SCRATCH2, IMM(3));
	SetCC(CC_NEQ);
	ADD(SCRATCH2, SCRATCH2, IMM(4));
	SetCC(CC_AL);
	/* 0 is what the other one left, and the most common. */
	CMP(SCRATCH2, IMM(0));
	skip = B_CC(CC_EQ);
	/* The MIPS bits don't correspond exactly: 0 -> 0, 1 -> 3, 2 -> 1, 3 -> 2 */
	AND(SCRATCH1, SCRATCH2, IMM(3));
	CMP(SCRATCH1, IMM(1));
	SetCC(CC_EQ);
	ADD(SCRATCH2, SCRATCH2, IMM(2));
	SetCC(CC_GT);
	SUB(SCRATCH2, SCRATCH2, IMM(1));
	SetCC(CC_AL);
	VMRS(SCRATCH1);
	BIC(SCRATCH1, SCRATCH1, mode_bits);
	ORR(SCRATCH1, SCRATCH1, SHIFT(SCRATCH2, ST_LSL, 22));
	VMSR(SCRATCH1);
	SetJumpTarget(skip);
	POP(1 << SCRATCH1 | 1 << R_PC);
}

/* R4 to R11, which the callee saves */
#define SAVED_REGS 0x0FF0U

static void write_fixed_code(void)
{
	FixupBranch to_core_state_check, to_dispatch, bail, bail_core_state, bad_core_state;
	const u8 *quit_loop, *start;

	code_space_begin(&space, GetMemoryProtectPageSize());
	start = AlignCodePage();
	write_rounding_code();

	enter_dispatcher = AlignCode16();
	/* These are nine registers, and the stack is aligned to 8 bytes. */
	PUSH(SAVED_REGS | 1U << R_LR);
	SUB(R_SP, R_SP, IMM(4));
	VPUSH(D8, 8);
	MOVP2R(MEMBASEREG, g_memBase);
	MOVP2R(CTXREG, currentMIPS);
	MOVP2R(JITBASEREG, space.region);
	arm_restore_downcount();
	load_state(SCRATCH1, (int)offsetof(MIPSState, pc));
	outer_loop_pc_in_scratch1 = code_ptr;
	arm_mov_to_pc(SCRATCH1);
	outer_loop = code_ptr;
	/* That can change the downcount. */
	arm_save_downcount();
	arm_restore_rounding(true);
	QuickCallFunction(R1, FN(coretiming_advance));
	arm_apply_rounding(true);
	arm_restore_downcount();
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
	arm_mov_to_pc(SCRATCH1);
	dispatcher = code_ptr;
	bail = B_CC(CC_MI);
	SetJumpTarget(to_dispatch);

	dispatcher_no_check = code_ptr;
	load_state(SCRATCH1, (int)offsetof(MIPSState, pc));
	/* TODO: In practice, do we ever run code from uncached space (| 0x40000000)? If not, we can remove this BIC. */
	BIC(SCRATCH1, SCRATCH1, IMM_ROT(0xC0, 4));
	dispatcher_fetch = code_ptr;
	LDR_R(SCRATCH1, MEMBASEREG, SCRATCH1);
	AND(R1, SCRATCH1, IMM_ROT(0xFF, 4));
	BIC(SCRATCH1, SCRATCH1, IMM_ROT(0xFF, 4));
	CMP(R1, IMM_ROT(MIPS_EMUHACK_OPCODE >> 24, 4));
	SetCC(CC_EQ);
#if PPSSPP_PLATFORM(IOS)
	/* There it is volatile. */
	MOVP2R(JITBASEREG, space.region);
#endif
	ADD(SCRATCH1, SCRATCH1, JITBASEREG);
	BX(SCRATCH1);
	SetCC(CC_AL);

	arm_save_downcount();
	arm_restore_rounding(true);
	QuickCallFunction(R1, FN(jit_compile_at_pc));
	arm_apply_rounding(true);
	arm_restore_downcount();
	B_TO(dispatcher_no_check);

	SetJumpTarget(bail);
	SetJumpTarget(bail_core_state);
	write_cmp_core_state();
	B_CC_TO(CC_EQ, outer_loop);

	quit_loop = code_ptr;
	SetJumpTarget(bad_core_state);
	arm_save_downcount();
	arm_restore_rounding(true);
	VPOP(D8, 8);
	ADD(R_SP, R_SP, IMM(4));
	POP(SAVED_REGS | 1U << R_PC);

	crash_handler = code_ptr;
	MOVP2R(R0, &coreState);
	MOVI2R(R1, CORE_RUNTIME_ERROR);
	STR(R1, R0, 0);
	B_TO(quit_loop);

	/* So that protecting blocks doesn't change this one's */
	end_of_fixed_code = AlignCodePage();
	FlushIcacheSection(start, code_ptr);
	code_space_end(&space);
}

/* What the instructions share */

void arm_mov_to_pc(ARMReg reg)
{
	store_state(reg, (int)offsetof(MIPSState, pc));
}

void arm_flush_prefixes(void)
{
	if (js_prefixes_in_memory(&arm_js))
		return;
	if (arm_js.prefixSFlag & JIT_PREFIX_DIRTY)
	{
		gpr_write_imm(SCRATCH1, arm_js.prefixS);
		store_state(SCRATCH1, (int)offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_SPREFIX]));
		arm_js.prefixSFlag &= ~JIT_PREFIX_DIRTY;
	}
	if (arm_js.prefixTFlag & JIT_PREFIX_DIRTY)
	{
		gpr_write_imm(SCRATCH1, arm_js.prefixT);
		store_state(SCRATCH1, (int)offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_TPREFIX]));
		arm_js.prefixTFlag &= ~JIT_PREFIX_DIRTY;
	}
	if (arm_js.prefixDFlag & JIT_PREFIX_DIRTY)
	{
		gpr_write_imm(SCRATCH1, arm_js.prefixD);
		store_state(SCRATCH1, (int)offsetof(MIPSState, vfpuCtrl[VFPU_CTRL_DPREFIX]));
		arm_js.prefixDFlag &= ~JIT_PREFIX_DIRTY;
	}
	arm_js.blockWrotePrefixes = true;
}

void arm_flush_all(void)
{
	gpr_flush_all();
	fpr_flush_all();
	arm_flush_prefixes();
}

void arm_save_downcount(void) { store_state(DOWNCOUNTREG, (int)offsetof(MIPSState, downcount)); }
void arm_restore_downcount(void) { load_state(DOWNCOUNTREG, (int)offsetof(MIPSState, downcount)); }

void arm_write_downcount(int offset)
{
	const int cycles = arm_js.downcountAmount + offset;
	Operand2 op2;

	/* The registers may have values still. */
	if (!TryMakeOperand2(cycles, &op2))
	{
		MOVI2R(SCRATCH2, cycles);
		op2 = SCRATCH2;
	}
	SUBS(DOWNCOUNTREG, DOWNCOUNTREG, op2);
}

/* If the game never set a mode there is nothing to do for these two. */
void arm_restore_rounding(bool force)
{
	if (force || arm_js.hasSetRounding)
		QuickCallFunction(R1, restore_rounding_mode);
}

void arm_apply_rounding(bool force)
{
	if (force || arm_js.hasSetRounding)
		QuickCallFunction(R1, apply_rounding_mode);
}

void arm_update_rounding(u32 fcr31)
{
	/* This has to be known when the block is compiled, or it uses the wrong one. */
	if (fcr31 & 0x01000003)
		arm_js.hasSetRounding = true;
}

void arm_compile_delay_slot(int flags)
{
	const u32 op = mips_instruction_at(arm_js.compilerPC + 4, false);

	/* Functions leave FLAGTEMPREG alone. */
	if (flags & DELAYSLOT_SAFE)
		MRS(FLAGTEMPREG);
	arm_js.inDelaySlot = true;
	mips_compile_op(op, compile_funcs, NULL, &arm_js);
	arm_js.inDelaySlot = false;
	if (flags & DELAYSLOT_FLUSH)
		arm_flush_all();
	if (flags & DELAYSLOT_SAFE)
		MSR(FLAGTEMPREG);
}

void arm_eat_instruction(u32 op)
{
	if (mips_op_flags(op) & DELAYSLOT)
		ERROR_LOG(LOG_JIT, "Ate a branch op.");
	if (arm_js.inDelaySlot)
		ERROR_LOG(LOG_JIT, "Ate an instruction inside a delay slot.");
	arm_js.numInstructions++;
	arm_js.compilerPC += 4;
	arm_js.downcountAmount += mips_op_cycles(op);
}

void arm_write_exit(u32 destination, int exit_num)
{
	JitBlock *b = arm_js.curBlock;
	const JitBlock *next;

	/* A bad destination can be meant, as with breaks. */
	arm_write_downcount(0);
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
		gpr_write_imm(SCRATCH1, destination);
		B_TO(dispatcher_pc_in_scratch1);
	}
}

void arm_write_exit_reg(ARMReg reg)
{
	/* TODO: If not fast memory, check for invalid address in reg and trigger exception. */
	arm_mov_to_pc(reg);
	arm_write_downcount(0);
	/* TODO: shouldn't need an indirect branch here... */
	B_TO(dispatcher);
}

void arm_write_syscall_exit(void)
{
	arm_write_downcount(0);
	B_TO(dispatcher_check_core_state);
}

void arm_comp_DoNothing(void *jit, u32 op)
{
}

void arm_comp_RunBlock(void *jit, u32 op)
{
	/* The dispatcher should catch us before we get here. */
	ERROR_LOG(LOG_JIT, "RunBlock should never be reached!");
}

/* Has the interpreter do it. */
void arm_comp_Generic(void *jit, u32 op)
{
	const u64 info = mips_op_flags(op);

	arm_flush_all();
	if (mips_op_function(op))
	{
		arm_save_downcount();
		/* TODO: Perhaps keep the rounding mode for interp? Should probably, right? */
		arm_restore_rounding(false);
		MOVI2R(SCRATCH1, arm_js.compilerPC);
		arm_mov_to_pc(SCRATCH1);
		MOVI2R(R0, op);
		QuickCallFunction(R1, FN(mips_interpret_current));
		arm_apply_rounding(false);
		arm_restore_downcount();
	}

	if ((info & IS_VFPU) && !(info & VFPU_NO_PREFIX))
	{
		/* If it does eat them, it'll happen in mips_compile_op. */
		if (!(info & OUT_EAT_PREFIX))
			js_prefix_unknown(&arm_js);
		/* So that those in memory are written again */
		if (info & OUT_VFPU_PREFIX)
			arm_js.blockWrotePrefixes = true;
	}
}

/* The first instruction of a function that is replaced, so this returns to ra. Calls that are inlined are handled by jal. */
void arm_comp_ReplacementFunc(void *jit, u32 op)
{
	const ReplacementTableEntry *const entry = GetReplacementFunc(op & MIPS_EMUHACK_VALUE_MASK);
	const u32 original = mips_instruction_at(arm_js.compilerPC, true);
	FixupBranch positive, done;

	if (!entry)
	{
		ERROR_LOG(LOG_HLE, "Invalid replacement op %08x at %08x", op, arm_js.compilerPC);
		return;
	}
	/* From old savestates. It would never end. */
	if (original == op)
	{
		ERROR_LOG(LOG_HLE, "Replacement broken (savestate problem?): %08x at %08x", op, arm_js.compilerPC);
		return;
	}

	arm_flush_all();
	arm_save_downcount();
	arm_restore_rounding(false);
	MOVI2R(SCRATCH1, arm_js.compilerPC);
	arm_mov_to_pc(SCRATCH1);
	/* It returns how many cycles it took. */
	QuickCallFunction(R1, FN(entry->replaceFunc));
	arm_apply_rounding(false);
	arm_restore_downcount();

	if (entry->flags & (REPFLAG_HOOKENTER | REPFLAG_HOOKEXIT))
	{
		/* The function goes on as it is. Hooks don't take time. */
		mips_compile_op(original, compile_funcs, NULL, &arm_js);
		return;
	}

	/* If it's negative it comes back here. */
	CMP(R0, IMM(0));
	positive = B_CC(CC_GE);
	RSB(R0, R0, IMM(0));
	load_state(R1, (int)offsetof(MIPSState, pc));
	done = B();
	SetJumpTarget(positive);
	load_state(R1, MIPS_REG_RA * 4);
	SetJumpTarget(done);
	SUBS(DOWNCOUNTREG, DOWNCOUNTREG, R0);
	arm_write_exit_reg(R1);
	arm_js.compiling = false;
}

/* The blocks */

static void write_block(u32 address, JitBlock *b)
{
	js_begin(&arm_js, address);
	arm_js.curBlock = b;

	/* From a linked block, with the flags of its downcount: nothing left to run */
	b->checkedEntry = code_ptr;
	SetCC(CC_LT);
	MOVI2R(SCRATCH1, arm_js.blockStart);
	B_TO(outer_loop_pc_in_scratch1);
	SetCC(CC_AL);

	b->normalEntry = code_ptr;
	gpr_start();
	fpr_start();

	while (arm_js.compiling)
	{
		const u32 op = mips_instruction_at(arm_js.compilerPC, false);

		gpr_set_pc(arm_js.compilerPC);
		arm_js.downcountAmount += mips_op_cycles(op);
		mips_compile_op(op, compile_funcs, NULL, &arm_js);
		arm_js.compilerPC += 4;
		arm_js.numInstructions++;

		/* In case we get a bunch of really large jit ops without a lot of branching */
		if (space.region + space.size - code_ptr < 0x800 || arm_js.numInstructions >= MAX_BLOCK_INSTRUCTIONS)
		{
			arm_flush_all();
			arm_write_exit(arm_js.compilerPC, arm_js.nextExit++);
			arm_js.compiling = false;
		}
	}

	b->codeSize     = (u32)(code_ptr - b->normalEntry);
	b->originalSize = arm_js.numInstructions;
}

static void arm_clear(void *jit)
{
	jit_blocks_clear();
	/* Breakpoints */
	code_space_clear(&space, end_of_fixed_code - space.region, 0xE1200070);
	FlushIcacheSection(end_of_fixed_code, space.region + space.size);
}

static void arm_compile(void *jit, u32 address)
{
	bool again;

	if (!IsValid4AlignedAddress(address))
	{
		Core_ExecException(address, address, EXEC_EXCEPTION_JUMP);
		return;
	}

	if (code_space_left(&space) < 0x10000 || jit_blocks_full())
		arm_clear(jit);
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

		again = js_wrong_assumptions(&arm_js, address);
		if (again)
			arm_clear(jit);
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

static void arm_link(void *jit, u8 *exit, const u8 *entry)
{
	patch_begin(exit, 32);
	/* What was there after it isn't used any more. */
	B_TO(entry);
	patch_end(exit, 32);
}

static void arm_unlink(void *jit, const u8 *entry, u32 address)
{
	/* Blocks that were linked to it only come through this entry. They go to the dispatcher then: not entirely ideal,
	 * but .. works. */
	patch_begin(entry, 16);
	MOVI2R(SCRATCH1, address);
	B_TO(dispatcher_pc_in_scratch1);
	patch_end(entry, 16);
}

/* For the rest of the core */

static void arm_destroy(void *jit)
{
	jit_blocks_shutdown();
	code_space_free(&space);
}

static void arm_run(void *jit)
{
	((void (*)(void))(uintptr_t)enter_dispatcher)();
}

static void arm_invalidate(void *jit, u32 address, u32 length)
{
	jit_blocks_invalidate(address, length);
}

static void arm_update_fcr31(void *jit)
{
	/* The code reads it when it's entered. */
}

static u32 arm_original_op(void *jit, u32 op)
{
	return jit_blocks_original_op(op);
}

static void arm_do_state(void *jit, struct PointerWrap *p)
{
	js_do_state(&arm_js, p);
}

static void arm_take_out_blocks(void *jit)
{
	jit_blocks_take_out();
}

static void arm_put_back_blocks(void *jit)
{
	jit_blocks_put_back();
}

static bool arm_has_code(void *jit, const void *code)
{
	return code_space_has(&space, code);
}

static bool arm_is_dispatching(void *jit, const void *code)
{
	return code == dispatcher_fetch;
}

static const void *arm_crash_handler(void *jit)
{
	return crash_handler;
}

static bool arm_describe(void *jit, const void *code, char *out, size_t size)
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
	static const jit_ops_t arm_ops =
	{
		arm_destroy,
		arm_run,
		arm_compile,
		arm_clear,
		arm_invalidate,
		arm_update_fcr31,
		arm_original_op,
		arm_do_state,
		arm_take_out_blocks,
		arm_put_back_blocks,
		arm_has_code,
		arm_is_dispatching,
		arm_crash_handler,
		arm_describe
	};

	js_init(&arm_js, mips_has_default_prefix(currentMIPS));
	/* A branch reaches 32 MB. */
	if (!code_space_alloc(&space, 16 * 1024 * 1024))
	{
		ir_jit_create();
		return;
	}
	jit_blocks_init(NULL, space.region, arm_link, arm_unlink);
	write_fixed_code();
	jit_set(&arm_ops, NULL);
}

#endif
