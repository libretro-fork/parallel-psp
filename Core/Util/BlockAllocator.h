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

/* Hands out address ranges: what backs sceKernelAllocPartitionMemory and friends. Bookkeeping
 * only, the memory itself is never touched. The blocks tile the range, linked in address order,
 * and live in one array that is kept and reused. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct
{
	u32 start;
	u32 size;
	u32 prev;
	u32 next;
	bool taken;
	char tag[32];
} mem_block_t;

typedef struct BlockAllocator
{
	mem_block_t *blocks;   /* linked by index, 0 is none */
	u32 capacity;
	u32 spare;             /* the unused ones, linked through next */
	u32 bottom;
	u32 top;
	u32 range_start;
	u32 range_size;
	u32 grain;             /* a power of two */
} BlockAllocator;

/* An empty allocator. */
#define BLOCK_ALLOC_INIT(grain) { NULL, 0, 0, 0, 0, 0, 0, (grain) }

/* One free block that covers everything. */
void block_alloc_init(BlockAllocator *a, u32 range_start, u32 range_size);
void block_alloc_shutdown(BlockAllocator *a);

/* These return the address, or -1. size gets rounded up. Without a tag it is "---". */
u32 block_alloc(BlockAllocator *a, u32 *size, bool from_top, const char *tag);
u32 block_alloc_aligned(BlockAllocator *a, u32 *size, u32 size_grain, u32 grain, bool from_top, const char *tag);
u32 block_alloc_at(BlockAllocator *a, u32 position, u32 size, const char *tag);

/* Any address in the block will do. */
bool block_free(BlockAllocator *a, u32 position);
/* Only its start. */
bool block_free_exact(BlockAllocator *a, u32 position);

bool block_is_free(const BlockAllocator *a, u32 addr);
/* -1 outside the range. */
u32 block_start(const BlockAllocator *a, u32 addr);
u32 block_size(const BlockAllocator *a, u32 addr);
/* Never NULL. */
const char *block_tag(const BlockAllocator *a, u32 addr);
u32 block_largest_free(const BlockAllocator *a);
u32 block_total_free(const BlockAllocator *a);

void block_alloc_do_state(PointerWrap *p, BlockAllocator *a);

#ifdef __cplusplus
}
#endif
