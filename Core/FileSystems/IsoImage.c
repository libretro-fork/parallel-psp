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
#include "Core/FileSystems/IsoImage.h"

#define SECTOR BLOCK_DEVICE_SECTOR

/* Where things are in a directory record */
#define REC_SIZE       0
#define REC_SECTOR     2   /* little endian, then the same in big endian */
#define REC_LENGTH     10
#define REC_DATE       18  /* years since 1900, month, day, hour, minute, second, 15 minutes from GMT */
#define REC_FLAGS      25  /* 2 = directory */
#define REC_NAME_LEN   32
#define REC_NAME       33

/* and in the volume descriptor. */
#define DESC_MAGIC     1
#define DESC_ROOT      156

struct iso_chunk {
	struct iso_chunk *next;
	size_t used;
	size_t size;
	/* The memory follows. */
};

#define CHUNK_SIZE 16384

/* Entries and their names go away together, with the image. */
static void *iso_alloc(iso_image_t *iso, size_t size)
{
	struct iso_chunk *chunk = iso->chunks;
	void *mem;
	size = (size + 7) & ~(size_t)7;
	if (!chunk || chunk->size - chunk->used < size)
	{
		chunk = (struct iso_chunk *)malloc(CHUNK_SIZE);
		if (!chunk)
			return NULL;
		chunk->next = iso->chunks;
		chunk->used = (sizeof(*chunk) + 7) & ~(size_t)7;
		chunk->size = CHUNK_SIZE;
		iso->chunks = chunk;
	}
	mem = (u8 *)chunk + chunk->used;
	chunk->used += size;
	return mem;
}

static u32 read_le32(const u8 *p)
{
	return (u32)p[0] | ((u32)p[1] << 8) | ((u32)p[2] << 16) | ((u32)p[3] << 24);
}

static s64 days_from_civil(s64 y, u32 m, u32 d)
{
	s64 era;
	u32 yoe, doy, doe;
	y  -= m <= 2;
	era = (y >= 0 ? y : y - 399) / 400;
	yoe = (u32)(y - era * 400);                               /* [0, 399] */
	doy = (153 * (m > 2 ? m - 3 : m + 9) + 2) / 5 + d - 1;    /* [0, 365] */
	doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;              /* [0, 146096] */
	return era * 146097 + (s64)doe - 719468;
}

static s64 unix_time_from_record(const u8 *date)
{
	if (date[1] < 1 || date[1] > 12 || date[2] < 1 || date[2] > 31)
		return 0;
	return days_from_civil(1900 + (s64)date[0], date[1], date[2]) * 86400
		+ date[3] * 3600 + date[4] * 60 + date[5] - (s64)(s8)date[6] * 15 * 60;
}

iso_image_t *iso_image_open(block_device_t *device, const char **error)
{
	u8 desc[SECTOR];
	iso_image_t *iso;

	if (!block_device_read_blocks(device, 16, 1, desc))
	{
		/* TODO: This is kinda wacky. */
		block_device_report_error(device);
		*error = "ISO: error reading volume descriptor";
		return NULL;
	}
	if (memcmp(desc + DESC_MAGIC, "CD001", 5))
	{
		*error = "ISO: missing CD001 signature";
		return NULL;
	}

	iso = (iso_image_t *)calloc(1, sizeof(*iso));
	if (!iso)
	{
		*error = "ISO: out of memory";
		return NULL;
	}
	iso->device            = device;
	iso->whole.name        = "";
	iso->whole.size        = device->num_blocks;
	iso->root.name         = "";
	iso->root.is_directory = true;
	iso->root.first_sector = read_le32(desc + DESC_ROOT + REC_SECTOR);
	iso->root.dir_size     = read_le32(desc + DESC_ROOT + REC_LENGTH);
	return iso;
}

void iso_image_close(iso_image_t *iso)
{
	struct iso_chunk *chunk;
	if (!iso)
		return;
	for (chunk = iso->chunks; chunk;)
	{
		struct iso_chunk *next = chunk->next;
		free(chunk);
		chunk = next;
	}
	free(iso);
}

/* NULL without memory. */
static iso_entry_t *add_entry(iso_image_t *iso, iso_entry_t *dir, const u8 *record)
{
	const char *name   = (const char *)record + REC_NAME;
	size_t len         = record[REC_NAME_LEN];
	const bool is_file = (record[REC_FLAGS] & 2) == 0;
	bool relative      = false;
	char *stored;
	iso_entry_t *entry;

	if (len == 1 && (name[0] == '\0' || name[0] == '.'))
	{
		name     = ".";
		relative = true;
	}
	else if (len == 1 && name[0] == '\x01')
	{
		name     = "..";
		len      = 2;
		relative = true;
	}
	else
	{
		/* Without the version. */
		const char *end = (const char *)memchr(name, ';', len);
		if (end)
			len = (size_t)(end - name);
	}

	entry = (iso_entry_t *)iso_alloc(iso, sizeof(*entry) + len + 1);
	if (!entry)
		return NULL;
	stored = (char *)(entry + 1);
	memcpy(stored, name, len);
	stored[len]         = '\0';
	entry->name         = stored;
	entry->name_len     = (u32)len;
	entry->parent       = dir;
	entry->children     = NULL;
	entry->next         = NULL;
	entry->first_sector = read_le32(record + REC_SECTOR);
	entry->dir_size     = read_le32(record + REC_LENGTH);
	entry->size         = entry->dir_size;
	entry->is_directory = !is_file;
	entry->valid        = is_file;  /* We don't recurse into those. */
	entry->record_time  = unix_time_from_record(record + REC_DATE);

	if (is_file)
	{
		/* The directory record is untrusted, and callers size host buffers from the size, so
		 * don't let it claim more data than the image contains. Clamp rather than drop the
		 * entry: truncated ISOs are common, and without EBOOT.BIN a game doesn't boot.
		 * In bytes, not whole sectors: an image whose length isn't a multiple of the sector
		 * size still contains its last partial sector, and a file may end there. */
		const u64 first     = (u64)entry->first_sector * SECTOR;
		const s64 available = first >= iso->device->size ? 0 : (s64)(iso->device->size - first);

		/* Round down to avoid any false reports. */
		if ((u64)entry->first_sector + entry->dir_size / SECTOR > iso->device->num_blocks)
		{
			block_device_report_error(iso->device);
			ERROR_LOG(LOG_FileSystem, "File '%s' starts or ends outside ISO. first sector: %u len: %u", entry->name, (unsigned)entry->first_sector, (unsigned)entry->dir_size);
		}
		if (entry->size > available)
			entry->size = available;
	}
	else if (!relative && entry->first_sector == dir->first_sector)
	{
		block_device_report_error(iso->device);
		ERROR_LOG(LOG_FileSystem, "WARNING: Appear to have a recursive file system, breaking recursion. Probably corrupt ISO.");
	}
	return entry;
}

static void read_directory(iso_image_t *iso, iso_entry_t *dir)
{
	const u32 end      = dir->first_sector + (dir->dir_size + 2047) / SECTOR;
	iso_entry_t **tail = &dir->children;
	u32 sector;

	/* It may have been left halfway. */
	while (*tail)
		tail = &(*tail)->next;

	for (sector = dir->first_sector; sector < end; sector++)
	{
		u8 data[SECTOR];
		int offset = 0;
		if (!block_device_read_blocks(iso->device, sector, 1, data))
		{
			block_device_report_error(iso->device);
			ERROR_LOG(LOG_FileSystem, "Error reading block for directory '%s' in sector %u - skipping", dir->name, (unsigned)sector);
			dir->valid = true;  /* Prevents re-reading */
			return;
		}
		/* Hm, this could affect timing... but lazy loading is probably more realistic. */
		iso->last_read_block = sector;

		/* A size of 0: nothing left in this sector. There might be more in the next one. */
		while (offset < SECTOR && data[offset + REC_SIZE] != 0)
		{
			const u8 *record = data + offset;
			iso_entry_t *entry;
			if (offset + REC_NAME > SECTOR || offset + REC_NAME + record[REC_NAME_LEN] > SECTOR)
			{
				block_device_report_error(iso->device);
				ERROR_LOG(LOG_FileSystem, "Directory entry crosses sectors, corrupt iso?");
				return;
			}
			/* The size must cover at least the record's own header and name, or a crafted
			 * sector could have the same bytes read as many entries. */
			if (record[REC_SIZE] < REC_NAME + record[REC_NAME_LEN])
			{
				block_device_report_error(iso->device);
				ERROR_LOG(LOG_FileSystem, "Directory entry size too small, corrupt iso?");
				return;
			}
			offset += record[REC_SIZE];

			entry = add_entry(iso, dir, record);
			if (!entry)
				return;
			*tail = entry;
			tail  = &entry->next;
		}
	}
	dir->valid = true;
}

const iso_entry_t *iso_image_find(iso_image_t *iso, const char *path, size_t path_len)
{
	const char *end    = path + path_len;
	iso_entry_t *entry = &iso->root;

	if (path_len == 0)
		return &iso->whole;  /* Ah, the device! "umd0:" */

	/* Skip "./", then "/" */
	if (end - path > 1 && path[0] == '.' && path[1] == '/')
		path += 2;
	if (path < end && path[0] == '/')
		path++;

	while (path < end)
	{
		const char *slash = (const char *)memchr(path, '/', (size_t)(end - path));
		const size_t len  = (size_t)((slash ? slash : end) - path);
		if (!entry->valid)
			read_directory(iso, entry);
		for (entry = entry->children; entry; entry = entry->next)
			if (entry->name_len == len && !memcmp(entry->name, path, len))
				break;
		if (!entry)
			return NULL;
		path += len;
		if (path < end)
			path++;
	}
	if (!entry->valid)
		read_directory(iso, entry);
	return entry;
}

size_t iso_entry_path(const iso_entry_t *entry, char *out, size_t out_size)
{
	const iso_entry_t *cur;
	size_t len = 0;
	size_t pos;
	/* The root and the whole disc have no parent, and no name. */
	for (cur = entry; cur->parent; cur = cur->parent)
		len += 1 + cur->name_len;
	if (len >= out_size)
		return len;
	out[len] = '\0';
	pos      = len;
	for (cur = entry; cur->parent; cur = cur->parent)
	{
		pos -= cur->name_len;
		memcpy(out + pos, cur->name, cur->name_len);
		out[--pos] = '/';
	}
	return len;
}

bool iso_parse_lbn(const char *filename, u32 *first_sector, u32 *read_size)
{
	/* The format of this is: "/sce_lbn" "0x"? HEX* ANY* "_size" "0x"? HEX* ANY*
	 * That means that "/sce_lbn/_size1/" is perfectly valid.
	 * Most commonly, it looks like /sce_lbn0x10_size0x100 or /sce_lbn10_size100 (always hex.)
	 * If it doesn't starts with /sce_lbn or doesn't have _size, look for a file instead. */
	const char *size;
	unsigned value;
	if (strncmp(filename, "/sce_lbn", 8))
		return false;
	size = strstr(filename, "_size");
	if (!size)
		return false;
	/* TODO: Return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT when >= 32 long but passes above checks. */
	if (strlen(filename) >= 32)
		return false;

	*first_sector = sscanf(filename + 8, "%x", &value) == 1 ? value : 0;
	*read_size    = sscanf(size + 5, "%x", &value) == 1 ? value : 0;
	return true;
}
