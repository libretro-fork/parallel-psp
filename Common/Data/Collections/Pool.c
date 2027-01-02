/* Copyright (c) 2027- PPSSPP Project.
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

#include <stdlib.h>
#include <string.h>

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Data/Collections/Pool.h"

/* Every size has its header, which keeps what is after it aligned as malloc would. Sizes are rounded
 * up to a quarter of a power of two. */
#define HEADER     16
#define SMALLEST   64
#define PER_POWER  4
#define CLASSES    65               /* up to 4 MiB */
#define LARGEST    (4u << 20)
#define NO_CLASS   CLASSES

/* The small ones are cut from chunks. */
#define CHUNK_SIZE (256u << 10)
#define CHUNK_MOST (16u << 10)

/* With a sanitizer each comes from the heap, where what is used after it was freed is noticed. */
#if defined(__SANITIZE_ADDRESS__)
#define POOL_KEEPS 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define POOL_KEEPS 0
#endif
#endif
#ifndef POOL_KEEPS
#define POOL_KEEPS 1
#endif

typedef union header
{
	struct
	{
		size_t room;       /* after the header */
		u32 size_class;
	} used;
	union header *next;    /* of the free ones, or of the pieces */
	u8 size[HEADER];
} header_t;

static header_t *free_ones[CLASSES];
static header_t *pieces;   /* all that was taken from the heap */
static u8 *chunk;
static size_t chunk_left;
static size_t in_use;

/* Rounds bytes up to what the class has. */
static u32 class_of(size_t *bytes)
{
	size_t power = SMALLEST;
	u32 first    = 0;
	size_t step;
	u32 i;

	if (*bytes > LARGEST || !POOL_KEEPS)
		return NO_CLASS;
	if (*bytes <= SMALLEST)
	{
		*bytes = SMALLEST;
		return 0;
	}
	while (power * 2 < *bytes)
	{
		power *= 2;
		first += PER_POWER;
	}
	step   = power / PER_POWER;
	i      = (u32)((*bytes - power + step - 1) / step);
	*bytes = power + i * step;
	return first + i;
}

/* NULL without memory. */
static u8 *take_piece(size_t bytes)
{
	header_t *piece = (header_t *)malloc(HEADER + bytes);

	if (!piece)
		return NULL;
	piece->next = pieces;
	pieces      = piece;
	return (u8 *)(piece + 1);
}

static header_t *take(size_t bytes)
{
	u8 *at;

	if (bytes > CHUNK_MOST)
		return (header_t *)take_piece(bytes);
	if (chunk_left < bytes)
	{
		at = take_piece(CHUNK_SIZE);
		if (!at)
			return NULL;
		chunk      = at;
		chunk_left = CHUNK_SIZE;
	}
	at          = chunk;
	chunk      += bytes;
	chunk_left -= bytes;
	return (header_t *)at;
}

static void *get(size_t size, bool zeroed)
{
	size_t bytes = size + HEADER;
	u32 size_class;
	header_t *h;

	if (bytes < size)
		return NULL;
	size_class = class_of(&bytes);
	if (size_class == NO_CLASS)
		h = (header_t *)(zeroed ? calloc(1, bytes) : malloc(bytes));
	else if ((h = free_ones[size_class]))
		free_ones[size_class] = h->next;
	else
		h = take(bytes);
	if (!h)
		return NULL;
	if (size_class != NO_CLASS)
	{
		in_use++;
		if (zeroed)
			memset(h + 1, 0, bytes - HEADER);
	}
	h->used.room       = bytes - HEADER;
	h->used.size_class = size_class;
	return h + 1;
}

void *pool_alloc(size_t size)
{
	return get(size, true);
}

void *pool_get(size_t size)
{
	return get(size, false);
}

void *pool_resize(void *p, size_t size)
{
	const size_t room = p ? ((header_t *)p - 1)->used.room : 0;
	void *more;

	if (p && size <= room)
		return p;
	more = pool_alloc(size);
	if (more && p)
	{
		memcpy(more, p, room);
		pool_free(p);
	}
	return more;
}

void pool_free(void *p)
{
	header_t *h;
	u32 size_class;

	if (!p)
		return;
	h          = (header_t *)p - 1;
	size_class = h->used.size_class;
	if (size_class == NO_CLASS)
	{
		free(h);
		return;
	}
	in_use--;
	h->next               = free_ones[size_class];
	free_ones[size_class] = h;
}

void pool_release(void)
{
	if (in_use)
		return;
	while (pieces)
	{
		header_t *piece = pieces;

		pieces = piece->next;
		free(piece);
	}
	memset(free_ones, 0, sizeof(free_ones));
	chunk      = NULL;
	chunk_left = 0;
}
