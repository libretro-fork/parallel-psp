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

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <zip/rzip_archive.h>

#include "Common/File/HostFile.h"
#include "Common/File/PositionalFile.h"
#include "Common/LogC.h"
#include "GPU/Common/TexturePack.h"

/* What an entry of a ZIP file says about its size is only believed up to here. */
#define MAX_ENTRY_SIZE (1u << 30)

typedef struct zip_name
{
	const char *name;
	u32 entry;
} zip_name_t;

struct texture_pack
{
	/* The directory in it is parsed once, and every read has its own handle, so that readers
	 * need no lock. */
	rzip_archive_t *zip;
	positional_file_t *file;
	zip_name_t *names;  /* sorted */
	u32 count;
	char directory[HOST_PATH_SIZE];
};

static int64_t read_file(void *userdata, uint64_t offset, void *dst, size_t size)
{
	return (int64_t)positional_file_read((positional_file_t *)userdata, offset, dst, size);
}

static int compare_names(const void *a, const void *b)
{
	const zip_name_t *x = (const zip_name_t *)a;
	const zip_name_t *y = (const zip_name_t *)b;
	const int order = strcasecmp(x->name, y->name);

	if (order)
		return order;
	return x->entry < y->entry ? -1 : x->entry > y->entry;
}

static bool open_zip(texture_pack_t *pack, const char *path)
{
	u32 count, i;

	pack->file = positional_file_open(path);
	if (!pack->file || rzip_archive_open(&pack->zip, NULL, (uint64_t)positional_file_size(pack->file), read_file, pack->file) != RZIP_OK)
	{
		pack->zip = NULL;
		return false;
	}
	count = rzip_archive_num_entries(pack->zip);
	pack->names = (zip_name_t *)malloc((count + 1) * sizeof(*pack->names));
	if (!pack->names)
		return false;
	for (i = 0; i < count; i++)
	{
		const rzip_entry_t *entry = rzip_archive_entry(pack->zip, i);

		if (entry->is_dir)
			continue;
		pack->names[pack->count].name = entry->name;
		pack->names[pack->count++].entry = i;
	}
	qsort(pack->names, pack->count, sizeof(*pack->names), compare_names);
	return true;
}

static void close_zip(texture_pack_t *pack)
{
	if (pack->zip)
		rzip_archive_close(pack->zip);
	if (pack->file)
		positional_file_close(pack->file);
	free(pack->names);
	pack->zip = NULL;
	pack->file = NULL;
	pack->names = NULL;
	pack->count = 0;
}

texture_pack_t *texture_pack_open(const char *directory)
{
	texture_pack_t *pack = (texture_pack_t *)calloc(1, sizeof(*pack));

	if (!pack)
		return NULL;
	fill_pathname_join(pack->directory, directory, "textures.zip", sizeof(pack->directory));
	if (!path_is_valid(pack->directory) || !open_zip(pack, pack->directory))
		close_zip(pack);
	strlcpy(pack->directory, directory, sizeof(pack->directory));
	return pack;
}

void texture_pack_close(texture_pack_t *pack)
{
	if (!pack)
		return;
	close_zip(pack);
	free(pack);
}

bool texture_pack_is_zip(const texture_pack_t *pack)
{
	return pack->zip != NULL;
}

static u8 *read_entry(const texture_pack_t *pack, const char *name, size_t *size)
{
	const rzip_entry_t *entry;
	size_t length = 0;
	u32 low = 0;
	u32 high = pack->count;
	u8 *data;

	/* The first of the same name */
	while (low < high)
	{
		const u32 middle = low + (high - low) / 2;

		if (strcasecmp(pack->names[middle].name, name) < 0)
			low = middle + 1;
		else
			high = middle;
	}
	if (low == pack->count || strcasecmp(pack->names[low].name, name))
		return NULL;

	entry = rzip_archive_entry(pack->zip, pack->names[low].entry);
	if (entry->size > MAX_ENTRY_SIZE)
	{
		ERROR_LOG(LOG_IO, "%s in the ZIP file claims an implausible size, refusing to read", name);
		return NULL;
	}
	data = (u8 *)malloc((size_t)entry->size + 1);
	if (!data)
		return NULL;
	if (rzip_archive_extract_into(pack->zip, pack->names[low].entry, data, (size_t)entry->size, &length) != RZIP_OK || length != entry->size)
	{
		ERROR_LOG(LOG_IO, "Error reading %s from the ZIP file", name);
		free(data);
		return NULL;
	}
	data[length] = 0;
	*size = length;
	return data;
}

u8 *texture_pack_read(const texture_pack_t *pack, const char *name, size_t *size)
{
	char *path;
	void *data = NULL;
	int64_t length = 0;
	size_t room;

	if (pack->zip)
		return read_entry(pack, name, size);

	room = strlen(pack->directory) + strlen(name) + 2;
	path = (char *)malloc(room);
	if (!path)
		return NULL;
	fill_pathname_join(path, pack->directory, name, room);
	if (!path_is_valid(path) || path_is_directory(path) || !filestream_read_file(path, &data, &length))
		data = NULL;
	free(path);
	*size = data ? (size_t)length : 0;
	return (u8 *)data;
}

void texture_pack_list(const texture_pack_t *pack, void (*found)(void *arg, const char *name), void *arg)
{
	host_dir_t dir;
	host_file_info_t info;
	char *path;
	u32 i;

	if (pack->zip)
	{
		for (i = 0; i < pack->count; i++)
		{
			if (!strchr(pack->names[i].name, '/'))
				found(arg, pack->names[i].name);
		}
		return;
	}

	path = (char *)malloc(HOST_PATH_SIZE);
	if (path && strlcpy(path, pack->directory, HOST_PATH_SIZE) < HOST_PATH_SIZE && host_dir_open(&dir, path, HOST_PATH_SIZE))
	{
		while (host_dir_next(&dir, &info))
		{
			if (!info.is_directory)
				found(arg, dir.name);
		}
		host_dir_close(&dir);
	}
	free(path);
}
