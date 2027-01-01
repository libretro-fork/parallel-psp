/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* Pointers by keys of any fixed size, which are compared whole: shaders by their IDs, state objects by the state. There
 * is no way to take one out, only all of them. */

#pragma once

#include <stddef.h>

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct key_map
{
	void **values;          /* capacity of each, in one piece of memory */
	u32 *hashes;            /* 0: free */
	u8 *keys;
	u32 capacity;           /* a power of two, or 0 */
	u32 count;
	u32 key_size;
} key_map_t;

/* A key is its bytes, so it can't have padding that isn't cleared. */
static INLINE void key_map_init(key_map_t *map, u32 key_size)
{
	map->values = NULL;
	map->hashes = NULL;
	map->keys = NULL;
	map->capacity = 0;
	map->count = 0;
	map->key_size = key_size;
}

/* NULL if it isn't there. What it points to is the value, until another is added. */
void **key_map_find(const key_map_t *map, const void *key);
/* Of a key that isn't there. False if there is no memory for it */
bool key_map_add(key_map_t *map, const void *key, void *value);
/* The next value from *at on, which starts at 0. NULL after the last; values that are NULL are skipped. */
void *key_map_next(const key_map_t *map, u32 *at);
/* The key of the value it gave, with what *at is then */
#define key_map_key(map, at) ((const void *)((map)->keys + (size_t)((at) - 1) * (map)->key_size))
/* Keeps the memory */
void key_map_clear(key_map_t *map);
void key_map_free(key_map_t *map);

#ifdef __cplusplus
}
#endif
