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


/* TODO: Implement https://github.com/dolphin-emu/dolphin/pull/1025/commits/b597ec3e081a289d9ac782586617a876535183d6 . */

#include <retro_posix_source.h>
#include "ppsspp_config.h"
#if PPSSPP_ARCH(X86) || PPSSPP_ARCH(AMD64)

#include <stdio.h>
#include <string.h>
#include <retro_miscellaneous.h>
#include "Common/ABI.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Common/Thunk.h"
#include "Core/Config.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/x86/Jit.h"
#include "Core/MIPS/x86/JitSafeMem.h"
#include "Core/MIPS/x86/RegCache.h"
#include "Core/MIPS/x86/RegCacheFPU.h"

/* What is in the registers all the time:
 * eax: scratch for everyone
 * x86: ebp: the state, from the first FPU register on
 * x64: rbx: the guest's memory, r14: the state, r15: the start of the code, if that isn't in the lower 2 GB */

/* An exit is 15 bytes on 32-bit and 64-bit: mov, pc, destination, jmp and destination. */
#define BLOCK_EXIT_SIZE 15

JitState x86_js;
JitOptions x86_jo;

static code_space_t space;
/* The dispatcher and what goes with it. Its entries, from the most to do to the least: */
static const u8 *enter_dispatcher;
static const u8 *outer_loop;
static const u8 *dispatcher_check_core_state;
static const u8 *dispatcher; /* The flags are those of the downcount. */
static const u8 *dispatcher_no_check;
static const u8 *dispatcher_in_eax_no_check;
static const u8 *dispatcher_fetch;
static const u8 *restore_rounding_mode;
static const u8 *apply_rounding_mode;
static const u8 *crash_handler;
static const u8 *end_of_fixed_code;

static const mips_compile_func_t compile_funcs[COMPILE_COUNT] =
{
	NULL
#define X(name) , x86_comp_##name
	COMPILE_LIST(X)
#undef X
};

/* CMP with the core state, clobbers temp */
static void cmp_core_state(X64Reg temp, int value)
{
	if (RipAccessible(&coreState))
		CMP(32, M(&coreState), Imm32((u32)value));
	else
	{
		MOV(PTRBITS, R(temp), ImmPtr(&coreState));
		CMP(32, MatR(temp), Imm32((u32)value));
	}
}

static void write_fixed_code(void)
{
	FixupBranch skip, skip2, skip3, to_core_state_check, to_dispatch, not_found;
	FixupBranch bail, bail_core_state, bad_core_state;
	const u8 *quit_loop;

	code_space_begin(&space, GetMemoryProtectPageSize());
	AlignCodePage();

	/* The rounding mode and flush-to-zero bits back to 0 */
	restore_rounding_mode = AlignCode16();
	STMXCSR(MIPSSTATE_VAR(temp));
	AND(32, MIPSSTATE_VAR(temp), Imm32(~(7U << 13)));
	LDMXCSR(MIPSSTATE_VAR(temp));
	RET();

	apply_rounding_mode = AlignCode16();
	MOV(32, R(EAX), MIPSSTATE_VAR(fcr31));
	AND(32, R(EAX), Imm32(0x01000003));
	/* 0 (nearest, no flush) is what the other one left, and the most common. */
	skip = J_CC(CC_Z, false);
	STMXCSR(MIPSSTATE_VAR(temp));
	/* The MIPS bits don't correspond exactly: 0 -> 0, 1 -> 3, 2 -> 2, 3 -> 1 */
	TEST(8, R(AL), Imm8(1));
	skip2 = J_CC(CC_Z, false);
	XOR(32, R(EAX), Imm8(2));
	SetJumpTarget(skip2);
	SHL(32, R(EAX), Imm8(13));
	/* Bits 13 and 14 are the rounding mode, 15 is flush to zero. */
	AND(32, MIPSSTATE_VAR(temp), Imm32(~(7U << 13)));
	OR(32, MIPSSTATE_VAR(temp), R(EAX));
	TEST(32, MIPSSTATE_VAR(fcr31), Imm32(1 << 24));
	skip3 = J_CC(CC_Z, false);
	OR(32, MIPSSTATE_VAR(temp), Imm32(1 << 15));
	SetJumpTarget(skip3);
	LDMXCSR(MIPSSTATE_VAR(temp));
	SetJumpTarget(skip);
	RET();

	enter_dispatcher = AlignCode16();
	ABI_PushAllCalleeSavedRegsAndAdjustStack();
#if PPSSPP_ARCH(AMD64)
	MOV(64, R(MEMBASEREG), ImmPtr(g_memBase));
	if ((uintptr_t)space.region > 0x7FFFFFFF)
	{
		MOV(64, R(JITBASEREG), ImmPtr(space.region));
		x86_jo.reserveR15ForAsm = true;
	}
#endif
	MOV(PTRBITS, R(CTXREG), ImmPtr(&currentMIPS->f[0]));

	outer_loop = code_ptr;
	x86_restore_rounding(true);
	ABI_CallFunction(FN(coretiming_advance));
	x86_apply_rounding(true);
	to_core_state_check = J(false);

	/* The flags are those of the downcount here too. It ends when it's negative, not with the carry. */
	dispatcher_check_core_state = code_ptr;
	bail_core_state = J_CC(CC_S, true);
	SetJumpTarget(to_core_state_check);
	cmp_core_state(RAX, 0);
	bad_core_state = J_CC(CC_NZ, true);
	to_dispatch = J(false);

	dispatcher = code_ptr;
	bail = J_CC(CC_S, true);
	SetJumpTarget(to_dispatch);
	dispatcher_no_check = code_ptr;
	MOV(32, R(EAX), MIPSSTATE_VAR(pc));
	dispatcher_in_eax_no_check = code_ptr;
#ifdef MASKED_PSP_MEMORY
	AND(32, R(EAX), Imm32(MEMVIEW32_MASK));
#endif
	dispatcher_fetch = code_ptr;
#if PPSSPP_ARCH(X86)
	MOV(32, R(EAX), MDisp(EAX, (int)(uintptr_t)g_memBase));
#else
	MOV(32, R(EAX), MComplex(MEMBASEREG, RAX, SCALE_1, 0));
#endif
	MOV(32, R(EDX), R(EAX));
	SHR(32, R(EDX), Imm8(24));
	CMP(32, R(EDX), Imm8(MIPS_EMUHACK_OPCODE >> 24));
	not_found = J_CC(CC_NE, false);
	/* The instruction has where the block's code is. */
	AND(32, R(EAX), Imm32(MIPS_EMUHACK_VALUE_MASK));
#if PPSSPP_ARCH(X86)
	ADD(32, R(EAX), ImmPtr(space.region));
#else
	if (x86_jo.reserveR15ForAsm)
		ADD(64, R(RAX), R(JITBASEREG));
	else
		ADD(64, R(EAX), Imm32((u32)(uintptr_t)space.region));
#endif
	JMPptr(R(EAX));
	SetJumpTarget(not_found);

	/* There is none. Afterwards there is. */
	x86_restore_rounding(true);
	ABI_CallFunction(FN(jit_compile_at_pc));
	x86_apply_rounding(true);
	JMP(dispatcher_no_check, true);

	SetJumpTarget(bail);
	SetJumpTarget(bail_core_state);
	cmp_core_state(RAX, 0);
	J_CC_TO(CC_Z, outer_loop, true);

	quit_loop = code_ptr;
	SetJumpTarget(bad_core_state);
	x86_restore_rounding(true);
	ABI_PopAllCalleeSavedRegsAndAdjustStack();
	RET();

	crash_handler = code_ptr;
	if (RipAccessible(&coreState))
		MOV(32, M(&coreState), Imm32(CORE_RUNTIME_ERROR));
	else
	{
		MOV(PTRBITS, R(RAX), ImmPtr(&coreState));
		MOV(32, MatR(RAX), Imm32(CORE_RUNTIME_ERROR));
	}
	JMP(quit_loop, true);

	/* On a page of its own, it never has to be written to again. */
	end_of_fixed_code = AlignCodePage();
	code_space_end(&space);
}

/* The instructions' own */

void x86_flush_prefixes(void)
{
	if (js_prefixes_in_memory(&x86_js))
		return;

	if (x86_js.prefixSFlag & JIT_PREFIX_DIRTY)
	{
		MOV(32, MIPSSTATE_VAR(vfpuCtrl[VFPU_CTRL_SPREFIX]), Imm32(x86_js.prefixS));
		x86_js.prefixSFlag &= ~JIT_PREFIX_DIRTY;
	}
	if (x86_js.prefixTFlag & JIT_PREFIX_DIRTY)
	{
		MOV(32, MIPSSTATE_VAR(vfpuCtrl[VFPU_CTRL_TPREFIX]), Imm32(x86_js.prefixT));
		x86_js.prefixTFlag &= ~JIT_PREFIX_DIRTY;
	}
	if (x86_js.prefixDFlag & JIT_PREFIX_DIRTY)
	{
		MOV(32, MIPSSTATE_VAR(vfpuCtrl[VFPU_CTRL_DPREFIX]), Imm32(x86_js.prefixD));
		x86_js.prefixDFlag &= ~JIT_PREFIX_DIRTY;
	}
	x86_js.blockWrotePrefixes = true;
}

void x86_flush_all(void)
{
	gpr_flush();
	fpr_flush();
	x86_flush_prefixes();
}

void x86_write_downcount(int offset)
{
	const int downcount = x86_js.downcountAmount + offset;

	SUB(32, MIPSSTATE_VAR(downcount), downcount > 127 ? Imm32((u32)downcount) : Imm8(downcount));
}

/* A game that has never set an interesting mode doesn't need these. */
void x86_restore_rounding(bool force)
{
	if (force || x86_js.hasSetRounding)
		CALL(restore_rounding_mode);
}

void x86_apply_rounding(bool force)
{
	if (force || x86_js.hasSetRounding)
		CALL(apply_rounding_mode);
}

void x86_update_rounding(u32 fcr31)
{
	/* It has to be known when it's compiled, or this block will use the wrong mode. */
	if (fcr31 & 0x01000003)
		x86_js.hasSetRounding = true;
}

static void save_flags(void)
{
	PUSHF();
#if PPSSPP_ARCH(AMD64)
	/* It would misalign the stack. However there might be a cheaper solution than this. */
	POP(EAX);
	MOV(64, MIPSSTATE_VAR(saved_flags), R(EAX));
#endif
}

static void load_flags(void)
{
#if PPSSPP_ARCH(AMD64)
	MOV(64, R(EAX), MIPSSTATE_VAR(saved_flags));
	PUSH(EAX);
#endif
	POPF();
}

void x86_compile_delay_slot(int flags)
{
	if (flags & DELAYSLOT_SAFE)
		save_flags();

	x86_js.inDelaySlot = true;
	mips_compile_op(mips_instruction_at(x86_js.compilerPC + 4, false), compile_funcs, NULL, &x86_js);
	x86_js.inDelaySlot = false;

	if (flags & DELAYSLOT_FLUSH)
		x86_flush_all();
	if (flags & DELAYSLOT_SAFE)
		load_flags();
}

void x86_eat_instruction(u32 op)
{
	if (mips_op_flags(op) & DELAYSLOT)
		ERROR_LOG(LOG_JIT, "Ate a branch op.");
	if (x86_js.inDelaySlot)
		ERROR_LOG(LOG_JIT, "Ate an instruction inside a delay slot.");

	x86_js.numInstructions++;
	x86_js.compilerPC += 4;
	x86_js.downcountAmount += mips_op_cycles(op);
}

void x86_call_leaf(const void *func)
{
#if PPSSPP_ARCH(AMD64)
	/* Those a call may clobber, but for rax and xmm0-1, which are scratch */
#ifdef _WIN32
	static const X64Reg caller_saved[] = { RCX, RDX, R8, R9, R10, R11 };
	const int last_xmm   = 5;
	const int home_space = 32;
#else
	static const X64Reg caller_saved[] = { RCX, RDX, R8, R9, R10, R11, RSI, RDI };
	const int last_xmm   = 15;
	const int home_space = 0;
#endif
	X64Reg xmms[16], gprs[ARRAY_SIZE(caller_saved)];
	int num_xmms = 0, num_gprs = 0;
	int gpr_base, frame_size, i;

	for (i = 2; i <= last_xmm; i++)
	{
		if (fpr_x_in_use(XMM0 + i))
			xmms[num_xmms++] = XMM0 + i;
	}
	for (i = 0; i < (int)ARRAY_SIZE(caller_saved); i++)
	{
		if (gpr_x_in_use(caller_saved[i]))
			gprs[num_gprs++] = caller_saved[i];
	}

	/* The stack is aligned to 16 bytes, and has to be for the call. */
	gpr_base   = home_space + num_xmms * 16;
	frame_size = (gpr_base + num_gprs * 8 + 15) & ~15;
	if (frame_size)
		SUB(64, R(RSP), Imm32((u32)frame_size));
	for (i = 0; i < num_xmms; i++)
		MOVAPS_ST(MDisp(RSP, home_space + i * 16), xmms[i]);
	for (i = 0; i < num_gprs; i++)
		MOV(64, MDisp(RSP, gpr_base + i * 8), R(gprs[i]));
	ABI_CallFunction(func);
	for (i = 0; i < num_xmms; i++)
		MOVAPS(xmms[i], MDisp(RSP, home_space + i * 16));
	for (i = 0; i < num_gprs; i++)
		MOV(64, R(gprs[i]), MDisp(RSP, gpr_base + i * 8));
	if (frame_size)
		ADD(64, R(RSP), Imm32((u32)frame_size));
#endif
}

static void invalid_branch(u32 dest)
{
	Core_ExecException(dest, currentMIPS->pc, EXEC_EXCEPTION_JUMP);
}

static void invalid_jump_reg(u32 source)
{
	Core_ExecException(currentMIPS->pc, source, EXEC_EXCEPTION_JUMP);
	currentMIPS->pc = source + 8;
}

static u32 is_valid_jump_target(u32 address)
{
	return IsValidAddress(address) && (address & 3) == 0;
}

/* Leaves the block if something stopped the core. temp is clobbered. */
static void write_core_state_exit(X64Reg temp)
{
	/* What sets this has updated the pc. */
	if (x86_js.afterOp & JIT_AFTER_CORE_STATE)
	{
		FixupBranch skip;

		cmp_core_state(temp, CORE_NEXTFRAME);
		skip = J_CC(CC_LE, false);
		x86_write_syscall_exit();
		SetJumpTarget(skip);
	}
}

/* To be able to link it later */
static void pad_exit(const u8 *start)
{
	while (code_ptr - start < BLOCK_EXIT_SIZE)
		INT3();
}

void x86_write_exit(u32 destination, int exit_num)
{
	JitBlock *const b = x86_js.curBlock;
	const JitBlock *next;

	if (!is_valid_jump_target(destination))
	{
		ERROR_LOG(LOG_JIT, "Trying to write block exit to illegal destination %08x: pc = %08x", destination, currentMIPS->pc);
		MOV(32, MIPSSTATE_VAR(pc), Imm32(x86_js.compilerPC));
		ABI_CallFunctionC(FN(invalid_branch), destination);
		x86_js.afterOp |= JIT_AFTER_CORE_STATE;
	}
	write_core_state_exit(RAX);
	x86_write_downcount(0);

	b->exitAddress[exit_num] = destination;
	b->exitPtrs[exit_num]    = code_ptr;

	next = x86_jo.enableBlocklink ? jit_block_at(destination) : NULL;
	if (next)
	{
		JMP(next->checkedEntry, true);
		b->linkStatus[exit_num] = true;
	}
	else
	{
		MOV(32, MIPSSTATE_VAR(pc), Imm32(destination));
		JMP(dispatcher, true);
		pad_exit(b->exitPtrs[exit_num]);
	}
}

void x86_write_exit_reg(X64Reg reg)
{
	write_core_state_exit(reg == RAX ? RDX : RAX);

	MOV(32, MIPSSTATE_VAR(pc), R(reg));
	x86_write_downcount(0);

	/* A jump to nowhere is an exception instead of a crash. */
	if (!g_Config.bFastMemory)
	{
		FixupBranch too_low, too_high, skip;

		CMP(32, R(reg), Imm32(PSP_GetKernelMemoryBase()));
		too_low = J_CC(CC_B, false);
		CMP(32, R(reg), Imm32(PSP_GetUserMemoryEnd()));
		too_high = J_CC(CC_AE, false);

		/* The flags of the downcount again */
		SUB(32, MIPSSTATE_VAR(downcount), Imm8(0));
		if (reg == EAX)
			J_CC_TO(CC_NS, dispatcher_in_eax_no_check, true);
		JMP(dispatcher, true);

		SetJumpTarget(too_low);
		SetJumpTarget(too_high);
		ABI_CallFunctionA(FN(is_valid_jump_target), R(reg));
		CMP(32, R(EAX), Imm32(0));
		skip = J_CC(CC_NE, false);
		ABI_CallFunctionC(FN(invalid_jump_reg), x86_js.compilerPC);
		SetJumpTarget(skip);
		SUB(32, MIPSSTATE_VAR(downcount), Imm8(0));
		JMP(dispatcher_check_core_state, true);
	}
	else
	{
		if (reg == EAX)
			J_CC_TO(CC_NS, dispatcher_in_eax_no_check, true);
		JMP(dispatcher, true);
	}
}

void x86_write_syscall_exit(void)
{
	x86_write_downcount(0);
	JMP(dispatcher_check_core_state, true);
}

void x86_comp_DoNothing(void *jit, u32 op)
{
}

void x86_comp_RunBlock(void *jit, u32 op)
{
	/* The dispatcher should catch us before we get here. */
	ERROR_LOG(LOG_JIT, "RunBlock should never be reached!");
}

/* Has the interpreter do it. */
void x86_comp_Generic(void *jit, u32 op)
{
	const u64 info = mips_op_flags(op);

	x86_flush_all();
	if (mips_op_function(op))
	{
		/* TODO: Maybe we'd be better off keeping the rounding mode within interp? */
		x86_restore_rounding(false);
		MOV(32, MIPSSTATE_VAR(pc), Imm32(x86_js.compilerPC));
		ABI_CallFunctionC(FN(mips_interpret_current), op);
		x86_apply_rounding(false);
	}
	else
		/* These are basically always due to some kind of crash or corruption now. */
		ERROR_LOG(LOG_JIT, "Trying to compile instruction %08x that can't be interpreted", op);

	if ((info & IS_VFPU) && !(info & VFPU_NO_PREFIX))
	{
		/* If it does eat them, it'll happen in mips_compile_op. */
		if (!(info & OUT_EAT_PREFIX))
			js_prefix_unknown(&x86_js);
		/* So that those in memory are written again */
		if (info & OUT_VFPU_PREFIX)
			x86_js.blockWrotePrefixes = true;
	}
}

/* The first instruction of a function that is replaced, so this returns to ra. Calls that are inlined are handled by jal. */
void x86_comp_ReplacementFunc(void *jit, u32 op)
{
	const ReplacementTableEntry *const entry = GetReplacementFunc(op & MIPS_EMUHACK_VALUE_MASK);
	const u32 original                       = mips_instruction_at(x86_js.compilerPC, true);

	if (!entry)
	{
		ERROR_LOG(LOG_HLE, "Invalid replacement op %08x at %08x", op, x86_js.compilerPC);
		return;
	}
	/* From old savestates. It would never end. */
	if (original == op)
	{
		ERROR_LOG(LOG_HLE, "Replacement broken (savestate problem?): %08x at %08x", op, x86_js.compilerPC);
		return;
	}

	x86_flush_all();
	/* It returns how many cycles it took. */
	MOV(32, MIPSSTATE_VAR(pc), Imm32(x86_js.compilerPC));
	x86_restore_rounding(false);
	ABI_CallFunction(FN(entry->replaceFunc));

	if (entry->flags & (REPFLAG_HOOKENTER | REPFLAG_HOOKEXIT))
	{
		/* The function goes on as it is. Hooks don't take time. */
		x86_apply_rounding(false);
		mips_compile_op(original, compile_funcs, NULL, &x86_js);
	}
	else
	{
		FixupBranch positive, done;

		/* If it's negative it comes back here. */
		CMP(32, R(EAX), Imm32(0));
		positive = J_CC(CC_GE, false);
		MOV(32, R(ECX), MIPSSTATE_VAR(pc));
		ADD(32, MIPSSTATE_VAR(downcount), R(EAX));
		done = J(false);

		SetJumpTarget(positive);
		MOV(32, R(ECX), MIPSSTATE_VAR(r[MIPS_REG_RA]));
		SUB(32, MIPSSTATE_VAR(downcount), R(EAX));

		SetJumpTarget(done);
		x86_apply_rounding(false);
		/* That destroyed the flags, and eax. */
		SUB(32, MIPSSTATE_VAR(downcount), Imm8(0));
		x86_write_exit_reg(ECX);
		x86_js.compiling = false;
	}
}

/* The blocks */

static void write_block(u32 address, JitBlock *b)
{
	FixupBranch skip;

	js_begin(&x86_js, address);
	x86_js.curBlock = b;

	/* From a linked block, with the flags of its downcount: nothing left to run */
	b->checkedEntry = code_ptr;
	skip = J_CC(CC_NS, false);
	MOV(32, MIPSSTATE_VAR(pc), Imm32(x86_js.blockStart));
	JMP(outer_loop, true);
	SetJumpTarget(skip);

	b->normalEntry = code_ptr;
	gpr_start();
	fpr_start();

	while (x86_js.compiling)
	{
		const u32 op = mips_instruction_at(x86_js.compilerPC, false);

		x86_js.downcountAmount += mips_op_cycles(op);
		mips_compile_op(op, compile_funcs, NULL, &x86_js);

		if (x86_js.afterOp & JIT_AFTER_CORE_STATE)
		{
			/* As in write_core_state_exit, but the registers go on being used. */
			static GPRRegCache saved_gpr;
			static FPURegCache saved_fpr;
			const JitState saved_js = x86_js;
			FixupBranch skip_check;

			cmp_core_state(RAX, CORE_NEXTFRAME);
			skip_check = J_CC(CC_LE, true);
			saved_gpr = gpr;
			saved_fpr = fpr;
			x86_flush_all();
			x86_write_syscall_exit();
			SetJumpTarget(skip_check);
			gpr = saved_gpr;
			fpr = saved_fpr;
			/* The prefixes have only been written where it exits. */
			x86_js.prefixSFlag        = saved_js.prefixSFlag;
			x86_js.prefixTFlag        = saved_js.prefixTFlag;
			x86_js.prefixDFlag        = saved_js.prefixDFlag;
			x86_js.blockWrotePrefixes = saved_js.blockWrotePrefixes;
			x86_js.afterOp            = JIT_AFTER_NONE;
		}

		x86_js.compilerPC += 4;
		x86_js.numInstructions++;

		/* In case we get a bunch of really large jit ops without a lot of branching */
		if (space.region + space.size - code_ptr < 0x800 || x86_js.numInstructions >= MAX_BLOCK_INSTRUCTIONS)
		{
			x86_flush_all();
			x86_write_exit(x86_js.compilerPC, x86_js.nextExit++);
			x86_js.compiling = false;
		}
	}

	b->codeSize = (u32)(code_ptr - b->normalEntry);
	NOP(1);
	AlignCode4();
	b->originalSize = x86_js.numInstructions;
}

static void x86_clear(void *jit)
{
	jit_blocks_clear();
	code_space_clear(&space, 0, 0xCCCCCCCC);
	write_fixed_code();
}

static void x86_compile(void *jit, u32 address)
{
	bool again;

	if (!IsValid4AlignedAddress(address))
	{
		Core_ExecException(address, address, EXEC_EXCEPTION_JUMP);
		return;
	}

	if (code_space_left(&space) < 0x10000 || jit_blocks_full())
		x86_clear(jit);
	do
	{
		JitBlock *b;

		/* Sometimes we compile fairly large blocks, although it's uncommon. */
		code_space_begin(&space, MAX_BLOCK_INSTRUCTIONS * 16);
		b = jit_block_add(address);
		write_block(address, b);
		jit_block_finish(b, x86_jo.enableBlocklink);
		code_space_end(&space);

		again = js_wrong_assumptions(&x86_js, address);
		if (again)
			x86_clear(jit);
	} while (again);
}

static void x86_link(void *jit, u8 *exit, const u8 *entry)
{
	u8 *const before = code_ptr;

	if (PlatformIsWXExclusive())
		ProtectMemoryPages(exit, 32, MEM_PROT_READ | MEM_PROT_WRITE);
	code_ptr = exit;
	/* One that was linked before has nothing after its jump that needs padding. */
	if (*exit == 0xE9)
		JMP(entry, true);
	else
	{
		JMP(entry, true);
		pad_exit(exit);
	}
	code_ptr = before;
	if (PlatformIsWXExclusive())
		ProtectMemoryPages(exit, 32, MEM_PROT_READ | MEM_PROT_EXEC);
}

static void x86_unlink(void *jit, const u8 *entry, u32 address)
{
	u8 *const before = code_ptr;

	if (PlatformIsWXExclusive())
		ProtectMemoryPages(entry, 16, MEM_PROT_READ | MEM_PROT_WRITE);
	/* Blocks that were linked to it only come through this entry. They go to the dispatcher then: not entirely ideal,
	 * but .. pretty good. */
	code_ptr = (u8 *)entry;
	MOV(32, MIPSSTATE_VAR(pc), Imm32(address));
	JMP(dispatcher, true);
	code_ptr = before;
	if (PlatformIsWXExclusive())
		ProtectMemoryPages(entry, 16, MEM_PROT_READ | MEM_PROT_EXEC);
}

/* For the rest of the core */

static void x86_destroy(void *jit)
{
	jit_blocks_shutdown();
	safe_mem_funcs_free();
	thunks_free();
	code_space_free(&space);
}

static void x86_run(void *jit)
{
	((void (*)(void))(uintptr_t)enter_dispatcher)();
}

static void x86_invalidate(void *jit, u32 address, u32 length)
{
	jit_blocks_invalidate(address, length);
}

static u32 x86_original_op(void *jit, u32 op)
{
	return jit_blocks_original_op(op);
}

static void x86_do_state(void *jit, struct PointerWrap *p)
{
	js_do_state(&x86_js, p);
}

static void x86_take_out_blocks(void *jit)
{
	jit_blocks_take_out();
}

static void x86_put_back_blocks(void *jit)
{
	jit_blocks_put_back();
}

static bool x86_has_code(void *jit, const void *code)
{
	return code_space_has(&space, code);
}

static bool x86_is_dispatching(void *jit, const void *code)
{
	return code == dispatcher_fetch;
}

static const void *x86_crash_handler(void *jit)
{
	return crash_handler;
}

static bool x86_describe(void *jit, const void *code, char *out, size_t size)
{
	const char *name = NULL;

	if (code == apply_rounding_mode)
		name = "applyRoundingMode";
	else if (code == restore_rounding_mode)
		name = "restoreRoundingMode";
	else if (code == dispatcher)
		name = "dispatcher";
	else if (code == dispatcher_in_eax_no_check)
		name = "dispatcher (PC in EAX)";
	else if (code == dispatcher_no_check)
		name = "dispatcherNoCheck";
	else if (code == dispatcher_check_core_state)
		name = "dispatcherCheckCoreState";
	else if (code == enter_dispatcher)
		name = "enterDispatcher";
	else if (code == crash_handler)
		name = "crashHandler";
	else if (code_space_has(&space, code))
	{
		const JitBlock *const block = jit_block_of_code((const u8 *)code);

		if (block)
		{
			snprintf(out, size, "%08x", block->originalAddress);
			return true;
		}
		name = (const u8 *)code < end_of_fixed_code ? "PreGenCode" : "UnknownOrDeletedBlock";
	}
	else if (thunks_have(code))
		name = "Thunk";
	else if (safe_mem_funcs_have(code))
		name = "JitSafeMem";
	else
		return false;
	snprintf(out, size, "%s", name);
	return true;
}

void jit_create_native(void)
{
	static const jit_ops_t x86_ops =
	{
		x86_destroy,
		x86_run,
		x86_compile,
		x86_clear,
		x86_invalidate,
		NULL,
		x86_original_op,
		x86_do_state,
		x86_take_out_blocks,
		x86_put_back_blocks,
		x86_has_code,
		x86_is_dispatching,
		x86_crash_handler,
		x86_describe
	};

	jit_options_init(&x86_jo);
	js_init(&x86_js, mips_has_default_prefix(currentMIPS));
	if (!code_space_alloc(&space, 16 * 1024 * 1024))
	{
		ir_jit_create();
		return;
	}
	jit_blocks_init(NULL, space.region, x86_link, x86_unlink);
	write_fixed_code();
	thunks_init();
	safe_mem_funcs_init();
	jit_set(&x86_ops, NULL);
}

#endif
