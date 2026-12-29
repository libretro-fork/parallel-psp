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

#include <stdlib.h>
#include <string.h>

#include "Common/CPUDetect.h"
#include "Common/LogC.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/MIPS/IR/IRFrontend.h"
#include "Core/MIPS/IR/IRInterpreter.h"
#include "Core/MIPS/IR/IRJit.h"
#include "Core/MIPS/JitCommon/BlockPages.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MemMapC.h"

/* We have 24 bits to represent offsets with. */
#define MAX_ARENA_SIZE 0xFFFFFF

static IRBlock *blocks;
static int num_blocks, max_blocks;
/* The instructions of all blocks */
static ir_code_t arena;
static block_pages_t pages;
static ir_native_t native;

/* What is in memory for a block has this. It rises from each block to the next, as they are never replaced. */
static INLINE u32 block_cookie(const IRBlock *block)
{
	return native.compile ? (u32)block->nativeOffset : block->arenaOffset;
}

static INLINE u32 block_op(const IRBlock *block)
{
	return MIPS_EMUHACK_OPCODE | block_cookie(block);
}

static void put_in_memory(IRBlock *block)
{
	if (IsValid4AlignedAddress(block->origAddr))
	{
		block->origFirstOpcode = mips_instruction_at(block->origAddr, false);
		WriteUnchecked_U32(block_op(block), block->origAddr);
	}
	else
		WARN_LOG(LOG_JIT, "Finalizing invalid block at %08x", block->origAddr);
}

/* False if it isn't there, which happens: it's memory of the game. */
static bool take_from_memory(const IRBlock *block)
{
	if (!block->origAddr || !IsValid4AlignedAddress(block->origAddr) || ReadUnchecked_U32(block->origAddr) != block_op(block))
		return false;
	WriteUnchecked_U32(block->origFirstOpcode, block->origAddr);
	return true;
}

/* Its number, -1 if there is no room for it */
static int add_block(u32 address, u32 size, const ir_code_t *code)
{
	IRBlock *block;

	if (arena.count + code->count > MAX_ARENA_SIZE || !ir_code_reserve(&arena, arena.count + code->count))
		return -1;
	if (num_blocks == max_blocks)
	{
		const int max = max_blocks ? max_blocks * 2 : 1024;
		IRBlock *more = (IRBlock *)realloc(blocks, max * sizeof(*more));

		if (!more)
			return -1;
		blocks = more;
		max_blocks = max;
	}
	block = &blocks[num_blocks];
	block->arenaOffset = arena.count;
	block->nativeOffset = -1;
	block->origAddr = address;
	block->origSize = size;
	block->origFirstOpcode = 0;
	block->numIRInstructions = code->count;
	block->takenOut = false;
	memcpy(arena.inst + arena.count, code->inst, code->count * sizeof(*code->inst));
	arena.count += code->count;
	return num_blocks++;
}

static bool compile_block(u32 address)
{
	u32 size;
	const ir_code_t *code = ir_compile(address, &size);
	const int number = add_block(address, size, code);

	if (number == -1 || (native.compile && !native.compile(native.self, number)) || !block_pages_add(&pages, number, address, size))
	{
		WARN_LOG(LOG_JIT, "No room for a block at %08x (%d instructions)", address, code->count);
		return false;
	}
	put_in_memory(&blocks[number]);
	if (native.finalize)
		native.finalize(native.self, number);
	return true;
}

void ir_jit_compile(u32 address)
{
	if (!compile_block(address))
	{
		ir_jit_clear();
		compile_block(address);
	}

	if (js_wrong_assumptions(&ir_js, address))
	{
		/* Our assumptions are all wrong so it's clean-slate time. */
		ir_jit_clear();
		compile_block(address);
	}
}

void ir_jit_clear(void)
{
	int i;

	INFO_LOG(LOG_JIT, "Clearing the IR blocks!");
	for (i = 0; i < num_blocks; i++)
		take_from_memory(&blocks[i]);
	num_blocks = 0;
	arena.count = 0;
	block_pages_clear(&pages);
	if (native.clear)
		native.clear(native.self);
}

void ir_jit_invalidate(u32 address, u32 length)
{
	block_finder_t finder;
	int number;

	block_pages_find(&pages, &finder, address, length);
	while ((number = block_pages_next(&pages, &finder)) != -1)
	{
		IRBlock *block = &blocks[number];

		block_pages_remove(&pages, number);
		if (native.invalidate)
			native.invalidate(native.self, number);
		take_from_memory(block);
		/* The IR stays as it is: when this is because of a system call, we go on in there. */
		block->origAddr = 0;
	}
}

void ir_jit_do_state(struct PointerWrap *p)
{
	js_do_state(&ir_js, p);
}

void ir_jit_take_out_blocks(void)
{
	int i;

	for (i = 0; i < num_blocks; i++)
		blocks[i].takenOut = take_from_memory(&blocks[i]);
}

void ir_jit_put_back_blocks(void)
{
	int i;

	for (i = 0; i < num_blocks; i++)
	{
		IRBlock *block = &blocks[i];

		if (block->takenOut && ReadUnchecked_U32(block->origAddr) == block->origFirstOpcode)
			WriteUnchecked_U32(block_op(block), block->origAddr);
		block->takenOut = false;
	}
}

static IRBlock *block_of_cookie(u32 cookie)
{
	int low = 0, high = num_blocks - 1;

	while (low <= high)
	{
		const int middle = (low + high) / 2;
		const u32 at = block_cookie(&blocks[middle]);

		if (at == cookie)
			return &blocks[middle];
		if (at < cookie)
			low = middle + 1;
		else
			high = middle - 1;
	}
	return NULL;
}

u32 ir_jit_original_op(u32 op)
{
	const IRBlock *block = block_of_cookie(op & MIPS_EMUHACK_VALUE_MASK);

	return block ? block->origFirstOpcode : op;
}

int ir_blocks_count(void)
{
	return num_blocks;
}

IRBlock *ir_block_get(int block)
{
	return block >= 0 && block < num_blocks ? &blocks[block] : NULL;
}

const IRInst *ir_block_instructions(const IRBlock *block)
{
	return arena.inst + block->arenaOffset;
}

int ir_block_at(u32 address)
{
	return block_pages_at(&pages, address);
}

void ir_jit_init(const ir_native_t *with)
{
	IROptions opts;

	memset(&opts, 0, sizeof(opts));
#if PPSSPP_ARCH(RISCV64)
	/* Assume RISC-V always has very slow unaligned memory accesses. */
	opts.unalignedLoadStoreVec4 = true;
	opts.preferVec4 = cpu_info.RiscV_V;
#elif PPSSPP_ARCH(ARM) || PPSSPP_ARCH(ARM64)
	opts.unalignedLoadStore = true;
	opts.unalignedLoadStoreVec4 = true;
	opts.preferVec4 = true;
#else
	opts.unalignedLoadStore = true;
	/* TODO: Could allow unaligned vectors on x86 pretty easily... */
	opts.preferVec4 = true;
#endif
	opts.optimizeForInterpreter = !with;
	ir_frontend_init(mips_has_default_prefix(currentMIPS), &opts);

	memset(&native, 0, sizeof(native));
	if (with)
		native = *with;
}

void ir_jit_shutdown(void)
{
	int i;

	for (i = 0; i < num_blocks; i++)
		take_from_memory(&blocks[i]);
	num_blocks = 0;
	max_blocks = 0;
	free(blocks);
	blocks = NULL;
	ir_code_free(&arena);
	block_pages_free(&pages);
	ir_frontend_free();
	memset(&native, 0, sizeof(native));
}

/* The interpreter as a jit */

static void interpreter_run(void *jit)
{
	MIPSState *mips = currentMIPS;

	for (;;)
	{
		coretiming_advance();
		if (CORE_STATE() != CORE_RUNNING_CPU)
			break;

		while (mips->downcount >= 0)
		{
			const u32 op = ReadUnchecked_U32(mips->pc);

			if ((op & ~MIPS_EMUHACK_VALUE_MASK) == MIPS_EMUHACK_OPCODE)
			{
				const u32 offset = op & MIPS_EMUHACK_VALUE_MASK;
				const IRInst *inst = arena.inst + offset;

				/* First op is always downcount, to save one dispatch inside IRInterpret. */
				mips->downcount -= inst->constant;
				mips->pc = IRInterpret(mips, inst + 1);
				/* Note: this will "jump to zero" on a badly constructed block missing exits. */
				if (!IsValid4AlignedAddress(mips->pc))
				{
					const IRBlock *block = block_of_cookie(offset);

					Core_ExecException(mips->pc, block ? block->origAddr : 0, EXEC_EXCEPTION_JUMP);
					break;
				}
			}
			else
				ir_jit_compile(mips->pc);
		}
	}
}

static void interpreter_destroy(void *jit) { ir_jit_shutdown(); }
static void interpreter_compile(void *jit, u32 address) { ir_jit_compile(address); }
static void interpreter_clear(void *jit) { ir_jit_clear(); }
static void interpreter_invalidate(void *jit, u32 address, u32 length) { ir_jit_invalidate(address, length); }
static u32 interpreter_original_op(void *jit, u32 op) { return ir_jit_original_op(op); }
static void interpreter_do_state(void *jit, struct PointerWrap *p) { ir_jit_do_state(p); }
static void interpreter_take_out_blocks(void *jit) { ir_jit_take_out_blocks(); }
static void interpreter_put_back_blocks(void *jit) { ir_jit_put_back_blocks(); }

static const jit_ops_t interpreter_ops = {
	interpreter_destroy,
	interpreter_run,
	interpreter_compile,
	interpreter_clear,
	interpreter_invalidate,
	NULL,
	interpreter_original_op,
	interpreter_do_state,
	interpreter_take_out_blocks,
	interpreter_put_back_blocks,
	NULL,
	NULL,
	NULL,
	NULL
};

void ir_jit_create(void)
{
	ir_jit_init(NULL);
	jit_set(&interpreter_ops, NULL);
}
