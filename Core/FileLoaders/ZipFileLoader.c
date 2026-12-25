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

#include <stdlib.h>
#include <string.h>

#include <zip/rzip_archive.h>

#include "Common/LogC.h"
#include "Core/FileLoaders/FileLoader.h"

typedef struct {
	file_loader_t base;
	file_loader_t *backend;
	rzip_archive_t *zip;
	rzip_seek_t *seek;     /* deflated members */
	uint64_t data_offset;  /* stored ones: where the bytes start in the zip */
	char extension[32];
} zip_loader_t;

static int64_t backend_read(void *userdata, uint64_t off, void *dst, size_t len)
{
	return (int64_t)file_loader_read((file_loader_t *)userdata, off, dst, len);
}

static size_t zip_read(file_loader_t *base, int64_t pos, void *data, size_t bytes)
{
	zip_loader_t *loader = (zip_loader_t *)base;
	uint64_t end;
	if (pos < 0 || pos >= base->size)
		return 0;
	if ((uint64_t)bytes > (uint64_t)(base->size - pos))
		bytes = (size_t)(base->size - pos);
	if (!loader->seek)
		return file_loader_read(loader->backend, loader->data_offset + pos, data, bytes);

	/* Index on until the range is covered, then decode from the nearest point. */
	end = (uint64_t)pos + bytes;
	while (rzip_seek_covered(loader->seek) < end)
	{
		const int state = rzip_seek_build(loader->seek, end);
		if (state < 0)
		{
			ERROR_LOG(LOG_IO, "ZIP member is corrupt (%d)", state);
			return 0;
		}
		if (state == 1)
			break;
	}
	if (rzip_seek_read(loader->seek, (uint64_t)pos, (uint8_t *)data, bytes) != RZIP_OK)
	{
		ERROR_LOG(LOG_IO, "ZIP read failed at %lld", (long long)pos);
		return 0;
	}
	return bytes;
}

static void zip_close(file_loader_t *base)
{
	zip_loader_t *loader = (zip_loader_t *)base;
	if (loader->seek)
		rzip_seek_free(loader->seek);
	if (loader->zip)
		rzip_archive_close(loader->zip);
	file_loader_close(loader->backend);
	free(loader);
}

/* Whether name ends with end, which is in lower case, in any case. ASCII only, to avoid the
 * Turkish I problem. */
static bool ends_with(const char *name, size_t len, const char *end)
{
	const size_t end_len = strlen(end);
	size_t i;
	if (len < end_len)
		return false;
	name += len - end_len;
	for (i = 0; i < end_len; i++)
	{
		const char c = name[i] >= 'A' && name[i] <= 'Z' ? (char)(name[i] + ('a' - 'A')) : name[i];
		if (c != end[i])
			return false;
	}
	return true;
}

static bool contains(const char *name, size_t len, const char *part)
{
	const size_t part_len = strlen(part);
	for (; len >= part_len; len--)
		if (ends_with(name, len, part))
			return true;
	return false;
}

/* The member to run, or -1: a disc image, or else a frame dump. A zip with a game or textures
 * to install is neither. */
static int find_content(const rzip_archive_t *zip)
{
	const uint32_t count = rzip_archive_num_entries(zip);
	int image            = -1;
	int dump             = -1;
	bool textures        = false;
	uint32_t i;

	for (i = 0; i < count; i++)
	{
		const char *name = rzip_archive_entry(zip, i)->name;
		const char *slash;
		size_t len;
		int slashes = 0;
		if (!name)
			continue;
		len = strlen(name);
		/* Directories, which not all zips include, and what macOS adds. */
		if ((len > 0 && name[len - 1] == '/') || (len >= 9 && ends_with(name, 9, "__macosx/")))
			continue;
		for (slash = strchr(name, '/'); slash; slash = strchr(slash + 1, '/'))
			slashes++;

		if (contains(name, len, "eboot.pbp"))
		{
			if (slashes >= 1)
				return -1;
		}
		else if (ends_with(name, len, ".iso") || ends_with(name, len, ".cso") || ends_with(name, len, ".chd"))
		{
			/* In the root or one level down. */
			if (slashes > 1)
				continue;
			if (image == -1)
				image = (int)i;
			else
				INFO_LOG(LOG_Loader, "More than one disc image in the zip. Ignoring '%s'", name);
		}
		else if (contains(name, len, "textures.ini"))
			textures = true;
		else if (ends_with(name, len, ".ppdmp"))
			dump = (int)i;
	}
	if (image != -1)
		return image;
	return textures ? -1 : dump;
}

file_loader_t *zip_file_loader_open(file_loader_t *backend)
{
	zip_loader_t *loader = (zip_loader_t *)calloc(1, sizeof(*loader));
	const rzip_entry_t *entry;
	int index;

	if (!loader)
		return NULL;
	if (rzip_archive_open(&loader->zip, NULL, (uint64_t)backend->size, backend_read, backend) != RZIP_OK)
	{
		ERROR_LOG(LOG_IO, "Failed to open ZIP archive: %s", backend->path);
		loader->zip = NULL;
		goto fail;
	}
	index = find_content(loader->zip);
	if (index < 0)
		goto fail;

	entry = rzip_archive_entry(loader->zip, (uint32_t)index);
	path_lower_extension(entry->name, loader->extension, sizeof(loader->extension));
	if (entry->method == RZIP_METHOD_STORED)
	{
		if (entry->csize != entry->size)
		{
			ERROR_LOG(LOG_IO, "Stored ZIP member %d has mismatched sizes", index);
			goto fail;
		}
		loader->data_offset = entry->data_off;
	}
	else
	{
		loader->seek = rzip_seek_new(loader->zip, (uint32_t)index, 0);
		if (!loader->seek)
		{
			ERROR_LOG(LOG_IO, "Can't read ZIP member %d (method %u)", index, (unsigned)entry->method);
			goto fail;
		}
	}
	loader->backend        = backend;
	loader->base.read      = zip_read;
	loader->base.close     = zip_close;
	loader->base.size      = (int64_t)entry->size;
	loader->base.path      = backend->path;
	loader->base.extension = loader->extension;
	loader->base.exists    = true;
	return &loader->base;

fail:
	/* Without a backend, which isn't closed with it. */
	zip_close(&loader->base);
	return NULL;
}
