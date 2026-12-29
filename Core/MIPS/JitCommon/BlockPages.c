/* Copyright (c) 2026- PPSSPP Project.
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

#include "Core/MIPS/JitCommon/BlockPages.h"

/* The same memory is there cached and uncached, for the kernel and for others. */
#define PHYSICAL(address) ((address) & 0x1FFFFFFF)
/* All of RAM is one after the other in here. The few others may share theirs. */
#define PAGE_OF(address) (((address) >> BLOCK_PAGE_SHIFT) & (BLOCK_PAGES - 1))

bool block_pages_add(block_pages_t *pages, int block, u32 address, u32 size)
{
	block_range_t *range;
	int *head;

	if (!pages->heads && !(pages->heads = (int *)calloc(BLOCK_PAGES, sizeof(*pages->heads))))
		return false;
	if (block >= pages->capacity)
	{
		const int capacity = block < 2048 ? 4096 : block * 2;
		block_range_t *ranges = (block_range_t *)realloc(pages->ranges, capacity * sizeof(*ranges));

		if (!ranges)
			return false;
		pages->ranges = ranges;
		pages->capacity = capacity;
	}

	range = &pages->ranges[block];
	range->start = PHYSICAL(address);
	range->size = size;
	head = &pages->heads[PAGE_OF(range->start)];
	range->next = *head;
	*head = block + 1;
	if (size > pages->longest)
		pages->longest = size;
	return true;
}

void block_pages_remove(block_pages_t *pages, int block)
{
	int *at = &pages->heads[PAGE_OF(pages->ranges[block].start)];

	while (*at && *at != block + 1)
		at = &pages->ranges[*at - 1].next;
	if (*at)
		*at = pages->ranges[block].next;
}

void block_pages_clear(block_pages_t *pages)
{
	if (pages->heads)
		memset(pages->heads, 0, BLOCK_PAGES * sizeof(*pages->heads));
	pages->longest = 0;
}

void block_pages_free(block_pages_t *pages)
{
	free(pages->heads);
	free(pages->ranges);
	memset(pages, 0, sizeof(*pages));
}

int block_pages_at(const block_pages_t *pages, u32 address)
{
	int block;

	if (!pages->heads)
		return -1;
	address = PHYSICAL(address);
	block = pages->heads[PAGE_OF(address)] - 1;
	while (block != -1 && pages->ranges[block].start != address)
		block = pages->ranges[block].next - 1;
	return block;
}

void block_pages_find(const block_pages_t *pages, block_finder_t *finder, u32 address, u32 size)
{
	u32 first;

	finder->start = PHYSICAL(address);
	finder->end = finder->start + size;
	finder->next = 0;
	finder->pages_left = 0;
	if (!pages->longest || !size)
		return;

	/* One that starts before may go on into it. */
	first = finder->start >= pages->longest ? finder->start - pages->longest : 0;
	finder->page = first >> BLOCK_PAGE_SHIFT;
	finder->pages_left = ((finder->end - 1) >> BLOCK_PAGE_SHIFT) - finder->page + 1;
	if (finder->pages_left > BLOCK_PAGES)
		finder->pages_left = BLOCK_PAGES;
}

int block_pages_next(const block_pages_t *pages, block_finder_t *finder)
{
	for (;;)
	{
		const block_range_t *range;
		int block;

		while (!finder->next)
		{
			if (!finder->pages_left)
				return -1;
			finder->next = pages->heads[finder->page++ & (BLOCK_PAGES - 1)];
			finder->pages_left--;
		}

		block = finder->next - 1;
		range = &pages->ranges[block];
		finder->next = range->next;
		if (range->start < finder->end && range->start + range->size > finder->start)
			return block;
	}
}
