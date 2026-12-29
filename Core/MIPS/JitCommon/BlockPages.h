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

/* Which of a jit's blocks are of code in a range of the guest's memory. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

/* These have a list each, of the blocks that start there. */
#define BLOCK_PAGE_SHIFT 10
#define BLOCK_PAGES 0x10000

typedef struct block_range
{
	u32 start;
	u32 size;
	int next;
} block_range_t;

typedef struct block_pages
{
	/* The first block of a page and 1, so that it is 0 if there is none */
	int *heads;
	/* By block */
	block_range_t *ranges;
	int capacity;
	/* The size of the longest one there has been */
	u32 longest;
} block_pages_t;

/* For going through those that overlap a range. The one it is at may be removed. */
typedef struct block_finder
{
	u32 start;
	u32 end;
	u32 page;
	u32 pages_left;
	int next;
} block_finder_t;

#ifdef __cplusplus
extern "C" {
#endif

/* In bytes. False without memory for it. */
bool block_pages_add(block_pages_t *pages, int block, u32 address, u32 size);
void block_pages_remove(block_pages_t *pages, int block);
void block_pages_clear(block_pages_t *pages);
void block_pages_free(block_pages_t *pages);
/* The last one that was added and starts there, -1 if there is none */
int block_pages_at(const block_pages_t *pages, u32 address);

void block_pages_find(const block_pages_t *pages, block_finder_t *finder, u32 address, u32 size);
/* -1 after the last one */
int block_pages_next(const block_pages_t *pages, block_finder_t *finder);

#ifdef __cplusplus
}
#endif
