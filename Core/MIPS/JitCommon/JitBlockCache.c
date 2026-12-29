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

#include <encodings/xxh3.h>

#include "Common/LogC.h"
#include "Core/MemMapC.h"
#include "Core/MIPS/JitCommon/BlockPages.h"
#include "Core/MIPS/JitCommon/JitBlockCache.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MIPS/MIPSTables.h"

#define INVALID_EXIT 0xFFFFFFFF
/* The offsets of their code have 24 bits, and it is 4 bytes each at the least. In fact it's far more. */
#define MAX_NUM_BLOCKS (65536 * 4)
/* Lists of exits by where they go to */
#define LINK_LISTS 0x10000
#define LINK_LIST(address) (((address) >> 2) & (LINK_LISTS - 1))

static void *jit;
static const u8 *code_base;
static jit_link_t link_exit;
static jit_unlink_t unlink_entry;

static JitBlock *blocks;
static int num_blocks;
static block_pages_t pages;
/* The first exit of a list: its block times MAX_JIT_BLOCK_EXITS, which one it is, and 1. 0 if there is none. */
static int *link_lists;

bool jit_blocks_init(void *owner, const u8 *code, jit_link_t link, jit_unlink_t unlink)
{
	jit_blocks_shutdown();
	jit = owner;
	code_base = code;
	link_exit = link;
	unlink_entry = unlink;
	blocks = (JitBlock *)malloc(MAX_NUM_BLOCKS * sizeof(*blocks));
	link_lists = (int *)calloc(LINK_LISTS, sizeof(*link_lists));
	if (blocks && link_lists)
		return true;
	ERROR_LOG(LOG_JIT, "No memory for the jit's blocks");
	jit_blocks_shutdown();
	return false;
}

void jit_blocks_shutdown(void)
{
	jit_blocks_clear();
	free(blocks);
	free(link_lists);
	blocks = NULL;
	link_lists = NULL;
	block_pages_free(&pages);
}

bool jit_blocks_exist(void)
{
	return blocks != NULL;
}

bool jit_blocks_full(void)
{
	return num_blocks >= (blocks ? MAX_NUM_BLOCKS : 0);
}

/* What is in memory for a block */
static u32 block_op(const JitBlock *block)
{
	return MIPS_EMUHACK_OPCODE | (u32)(block->normalEntry - code_base);
}

static void restore_op(const JitBlock *block)
{
	if (IsValid4AlignedAddress(block->originalAddress) && ReadUnchecked_U32(block->originalAddress) == block_op(block))
		WriteUnchecked_U32(block->originalFirstOpcode, block->originalAddress);
}

static u64 hash_code(const JitBlock *block)
{
	const u32 size = block->originalSize * 4;

	return IsValidRange(block->originalAddress, size) ? xxh3_64(GetPointerUnchecked(block->originalAddress), size, 0) : 0;
}

void jit_blocks_clear(void)
{
	int i;

	for (i = 0; i < num_blocks; i++)
	{
		if (!blocks[i].invalid)
			restore_op(&blocks[i]);
	}
	num_blocks = 0;
	block_pages_clear(&pages);
	if (link_lists)
		memset(link_lists, 0, LINK_LISTS * sizeof(*link_lists));
}

JitBlock *jit_block_add(u32 address)
{
	JitBlock *block = &blocks[num_blocks++];
	int i;

	memset(block, 0, sizeof(*block));
	block->originalAddress = address;
	for (i = 0; i < MAX_JIT_BLOCK_EXITS; i++)
		block->exitAddress[i] = INVALID_EXIT;
	return block;
}

/* Those whose block is there by now */
static void link_exits(JitBlock *block)
{
	int i;

	if (block->invalid)
		return;
	for (i = 0; i < MAX_JIT_BLOCK_EXITS; i++)
	{
		if (block->exitAddress[i] != INVALID_EXIT && !block->linkStatus[i])
		{
			const JitBlock *to = jit_block_at(block->exitAddress[i]);

			if (to)
			{
				link_exit(jit, block->exitPtrs[i], to->checkedEntry);
				block->linkStatus[i] = true;
			}
		}
	}
}

void jit_block_finish(JitBlock *block, bool link)
{
	const int number = (int)(block - blocks);
	int i, exit;

	block->originalFirstOpcode = mips_instruction_at(block->originalAddress, false);
	WriteUnchecked_U32(block_op(block), block->originalAddress);

	/* Note that this hashes the replaced instruction too, which is intentional. */
	block->compiledHash = hash_code(block);

	block_pages_add(&pages, number, block->originalAddress, block->originalSize * 4);

	if (!link)
		return;
	for (i = 0; i < MAX_JIT_BLOCK_EXITS; i++)
	{
		if (block->exitAddress[i] != INVALID_EXIT)
		{
			int *list = &link_lists[LINK_LIST(block->exitAddress[i])];

			block->exitNext[i] = *list;
			*list = number * MAX_JIT_BLOCK_EXITS + i + 1;
		}
	}

	link_exits(block);
	for (exit = link_lists[LINK_LIST(block->originalAddress)]; exit; )
	{
		JitBlock *from = &blocks[(exit - 1) / MAX_JIT_BLOCK_EXITS];

		i = (exit - 1) % MAX_JIT_BLOCK_EXITS;
		if (from->exitAddress[i] == block->originalAddress)
			link_exits(from);
		exit = from->exitNext[i];
	}
}

/* NULL if it's none of a block that is still there. */
static JitBlock *block_of_op(u32 op)
{
	const u8 *entry = code_base + (op & MIPS_EMUHACK_VALUE_MASK);
	int first = 0, last = num_blocks - 1;

	if (!num_blocks || !MIPS_IS_EMUHACK(op))
		return NULL;
	while (first < last)
	{
		const int middle = (first + last) >> 1;

		if (blocks[middle].normalEntry < entry)
			first = middle + 1;
		else
			last = middle;
	}
	return blocks[first].normalEntry == entry && !blocks[first].invalid ? &blocks[first] : NULL;
}

JitBlock *jit_block_at(u32 address)
{
	JitBlock *block;

	if (!num_blocks || !IsValid4AlignedAddress(address))
		return NULL;
	block = block_of_op(ReadUnchecked_U32(address));
	return block && block->originalAddress == address ? block : NULL;
}

const JitBlock *jit_block_of_code(const u8 *code)
{
	int i;

	for (i = 0; i < num_blocks; i++)
	{
		const JitBlock *block = &blocks[i];

		if (!block->invalid && code >= block->checkedEntry && code < block->normalEntry + block->codeSize)
			return block;
	}
	return NULL;
}

u32 jit_blocks_original_op(u32 op)
{
	const JitBlock *block = block_of_op(op);

	return block ? block->originalFirstOpcode : op;
}

static void destroy_block(JitBlock *block)
{
	int exit;

	block_pages_remove(&pages, (int)(block - blocks));
	restore_op(block);

	/* It's not safe to set normalEntry to 0 here, since we use a binary search
	 * that looks at that later to find blocks. Marking it invalid is enough. */
	block->invalid = true;

	/* The exits to it are free to be linked again. */
	for (exit = link_lists[LINK_LIST(block->originalAddress)]; exit; )
	{
		JitBlock *from = &blocks[(exit - 1) / MAX_JIT_BLOCK_EXITS];
		const int i = (exit - 1) % MAX_JIT_BLOCK_EXITS;

		if (from->exitAddress[i] == block->originalAddress)
			from->linkStatus[i] = false;
		exit = from->exitNext[i];
	}

	if (block->checkedEntry)
		unlink_entry(jit, block->checkedEntry, block->originalAddress);
}

/* This way all goes that was changed by something that didn't say so. */
static void invalidate_changed(void)
{
	int i;

	for (i = 0; i < num_blocks; i++)
	{
		if (!blocks[i].invalid && blocks[i].compiledHash != hash_code(&blocks[i]))
			destroy_block(&blocks[i]);
	}
}

void jit_blocks_invalidate(u32 address, u32 length)
{
	const u32 start = address & 0x1FFFFFFF;
	block_finder_t finder;
	int number;

	if (start + length < start)
	{
		ERROR_LOG(LOG_JIT, "Bad invalidation: %08x with len=%d", address, length);
		return;
	}
	if (start == 0 && length >= 0x1FFFFFFF)
	{
		invalidate_changed();
		return;
	}

	block_pages_find(&pages, &finder, address, length);
	while ((number = block_pages_next(&pages, &finder)) != -1)
		destroy_block(&blocks[number]);
}

void jit_blocks_take_out(void)
{
	int i;

	for (i = 0; i < num_blocks; i++)
	{
		JitBlock *block = &blocks[i];

		block->takenOut = !block->invalid && ReadUnchecked_U32(block->originalAddress) == block_op(block);
		if (block->takenOut)
			WriteUnchecked_U32(block->originalFirstOpcode, block->originalAddress);
	}
}

void jit_blocks_put_back(void)
{
	int i;

	for (i = 0; i < num_blocks; i++)
	{
		JitBlock *block = &blocks[i];

		if (block->takenOut && ReadUnchecked_U32(block->originalAddress) == block->originalFirstOpcode)
			WriteUnchecked_U32(block_op(block), block->originalAddress);
		block->takenOut = false;
	}
}

/* A block compiled over a replacement runs it, and either state may not have it. */
static void dont_keep_replaced(const int *replaced, int count)
{
	int i;

	for (i = 0; i < count; i += 2)
	{
		block_finder_t finder;
		int number;

		block_pages_find(&pages, &finder, (u32)replaced[i], 1);
		while ((number = block_pages_next(&pages, &finder)) != -1)
			blocks[number].loadHash = 0;
	}
}

void jit_blocks_load_begin(const int *replaced, int count)
{
	int i;

	for (i = 0; i < num_blocks; i++)
	{
		JitBlock *block = &blocks[i];

		if (!block->invalid && !MIPS_IS_REPLACEMENT(block->originalFirstOpcode))
			block->loadHash = hash_code(block);
	}
	dont_keep_replaced(replaced, count);
}

void jit_blocks_load_end(const int *replaced, int count)
{
	int i;

	dont_keep_replaced(replaced, count);
	/* Decide on every block before writing any of them, since they can overlap. */
	for (i = 0; i < num_blocks; i++)
	{
		JitBlock *block = &blocks[i];

		block->takenOut = !block->invalid && block->loadHash != 0 && hash_code(block) == block->loadHash &&
			ReadUnchecked_U32(block->originalAddress) == block->originalFirstOpcode;
	}
	/* With none of them in memory, destroying writes nothing there and unlinks what jumps in. */
	for (i = 0; i < num_blocks; i++)
	{
		if (!blocks[i].invalid && !blocks[i].takenOut)
			destroy_block(&blocks[i]);
	}
	jit_blocks_put_back();
}
