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

#include "Core/ELF/SfoFind.h"

#define SFO_HEADER_SIZE 20
#define SFO_ENTRY_SIZE  16

static u32 read_le32(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

int sfo_find(const u8 *sfo, size_t size, const char *key)
{
	const size_t key_size = strlen(key) + 1;
	u32 keys, data, count, i;

	if (size < SFO_HEADER_SIZE || memcmp(sfo, "\0PSF", 4))
		return -1;
	keys  = read_le32(sfo + 8);
	data  = read_le32(sfo + 12);
	count = read_le32(sfo + 16);
	/* The index and where the tables start must be in there. */
	if (count > (size - SFO_HEADER_SIZE) / SFO_ENTRY_SIZE || keys > size || data > size)
		return -1;

	for (i = 0; i < count; i++)
	{
		const u8 *entry         = sfo + SFO_HEADER_SIZE + (size_t)i * SFO_ENTRY_SIZE;
		const size_t key_offset = keys + (size_t)(entry[0] | (entry[1] << 8));
		const u64 data_offset   = (u64)data + read_le32(entry + 12);
		if (key_offset + key_size > size || data_offset >= size)
			continue;
		if (!memcmp(sfo + key_offset, key, key_size))
			return (int)data_offset;
	}
	return -1;
}
