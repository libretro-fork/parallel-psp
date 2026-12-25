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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Core/ELF/ParamSFO.h"
#include "Core/Util/SafePath.h"

#define SFO_MAGIC   0x46535000
#define SFO_VERSION 0x00000101

#define SFO_FORMAT_DATA 0x0004
#define SFO_FORMAT_TEXT 0x0204
#define SFO_FORMAT_INT  0x0404

/* No file is anywhere near that. */
#define SFO_MAX_SIZE (16 * 1024 * 1024)

typedef struct
{
	u32 magic;
	u32 version;
	u32 keys;     /* where the names start */
	u32 values;   /* and the values */
	u32 count;
} sfo_header_t;

typedef struct
{
	u16 key;      /* from the start of the names */
	u16 format;
	u32 size;     /* used of max_size */
	u32 max_size;
	u32 value;    /* from the start of the values */
} sfo_index_t;

void sfo_clear(param_sfo_t *sfo)
{
	free(sfo->entries);
	free(sfo->pool);
	memset(sfo, 0, sizeof(*sfo));
}

/* Where the key is, or would go. */
static int find_place(const param_sfo_t *sfo, const char *key, bool *found)
{
	int low  = 0;
	int high = sfo->count;

	*found = false;
	while (low < high)
	{
		const int middle = (low + high) / 2;
		const int order  = strcmp(sfo->pool + sfo->entries[middle].key, key);

		if (order == 0)
		{
			*found = true;
			return middle;
		}
		if (order < 0)
			low = middle + 1;
		else
			high = middle;
	}
	return low;
}

static const sfo_entry_t *find(const param_sfo_t *sfo, const char *key, sfo_type_t type)
{
	bool found;
	const int i = find_place(sfo, key, &found);

	return found && sfo->entries[i].type == type ? &sfo->entries[i] : NULL;
}

/* size bytes and a NUL into the pool. old is what the caller may still be copying from, and to be
 * freed. False without memory. */
static bool pool_add(param_sfo_t *sfo, const void *data, u32 size, u32 *at, char **old)
{
	const u32 needed = sfo->pool_used + size + 1;

	if (needed > sfo->pool_size)
	{
		const u32 wanted = needed + needed / 2 + 256;
		char *grown      = (char *)malloc(wanted);

		if (!grown)
			return false;
		if (sfo->pool_used)
			memcpy(grown, sfo->pool, sfo->pool_used);
		*old           = sfo->pool;
		sfo->pool      = grown;
		sfo->pool_size = wanted;
	}
	*at = sfo->pool_used;
	if (size)
		memcpy(sfo->pool + *at, data, size);
	sfo->pool[*at + size] = '\0';
	sfo->pool_used       += size + 1;
	return true;
}

static void set_value(param_sfo_t *sfo, const char *key, sfo_type_t type, int number, const void *data, u32 size, int max_size)
{
	bool found;
	const int i = find_place(sfo, key, &found);
	char *old   = NULL;
	u32 value   = 0;
	sfo_entry_t *entry;

	if (size > SFO_MAX_SIZE)
		return;
	if (!found && sfo->count == sfo->capacity)
	{
		const int wanted   = sfo->capacity ? sfo->capacity * 2 : 16;
		sfo_entry_t *grown = (sfo_entry_t *)realloc(sfo->entries, wanted * sizeof(*grown));

		if (!grown)
			return;
		sfo->entries  = grown;
		sfo->capacity = wanted;
	}

	/* What was there before is written over if it is large enough. */
	if (type != SFO_INT && found && size < sfo->entries[i].room)
	{
		value = sfo->entries[i].value;
		if (size)
			memmove(sfo->pool + value, data, size);
		sfo->pool[value + size] = '\0';
	}
	else if (type != SFO_INT)
	{
		if (!pool_add(sfo, data, size, &value, &old))
			return;
		free(old);
		old = NULL;
		if (found)
			sfo->entries[i].room = size + 1;
	}

	if (!found)
	{
		u32 name;

		if (!pool_add(sfo, key, (u32)strlen(key), &name, &old))
			return;
		free(old);
		memmove(&sfo->entries[i + 1], &sfo->entries[i], (sfo->count - i) * sizeof(*entry));
		memset(&sfo->entries[i], 0, sizeof(*entry));
		sfo->entries[i].key  = name;
		sfo->entries[i].room = type != SFO_INT ? size + 1 : 0;
		sfo->count++;
	}

	entry           = &sfo->entries[i];
	entry->type     = type;
	entry->number   = number;
	entry->max_size = max_size;
	if (type != SFO_INT)
	{
		entry->value = value;
		entry->size  = size;
	}
}

void sfo_set_int(param_sfo_t *sfo, const char *key, int value, int max_size)
{
	set_value(sfo, key, SFO_INT, value, NULL, 0, max_size);
}

void sfo_set_text(param_sfo_t *sfo, const char *key, const char *text, size_t len, int max_size)
{
	if (len <= SFO_MAX_SIZE)
		set_value(sfo, key, SFO_TEXT, 0, text, (u32)len, max_size);
}

void sfo_set_data(param_sfo_t *sfo, const char *key, const void *data, u32 size, int max_size)
{
	set_value(sfo, key, SFO_DATA, 0, data, size, max_size);
}

void sfo_remove(param_sfo_t *sfo, const char *key)
{
	bool found;
	const int i = find_place(sfo, key, &found);

	if (!found)
		return;
	sfo->count--;
	memmove(&sfo->entries[i], &sfo->entries[i + 1], (sfo->count - i) * sizeof(*sfo->entries));
}

bool sfo_has(const param_sfo_t *sfo, const char *key)
{
	bool found;

	find_place(sfo, key, &found);
	return found;
}

int sfo_int(const param_sfo_t *sfo, const char *key)
{
	const sfo_entry_t *entry = find(sfo, key, SFO_INT);

	return entry ? entry->number : 0;
}

const char *sfo_text(const param_sfo_t *sfo, const char *key)
{
	const sfo_entry_t *entry = find(sfo, key, SFO_TEXT);

	return entry ? sfo->pool + entry->value : "";
}

const u8 *sfo_data(const param_sfo_t *sfo, const char *key, u32 *size)
{
	const sfo_entry_t *entry = find(sfo, key, SFO_DATA);

	*size = entry ? entry->size : 0;
	return entry ? (const u8 *)sfo->pool + entry->value : NULL;
}

int sfo_version_number(const char *version)
{
	int major = 0;
	int minor = 0;

	if (sscanf(version, "%d.%d", &major, &minor) != 2)
		return 0;
	return major * 100 + minor;
}

/* The disc ID names host files and directories (configs, cheats, textures, updates), so one that
 * could escape them is treated as missing. */
static void check_disc_id(param_sfo_t *sfo)
{
	const char *id = sfo_text(sfo, "DISC_ID");
	size_t len;

	id += strspn(id, " \t\r\n");
	len = strlen(id);
	while (len && strchr(" \t\r\n", id[len - 1]))
		len--;
	if (!len || path_is_safe_name(id, len))
		return;
	WARN_LOG(LOG_Loader, "Ignoring unsafe DISC_ID in PARAM.SFO: '%s'", id);
	sfo_remove(sfo, "DISC_ID");
}

bool sfo_read(param_sfo_t *sfo, const u8 *file, size_t size)
{
	sfo_header_t header;
	u32 i;

	if (size < sizeof(header))
		return false;
	memcpy(&header, file, sizeof(header));
	if (header.magic != SFO_MAGIC)
		return false;
	if (header.version != SFO_VERSION)
		WARN_LOG(LOG_Loader, "Unexpected SFO header version: %08x", header.version);
	/* The index must be in there, and where the tables start. */
	if (header.count > (size - sizeof(header)) / sizeof(sfo_index_t) || header.keys > size || header.values > size)
		return false;

	for (i = 0; i < header.count; i++)
	{
		sfo_index_t index;
		u64 key_at, value_at;
		const char *key;
		const char *text;
		const char *end;
		size_t limit;
		int number;

		memcpy(&index, file + sizeof(header) + i * sizeof(index), sizeof(index));
		key_at   = (u64)header.keys + index.key;
		value_at = (u64)header.values + index.value;
		if (key_at >= size || value_at >= size)
			return false;

		/* Without its end it likely ran into a truncated PARAM.SFO. */
		key = (const char *)file + key_at;
		if (!key[0] || !memchr(key, '\0', (size_t)(size - key_at)))
			continue;
		text  = (const char *)file + value_at;
		limit = (size_t)(size - value_at);

		switch (index.format)
		{
		case SFO_FORMAT_INT:
			if (limit < sizeof(number))
				break;
			memcpy(&number, text, sizeof(number));
			sfo_set_int(sfo, key, number, index.max_size);
			break;
		case SFO_FORMAT_DATA:
			if (limit >= index.size)
				sfo_set_data(sfo, key, text, index.size, index.max_size);
			break;
		case SFO_FORMAT_TEXT:
			/* TODO: Likely should use the size here, but there's gotta be a reason we avoided it before. */
			if (index.max_size != 0 && index.max_size < limit)
				limit = index.max_size;
			end = (const char *)memchr(text, '\0', limit);
			sfo_set_text(sfo, key, text, end ? (size_t)(end - text) : limit, index.max_size);
			break;
		}
	}

	check_disc_id(sfo);
	return true;
}

u8 *sfo_write(const param_sfo_t *sfo, size_t *size)
{
	sfo_header_t header;
	u64 total;
	u32 key_size   = 0;
	u32 key_at     = 0;
	u32 value_at   = 0;
	u64 value_size = 0;
	u8 *file;
	int i;

	for (i = 0; i < sfo->count; i++)
	{
		key_size += (u32)strlen(sfo->pool + sfo->entries[i].key) + 1;
		if (sfo->entries[i].max_size > 0)
			value_size += sfo->entries[i].max_size;
	}
	key_size = (key_size + 3) & ~3;

	header.magic   = SFO_MAGIC;
	header.version = SFO_VERSION;
	header.count   = sfo->count;
	header.keys    = sizeof(header) + sfo->count * sizeof(sfo_index_t);
	header.values  = header.keys + key_size;
	total          = header.values + value_size;
	if (total > SFO_MAX_SIZE)
		return NULL;
	file = (u8 *)calloc(1, ((size_t)total + 15) & ~(size_t)15);
	if (!file)
		return NULL;
	*size = (size_t)total;
	memcpy(file, &header, sizeof(header));

	for (i = 0; i < sfo->count; i++)
	{
		const sfo_entry_t *entry = &sfo->entries[i];
		const char *key          = sfo->pool + entry->key;
		const u32 room           = entry->max_size > 0 ? entry->max_size : 0;
		u8 *out                  = file + header.values + value_at;
		sfo_index_t index;
		u32 length;

		index.key      = (u16)key_at;
		index.max_size = room;
		index.value    = value_at;
		if (entry->type == SFO_INT)
		{
			index.format = SFO_FORMAT_INT;
			index.size   = room < 4 ? room : 4;
			if (room >= 4)
				memcpy(out, &entry->number, 4);
			else
				WARN_LOG(LOG_Loader, "SFO key '%s' is an int but only reserves %d bytes, dropping", key, room);
		}
		else
		{
			/* The size of text counts its NUL. */
			const u32 nul = entry->type == SFO_TEXT && room ? 1 : 0;

			length = entry->size < room - nul ? entry->size : room - nul;
			if (length != entry->size)
				WARN_LOG(LOG_Loader, "SFO key '%s': %d bytes truncated to %d", key, entry->size, length);
			index.format = entry->type == SFO_TEXT ? SFO_FORMAT_TEXT : SFO_FORMAT_DATA;
			index.size   = length + nul;
			if (length)
				memcpy(out, sfo->pool + entry->value, length);
		}

		memcpy(file + sizeof(header) + i * sizeof(index), &index, sizeof(index));
		length = (u32)strlen(key) + 1;
		memcpy(file + header.keys + key_at, key, length);
		key_at   += length;
		value_at += room;
	}
	return file;
}
