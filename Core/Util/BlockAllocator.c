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

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Common/LogC.h"
#include "Core/Util/BlockAllocator.h"

#define BLOCK_NONE     0
#define BLOCK_FAILED   ((u32)-1)
#define BLOCKS_INITIAL 32

static void block_set_tag(mem_block_t *b, const char *tag)
{
	/* All of it, it is saved as it is. */
	memset(b->tag, 0, sizeof(b->tag));
	strncpy(b->tag, tag, sizeof(b->tag) - 1);
}

/* Makes sure that many can be taken without the array moving. */
static bool block_reserve(BlockAllocator *a, u32 count)
{
	u32 have = 0;
	u32 i;
	u32 capacity;
	mem_block_t *blocks;

	for (i = a->spare; i != BLOCK_NONE && have < count; i = a->blocks[i].next)
		have++;
	if (have >= count)
		return true;

	capacity = a->capacity ? a->capacity * 2 : BLOCKS_INITIAL;
	while (capacity - a->capacity < count + 1)
		capacity *= 2;
	blocks = (mem_block_t *)pool_resize(a->blocks, capacity * sizeof(*blocks));
	if (!blocks)
		return false;
	a->blocks = blocks;
	/* The lowest comes out first. The very first stands for none. */
	for (i = capacity - 1; i >= a->capacity && i != BLOCK_NONE; i--)
	{
		blocks[i].next = a->spare;
		a->spare       = i;
	}
	a->capacity = capacity;
	return true;
}

/* There has to be one, see block_reserve. */
static u32 block_new(BlockAllocator *a, u32 start, u32 size, u32 prev, u32 next)
{
	const u32 index = a->spare;
	mem_block_t *b  = &a->blocks[index];

	a->spare = b->next;
	b->start = start;
	b->size  = size;
	b->taken = false;
	b->prev  = prev;
	b->next  = next;
	block_set_tag(b, "(untitled)");

	if (prev == BLOCK_NONE)
		a->bottom = index;
	else
		a->blocks[prev].next = index;
	if (next == BLOCK_NONE)
		a->top = index;
	else
		a->blocks[next].prev = index;
	return index;
}

static void block_remove(BlockAllocator *a, u32 index)
{
	mem_block_t *b = &a->blocks[index];

	if (b->prev == BLOCK_NONE)
		a->bottom = b->next;
	else
		a->blocks[b->prev].next = b->next;
	if (b->next == BLOCK_NONE)
		a->top = b->prev;
	else
		a->blocks[b->next].prev = b->prev;
	b->next  = a->spare;
	a->spare = index;
}

static void block_split_before(BlockAllocator *a, u32 index, u32 size)
{
	mem_block_t *b = &a->blocks[index];

	block_new(a, b->start, size, b->prev, index);
	b->start += size;
	b->size  -= size;
}

static void block_split_after(BlockAllocator *a, u32 index, u32 size)
{
	mem_block_t *b = &a->blocks[index];

	block_new(a, b->start + b->size - size, size, index, b->next);
	b->size -= size;
}

static u32 block_take(BlockAllocator *a, u32 index, const char *tag)
{
	mem_block_t *b = &a->blocks[index];

	b->taken = true;
	block_set_tag(b, tag ? tag : "---");
	return b->start;
}

static u32 block_find(const BlockAllocator *a, u32 addr)
{
	u32 i;

	for (i = a->bottom; i != BLOCK_NONE; i = a->blocks[i].next)
	{
		const mem_block_t *b = &a->blocks[i];

		if (b->start <= addr && b->start + b->size > addr)
			return i;
	}
	return BLOCK_NONE;
}

static void block_list(const BlockAllocator *a)
{
	u32 i;

	INFO_LOG(LOG_sceKernel, "-----------");
	for (i = a->bottom; i != BLOCK_NONE; i = a->blocks[i].next)
	{
		const mem_block_t *b = &a->blocks[i];

		INFO_LOG(LOG_sceKernel, "Block: %08x - %08x size %08x taken=%i tag=%s", b->start, b->start + b->size, b->size, b->taken ? 1 : 0, b->tag);
	}
	INFO_LOG(LOG_sceKernel, "-----------");
}

static u32 block_out_of_memory(const BlockAllocator *a, u32 size)
{
	block_list(a);
	ERROR_LOG(LOG_sceKernel, "Block Allocator (%08x-%08x) failed to allocate %i (%08x) bytes of contiguous memory", a->range_start, a->range_start + a->range_size, size, size);
	return BLOCK_FAILED;
}

void block_alloc_init(BlockAllocator *a, u32 range_start, u32 range_size)
{
	block_alloc_shutdown(a);
	a->range_start = range_start;
	a->range_size  = range_size;
	if (block_reserve(a, 1))
		block_new(a, range_start, range_size, BLOCK_NONE, BLOCK_NONE);
}

void block_alloc_shutdown(BlockAllocator *a)
{
	pool_free(a->blocks);
	a->blocks   = NULL;
	a->capacity = 0;
	a->spare    = BLOCK_NONE;
	a->bottom   = BLOCK_NONE;
	a->top      = BLOCK_NONE;
}

u32 block_alloc_aligned(BlockAllocator *a, u32 *size, u32 size_grain, u32 grain, bool from_top, const char *tag)
{
	u32 i;

	if (*size == 0 || *size > a->range_size)
	{
		ERROR_LOG(LOG_sceKernel, "Clearly bogus size: %08x - failing allocation", *size);
		return BLOCK_FAILED;
	}

	/* It could be off step, but the grain should generally be a power of 2. */
	if (grain < a->grain)
		grain = a->grain;
	if (size_grain < a->grain)
		size_grain = a->grain;
	*size = (*size + size_grain - 1) & ~(size_grain - 1);

	if (!block_reserve(a, 2))
		return BLOCK_FAILED;

	if (!from_top)
	{
		for (i = a->bottom; i != BLOCK_NONE; i = a->blocks[i].next)
		{
			const mem_block_t *b = &a->blocks[i];
			u32 offset;
			u32 needed;

			if (b->taken)
				continue;
			offset = b->start % grain;
			if (offset != 0)
				offset = grain - offset;
			needed = offset + *size;
			if (b->size < needed)
				continue;

			if (b->size != needed)
				block_split_after(a, i, b->size - needed);
			if (offset >= a->grain)
				block_split_before(a, i, offset);
			return block_take(a, i, tag);
		}
	}
	else
	{
		for (i = a->top; i != BLOCK_NONE; i = a->blocks[i].prev)
		{
			const mem_block_t *b = &a->blocks[i];
			u32 offset;
			u32 needed;

			if (b->taken)
				continue;
			offset = (b->start + b->size - *size) % grain;
			needed = offset + *size;
			if (b->size < needed)
				continue;

			if (b->size != needed)
				block_split_before(a, i, b->size - needed);
			if (offset >= a->grain)
				block_split_after(a, i, offset);
			return block_take(a, i, tag);
		}
	}
	return block_out_of_memory(a, *size);
}

u32 block_alloc(BlockAllocator *a, u32 *size, bool from_top, const char *tag)
{
	/* Aligned in case block_alloc_at was used. */
	return block_alloc_aligned(a, size, a->grain, a->grain, from_top, tag);
}

u32 block_alloc_at(BlockAllocator *a, u32 position, u32 size, const char *tag)
{
	u32 aligned_position = position;
	u32 aligned_size     = size;
	u32 index;
	const mem_block_t *b;

	if (size > a->range_size)
	{
		ERROR_LOG(LOG_sceKernel, "Clearly bogus size: %08x - failing allocation", size);
		return BLOCK_FAILED;
	}

	/* Whole blocks: down with the position, up with the size. */
	if (position & (a->grain - 1))
	{
		DEBUG_LOG(LOG_sceKernel, "Position %08x does not align to grain.", position);
		aligned_position &= ~(a->grain - 1);
		aligned_size     += position - aligned_position;
	}
	aligned_size = (aligned_size + a->grain - 1) & ~(a->grain - 1);
	size         = aligned_size - (position - aligned_position);

	index = block_find(a, aligned_position);
	if (index == BLOCK_NONE)
	{
		ERROR_LOG(LOG_sceKernel, "Block allocator AllocAt failed :( %08x, %i", position, size);
		return block_out_of_memory(a, aligned_size);
	}
	b = &a->blocks[index];
	if (b->taken)
	{
		ERROR_LOG(LOG_sceKernel, "Block allocator AllocAt failed, block taken! %08x, %i", position, size);
		return BLOCK_FAILED;
	}
	if (b->start + b->size < aligned_position + aligned_size)
	{
		ERROR_LOG(LOG_sceKernel, "Block allocator AllocAt failed, not enough contiguous space %08x, %i", position, size);
		return BLOCK_FAILED;
	}
	if (!block_reserve(a, 2))
		return BLOCK_FAILED;

	b = &a->blocks[index];
	if (b->start != aligned_position)
		block_split_before(a, index, aligned_position - b->start);
	if (b->size != aligned_size)
		block_split_after(a, index, b->size - aligned_size);
	block_take(a, index, tag);
	return position;
}

/* Merges it with the free ones around it. */
static void block_release(BlockAllocator *a, u32 index)
{
	mem_block_t *b = &a->blocks[index];

	b->taken = false;
	while (b->prev != BLOCK_NONE && !a->blocks[b->prev].taken)
	{
		const u32 prev = b->prev;

		a->blocks[prev].size += b->size;
		block_remove(a, index);
		index = prev;
		b     = &a->blocks[index];
	}
	while (b->next != BLOCK_NONE && !a->blocks[b->next].taken)
	{
		b->size += a->blocks[b->next].size;
		block_remove(a, b->next);
	}
}

bool block_free(BlockAllocator *a, u32 position)
{
	const u32 index = block_find(a, position);

	if (index == BLOCK_NONE || !a->blocks[index].taken)
	{
		ERROR_LOG(LOG_sceKernel, "BlockAllocator : invalid free %08x", position);
		return false;
	}
	block_release(a, index);
	return true;
}

bool block_free_exact(BlockAllocator *a, u32 position)
{
	const u32 index = block_find(a, position);

	if (index == BLOCK_NONE || !a->blocks[index].taken || a->blocks[index].start != position)
	{
		ERROR_LOG(LOG_sceKernel, "BlockAllocator : invalid free %08x", position);
		return false;
	}
	block_release(a, index);
	return true;
}

bool block_is_free(const BlockAllocator *a, u32 addr)
{
	const u32 index = block_find(a, addr);

	return index != BLOCK_NONE && !a->blocks[index].taken;
}

u32 block_start(const BlockAllocator *a, u32 addr)
{
	const u32 index = block_find(a, addr);

	return index != BLOCK_NONE ? a->blocks[index].start : (u32)-1;
}

u32 block_size(const BlockAllocator *a, u32 addr)
{
	const u32 index = block_find(a, addr);

	return index != BLOCK_NONE ? a->blocks[index].size : (u32)-1;
}

const char *block_tag(const BlockAllocator *a, u32 addr)
{
	const u32 index = block_find(a, addr);

	return index != BLOCK_NONE ? a->blocks[index].tag : "";
}

u32 block_largest_free(const BlockAllocator *a)
{
	u32 largest = 0;
	u32 i;

	for (i = a->bottom; i != BLOCK_NONE; i = a->blocks[i].next)
	{
		if (!a->blocks[i].taken && a->blocks[i].size > largest)
			largest = a->blocks[i].size;
	}
	if (largest & (a->grain - 1))
		WARN_LOG(LOG_HLE, "GetLargestFreeBlockSize: free size %08x does not align to grain %08x.", largest, a->grain);
	return largest;
}

u32 block_total_free(const BlockAllocator *a)
{
	u32 sum = 0;
	u32 i;

	for (i = a->bottom; i != BLOCK_NONE; i = a->blocks[i].next)
	{
		if (!a->blocks[i].taken)
			sum += a->blocks[i].size;
	}
	if (sum & (a->grain - 1))
		WARN_LOG(LOG_HLE, "GetTotalFreeBytes: free size %08x does not align to grain %08x.", sum, a->grain);
	return sum;
}

static void block_do_state(PointerWrap *p, mem_block_t *b)
{
	STATE_DO(p, b->start);
	STATE_DO(p, b->size);
	STATE_DO(p, b->taken);
	STATE_DO(p, b->tag);
	b->tag[sizeof(b->tag) - 1] = 0;
}

void block_alloc_do_state(PointerWrap *p, BlockAllocator *a)
{
	/* Before version 2 every block was a section. */
	const int ver = state_section(p, "BlockAllocator", 1, 2);
	int count     = 0;
	u32 i;

	if (!ver)
		return;

	if (state_loading(p))
	{
		int n;

		block_alloc_shutdown(a);
		count = state_count(p, 0, sizeof(u32) + sizeof(u32) + 1 + sizeof(((mem_block_t *)0)->tag));
		if (!block_reserve(a, (u32)count))
		{
			state_fail(p);
			count = 0;
		}
		for (n = 0; n < count; n++)
		{
			i = block_new(a, 0, 0, a->top, BLOCK_NONE);
			if (ver >= 2)
				block_do_state(p, &a->blocks[i]);
			else if (state_section(p, "Block", 1, 1))
			{
				block_do_state(p, &a->blocks[i]);
				state_section_end(p, "Block");
			}
		}
	}
	else
	{
		/* None at all if it was never set up, which is fine. */
		for (i = a->bottom; i != BLOCK_NONE; i = a->blocks[i].next)
			count++;
		state_count(p, count, 1);
		for (i = a->bottom; i != BLOCK_NONE; i = a->blocks[i].next)
			block_do_state(p, &a->blocks[i]);
	}

	STATE_DO(p, a->range_start);
	STATE_DO(p, a->range_size);
	STATE_DO(p, a->grain);
	state_section_end(p, "BlockAllocator");
}
