/* Copyright (c) 2023- PPSSPP Project.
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

#if PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/MIPS/IR/IRJit.h"
#include "Core/MIPS/IR/IRNative.h"
#include "Core/MIPS/IR/IRRegCache.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MemMapC.h"

/* There has to be room in a block for LI and QuickJ, and for QuickJ in an exit. */
#define MIN_BLOCK_SIZE 16
#define MIN_EXIT_SIZE 8
/* What an instruction can take */
#define MIN_SPACE 0x800
/* As many as 16 MB of code can have, if it weren't for anything else */
#define MAX_EXITS 0x40000
#define EXIT_BUCKETS 0x4000

/* An exit to a known address */
typedef struct exit
{
	u32 pc;
	/* Where its code is, and how much room there is for it */
	u32 offset;
	u32 size;
	/* The next of the same block, and the next in the bucket of pc. -1 if none */
	int next_in_block;
	int next_in_bucket;
} exit_t;

typedef struct native_block
{
	/* Where it starts from elsewhere, which looks at the downcount. 0 if it isn't compiled */
	int checked_offset;
	int first_exit;
} native_block_t;

static code_space_t space;
/* The code that all blocks share ends there. */
static u8 *end_of_fixed_code;

static const void *enter_dispatcher;
static const void *outer_loop;
static const void *outer_loop_pc_in_scratch1;
static const void *dispatcher_check_core_state;
static const void *dispatcher_pc_in_scratch1;
static const void *dispatcher_no_check;
static const void *dispatcher_fetch;
static const void *crash_handler;
static const void *apply_rounding;
static const void *save_statics;
static const void *load_statics;

/* By the number of the block in IRJit.c */
static native_block_t *native_blocks;
static int num_native_blocks;
static exit_t *exits;
static int num_exits;
/* Those that were taken away */
static int free_exit;
static int buckets[EXIT_BUCKETS];
/* The one that is compiled */
static int current_block;

/* ---- Exits ---- */

static int *bucket_of(u32 pc)
{
	return &buckets[(pc >> 2) & (EXIT_BUCKETS - 1)];
}

static void clear_exits(void)
{
	memset(buckets, 0xFF, sizeof(buckets));
	num_exits         = 0;
	free_exit         = -1;
	num_native_blocks = 0;
}

static native_block_t *get_native_block(int number)
{
	return number >= 0 && number < num_native_blocks ? &native_blocks[number] : NULL;
}

/* False without memory for it */
static bool add_native_block(int number)
{
	static int max;

	if (!native_blocks || number >= max)
	{
		const int more = native_blocks ? max * 2 : 0x8000;
		native_block_t *blocks = (native_block_t *)realloc(native_blocks, more * sizeof(*blocks));

		if (!blocks)
			return false;
		native_blocks = blocks;
		max = more;
	}
	while (num_native_blocks <= number)
	{
		native_blocks[num_native_blocks].checked_offset = 0;
		native_blocks[num_native_blocks++].first_exit   = -1;
	}
	return true;
}

static void add_exit(u32 pc, u32 offset, u32 size)
{
	native_block_t *block = get_native_block(current_block);
	int *bucket = bucket_of(pc);
	int number = free_exit;

	if (number != -1)
		free_exit = exits[number].next_in_block;
	else if (num_exits < MAX_EXITS)
		number = num_exits++;
	else
		return;
	exits[number].pc             = pc;
	exits[number].offset         = offset;
	exits[number].size           = size;
	exits[number].next_in_block  = block->first_exit;
	exits[number].next_in_bucket = *bucket;
	block->first_exit = number;
	*bucket = number;
}

static void remove_exits(native_block_t *block)
{
	while (block->first_exit != -1)
	{
		const int number = block->first_exit;
		int *link = bucket_of(exits[number].pc);

		while (*link != number)
			link = &exits[*link].next_in_bucket;
		*link = exits[number].next_in_bucket;
		block->first_exit = exits[number].next_in_block;
		exits[number].next_in_block = free_exit;
		free_exit = number;
	}
}

/* ---- Code that is there already ---- */

static u8 *patch_before;

static void patch_begin(int offset, int size)
{
	u8 *code = space.region + offset;

	if (PlatformIsWXExclusive())
		ProtectMemoryPages(code, size, MEM_PROT_READ | MEM_PROT_WRITE);
	patch_before = code_ptr;
	code_ptr     = code;
}

/* What is left of it is filled. */
static void patch_end(int offset, int size)
{
	u8 *code = space.region + offset;
	const int written = (int)(code_ptr - code);

	if (written < size)
		ReserveCodeSpace(size - written);
	FlushIcacheSection(code, code_ptr);
	code_ptr = patch_before;
	if (PlatformIsWXExclusive())
		ProtectMemoryPages(code, size, MEM_PROT_READ | MEM_PROT_EXEC);
}

static void link_exit(const exit_t *exit, const native_block_t *to)
{
	patch_begin(exit->offset, exit->size);
	QuickJ(SCRATCH1, space.region + to->checked_offset);
	patch_end(exit->offset, exit->size);
}

/* ---- What the instructions need ---- */

void jit_save_statics(void)
{
	QuickCallFunction(save_statics, R_RA);
}

void jit_load_statics(void)
{
	QuickCallFunction(load_statics, R_RA);
}

void jit_apply_rounding(void)
{
	QuickCallFunction(apply_rounding, R_RA);
}

void jit_mov_from_pc(int reg)
{
	LWU(reg, CTXREG, offsetof(MIPSState, pc));
}

void jit_mov_to_pc(int reg)
{
	SW(reg, CTXREG, offsetof(MIPSState, pc));
}

void jit_write_exit_scratch(void)
{
	QuickJ(R_RA, dispatcher_pc_in_scratch1);
}

void jit_write_exit_checked(void)
{
	QuickJ(R_RA, dispatcher_check_core_state);
}

void jit_write_exit_if_result(void)
{
	if (ARG_REG != SCRATCH1)
		MV(SCRATCH1, ARG_REG);
	if (BranchZeroInRange(dispatcher_pc_in_scratch1))
		BNEZ_TO(SCRATCH1, dispatcher_pc_in_scratch1);
	else
	{
		FixupBranch skip = BEQZ(SCRATCH1);

		jit_write_exit_scratch();
		SetJumpTarget(skip);
	}
}

void jit_write_exit(u32 pc)
{
	const native_block_t *block = get_native_block(ir_block_at(pc));
	const u32 start = (u32)(code_ptr - space.region);
	int size;

	if (block && block->checked_offset != 0)
		QuickJ(SCRATCH1, space.region + block->checked_offset);
	else
	{
		LI(SCRATCH1, (u64)(s64)(s32)pc);
		jit_write_exit_scratch();
	}

	size = (int)(code_ptr - space.region - start);
	if (size < MIN_EXIT_SIZE)
	{
		ReserveCodeSpace(MIN_EXIT_SIZE - size);
		size = MIN_EXIT_SIZE;
	}
	add_exit(pc, start, size);
}

/* ---- Blocks ---- */

/* Advances the time and comes back to pc */
static void write_time_is_up(u32 pc)
{
	LI(SCRATCH1, (u64)(s64)(s32)pc);
	QuickJ(R_RA, outer_loop_pc_in_scratch1);
}

static bool native_compile(int number)
{
	IRBlock *block = ir_block_get(number);
	const IRInst *insts = ir_block_instructions(block);
	const u32 pc = block->origAddr;
	const u8 *start;
	int i, size;

	if (code_space_left(&space) < MIN_SPACE || num_exits > MAX_EXITS - MAX_BLOCK_INSTRUCTIONS || !add_native_block(number))
		return false;
	code_space_begin(&space, (size_t)block->numIRInstructions * 32 + 64);
	current_block = number;

#if PPSSPP_ARCH(LOONGARCH64)
	{
		FixupBranch enter;

		native_blocks[number].checked_offset = (int)(code_ptr - space.region);
		enter = BGE(DOWNCOUNTREG, R_ZERO);
		write_time_is_up(pc);
		SetJumpTarget(enter);
	}
#endif

	start = code_ptr;
	block->nativeOffset = (int)(start - space.region);
	regs_start(block);
	for (i = 0; i < (int)block->numIRInstructions; i++)
	{
		ir_regs.index = i;
		jit_comp_inst(insts[i]);
		if (space.region + space.size - code_ptr < MIN_SPACE)
		{
			code_space_end(&space);
			return false;
		}
	}

	/* So that a jump fits in when it goes */
	size = (int)(code_ptr - start);
	if (size < MIN_BLOCK_SIZE)
		ReserveCodeSpace(MIN_BLOCK_SIZE - size);

#if PPSSPP_ARCH(RISCV64)
	/* Seems to be slightly better than at the start. */
	native_blocks[number].checked_offset = (int)(code_ptr - space.region);
	if (BranchInRange(start))
		BGE_TO(DOWNCOUNTREG, R_ZERO, start);
	else
	{
		FixupBranch skip = BLT(DOWNCOUNTREG, R_ZERO);

		J_TO(start);
		SetJumpTarget(skip);
	}
	write_time_is_up(pc);
#endif

	FlushIcacheSection(space.start, code_ptr);
	code_space_end(&space);
	return true;
}

/* Others can go there now, and it can go to others. */
static void native_finalize(int number)
{
	const native_block_t *block = &native_blocks[number];
	const u32 pc = ir_block_get(number)->origAddr;
	int i;

	for (i = *bucket_of(pc); i != -1; i = exits[i].next_in_bucket)
		if (exits[i].pc == pc)
			link_exit(&exits[i], block);
	for (i = block->first_exit; i != -1; i = exits[i].next_in_block)
	{
		const native_block_t *to = get_native_block(ir_block_at(exits[i].pc));

		if (to)
			link_exit(&exits[i], to);
	}
}

static void native_invalidate(int number)
{
	const IRBlock *block = ir_block_get(number);
	native_block_t *native = get_native_block(number);

	/* What goes there compiles it again. */
	if (block->origAddr != 0)
	{
		patch_begin(block->nativeOffset, MIN_BLOCK_SIZE);
		LI(SCRATCH1, (u64)(s64)(s32)block->origAddr);
		jit_write_exit_scratch();
		patch_end(block->nativeOffset, MIN_BLOCK_SIZE);
	}
	if (native)
		remove_exits(native);
}

static void native_clear(void)
{
	code_space_clear(&space, end_of_fixed_code - space.region, NATIVE_BREAK);
	FlushIcacheSection(end_of_fixed_code, space.region + space.size);
	clear_exits();
}

/* ---- The code that all blocks share ---- */

static void move_saved(bool load)
{
	int offset = 0;
	int i;

	for (i = 0; i < native_num_saved_gprs; i++, offset += 8)
	{
		if (load)
			LD(native_saved_gprs[i], R_SP, offset);
		else
			SD(native_saved_gprs[i], R_SP, offset);
	}
	for (i = 0; i < native_num_saved_fprs; i++, offset += 8)
	{
		if (load)
			FLD(native_saved_fprs[i], R_SP, offset);
		else
			FSD(native_saved_fprs[i], R_SP, offset);
	}
}

static void load_core_state(void)
{
	LI_TEMP(SCRATCH1, (u64)(uintptr_t)&coreState, SCRATCH2);
	LW(SCRATCH1, SCRATCH1, 0);
}

static void write_fixed_code(void)
{
	const int stack = ((native_num_saved_gprs + native_num_saved_fprs) * 8 + 15) & ~15;
	FixupBranch bad_core_state, to_dispatch, bail, needs_compile;
	const u8 *quit;

	code_space_begin(&space, GetMemoryProtectPageSize());

	save_statics = AlignCode16();
	SW(DOWNCOUNTREG, CTXREG, offsetof(MIPSState, downcount));
	regs_write_save_statics();
	RET();

	load_statics = AlignCode16();
	regs_write_load_statics();
	LW(DOWNCOUNTREG, CTXREG, offsetof(MIPSState, downcount));
	RET();

	apply_rounding = AlignCode16();
	native_apply_rounding();
	RET();

	enter_dispatcher = AlignCode16();
	ADDI(R_SP, R_SP, -stack);
	move_saved(false);

	/* These stay the same. */
	LI_TEMP(MEMBASEREG, (u64)(uintptr_t)g_memBase, SCRATCH1);
	LI_TEMP(CTXREG, (u64)(uintptr_t)currentMIPS, SCRATCH1);
	LI_TEMP(JITBASEREG, (u64)(uintptr_t)space.region - MIPS_EMUHACK_OPCODE, SCRATCH1);

	jit_load_statics();
	jit_mov_from_pc(SCRATCH1);
	outer_loop_pc_in_scratch1 = code_ptr;
	jit_mov_to_pc(SCRATCH1);
	outer_loop = code_ptr;
	/* That can change the downcount, and the thread. */
	jit_save_statics();
	native_restore_rounding();
	QuickCallFunction(FN(coretiming_advance), CALL_REG);
	jit_apply_rounding();
	jit_load_statics();

	dispatcher_check_core_state = code_ptr;
	load_core_state();
	bad_core_state = BNEZ(SCRATCH1);
	BLT_TO(DOWNCOUNTREG, R_ZERO, outer_loop);
	to_dispatch = J();

	dispatcher_pc_in_scratch1 = code_ptr;
	jit_mov_to_pc(SCRATCH1);
	bail = BLT(DOWNCOUNTREG, R_ZERO);
	SetJumpTarget(to_dispatch);

	dispatcher_no_check = code_ptr;
	jit_mov_from_pc(SCRATCH1);
	ADD(SCRATCH1, SCRATCH1, MEMBASEREG);
	dispatcher_fetch = code_ptr;
	LWU(SCRATCH1, SCRATCH1, 0);
	/* Is the first instruction one that says where the block is? JITBASEREG makes up for its upper bits. */
	SRLI(SCRATCH2, SCRATCH1, 24);
	ADDI(SCRATCH2, SCRATCH2, -(int)(MIPS_EMUHACK_OPCODE >> 24));
	needs_compile = BNEZ(SCRATCH2);
	ADD(SCRATCH1, JITBASEREG, SCRATCH1);
	JR(SCRATCH1);

	/* The static ones survive this. */
	SetJumpTarget(needs_compile);
	native_restore_rounding();
	QuickCallFunction(FN(jit_compile_at_pc), CALL_REG);
	jit_apply_rounding();
	J_TO(dispatcher_no_check);

	SetJumpTarget(bail);
	load_core_state();
	BEQZ_TO(SCRATCH1, outer_loop);

	quit = code_ptr;
	SetJumpTarget(bad_core_state);
	jit_save_statics();
	native_restore_rounding();
	move_saved(true);
	ADDI(R_SP, R_SP, stack);
	RET();

	crash_handler = code_ptr;
	LI_TEMP(SCRATCH1, (u64)(uintptr_t)&coreState, SCRATCH2);
	LI(SCRATCH2, CORE_RUNTIME_ERROR);
	SW(SCRATCH2, SCRATCH1, 0);
	J_TO(quit);

	/* Nothing else is in its last page. */
	AlignCodePage();
	end_of_fixed_code = code_ptr;
	FlushIcacheSection(space.start, code_ptr);
	code_space_end(&space);
}

/* ---- For the rest of the core ---- */

static void native_destroy(void *jit)
{
	ir_jit_shutdown();
	code_space_free(&space);
	free(native_blocks);
	free(exits);
	native_blocks = NULL;
	exits = NULL;
}

static void native_run(void *jit)
{
	((void (*)(void))(uintptr_t)enter_dispatcher)();
}

static void native_compile_at(void *jit, u32 address)
{
	ir_jit_compile(address);
}

static void native_clear_cache(void *jit)
{
	ir_jit_clear();
}

static void native_invalidate_range(void *jit, u32 address, u32 length)
{
	ir_jit_invalidate(address, length);
}

static u32 native_original_op(void *jit, u32 op)
{
	return ir_jit_original_op(op);
}

static void native_do_state(void *jit, struct PointerWrap *p)
{
	ir_jit_do_state(p);
}

static void native_take_out_blocks(void *jit)
{
	ir_jit_take_out_blocks();
}

static void native_put_back_blocks(void *jit)
{
	ir_jit_put_back_blocks();
}

static bool native_has_code(void *jit, const void *code)
{
	return code_space_has(&space, code);
}

static bool native_is_dispatching(void *jit, const void *code)
{
	return code == dispatcher_fetch;
}

static const void *native_crash_handler(void *jit)
{
	return crash_handler;
}

static bool native_describe(void *jit, const void *code, char *out, size_t size)
{
	const int offset = (int)((const u8 *)code - space.region);
	int best = -1;
	int i;

	if (!code_space_has(&space, code))
		return false;
	if ((const u8 *)code < end_of_fixed_code)
	{
		snprintf(out, size, "(dispatcher)");
		return true;
	}
	/* The last that starts before it */
	for (i = 0; i < ir_blocks_count(); i++)
	{
		const int start = ir_block_get(i)->nativeOffset;

		if (start <= offset && (best == -1 || start > ir_block_get(best)->nativeOffset))
			best = i;
	}
	if (best == -1)
		snprintf(out, size, "(unknown or deleted block)");
	else
		snprintf(out, size, "(block at %08x)", ir_block_get(best)->origAddr);
	return true;
}

void jit_create_native(void)
{
	static const jit_ops_t native_ops =
	{
		native_destroy,
		native_run,
		native_compile_at,
		native_clear_cache,
		native_invalidate_range,
		NULL,
		native_original_op,
		native_do_state,
		native_take_out_blocks,
		native_put_back_blocks,
		native_has_code,
		native_is_dispatching,
		native_crash_handler,
		native_describe
	};
	static const ir_native_t for_ir =
	{
		native_compile,
		native_finalize,
		native_invalidate,
		native_clear
	};

	/* An offset in it has to fit in the 24 bits of an instruction. */
	exits = (exit_t *)malloc(MAX_EXITS * sizeof(*exits));
	if (!exits || !code_space_alloc(&space, 16 * 1024 * 1024))
	{
		free(exits);
		exits = NULL;
		ir_jit_create();
		return;
	}
	clear_exits();
	native_init();
	ir_jit_init(&for_ir);
	write_fixed_code();
	jit_set(&native_ops, NULL);
}

#endif
