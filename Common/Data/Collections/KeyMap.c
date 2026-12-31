/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <encodings/xxh3.h>

#include "Common/Data/Collections/KeyMap.h"

static u32 hash_key(const key_map_t *map, const void *key)
{
	const u32 hash = (u32)xxh3_64(key, map->key_size, 0);

	return hash ? hash : 1;
}

/* Where it is, or where it would go */
static u32 place(const key_map_t *map, const void *key, u32 hash)
{
	const u32 mask = map->capacity - 1;
	u32 i = hash & mask;
	/* Never full: see key_map_add(). */
	while (map->hashes[i] && (map->hashes[i] != hash || memcmp(map->keys + (size_t)i * map->key_size, key, map->key_size)))
		i = (i + 1) & mask;
	return i;
}

void **key_map_find(const key_map_t *map, const void *key)
{
	u32 i;

	if (!map->count)
		return NULL;
	i = place(map, key, hash_key(map, key));
	return map->hashes[i] ? &map->values[i] : NULL;
}

static bool grow(key_map_t *map)
{
	const u32 capacity = map->capacity ? map->capacity * 2 : 16;
	key_map_t next = *map;
	u32 i;

	next.values = (void **)calloc(capacity, sizeof(void *) + sizeof(u32) + map->key_size);
	if (!next.values)
		return false;
	next.hashes = (u32 *)(next.values + capacity);
	next.keys = (u8 *)(next.hashes + capacity);
	next.capacity = capacity;
	for (i = 0; i < map->capacity; i++)
	{
		if (map->hashes[i])
		{
			const u8 *key = map->keys + (size_t)i * map->key_size;
			const u32 to = place(&next, key, map->hashes[i]);

			next.hashes[to] = map->hashes[i];
			next.values[to] = map->values[i];
			memcpy(next.keys + (size_t)to * map->key_size, key, map->key_size);
		}
	}
	free(map->values);
	*map = next;
	return true;
}

bool key_map_add(key_map_t *map, const void *key, void *value)
{
	const u32 hash = hash_key(map, key);
	u32 i;

	if (map->count >= map->capacity / 2 && !grow(map))
		return false;
	i = place(map, key, hash);
	map->hashes[i] = hash;
	map->values[i] = value;
	memcpy(map->keys + (size_t)i * map->key_size, key, map->key_size);
	map->count++;
	return true;
}

void *key_map_next(const key_map_t *map, u32 *at)
{
	while (*at < map->capacity)
	{
		const u32 i = (*at)++;

		if (map->hashes[i] && map->values[i])
			return map->values[i];
	}
	return NULL;
}

void key_map_clear(key_map_t *map)
{
	if (map->count)
		memset(map->hashes, 0, map->capacity * sizeof(u32));
	map->count = 0;
}

void key_map_free(key_map_t *map)
{
	free(map->values);
	key_map_init(map, map->key_size);
}
