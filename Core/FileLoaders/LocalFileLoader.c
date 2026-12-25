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

#include <file/file_path.h>

#include "Common/LogC.h"
#include "Common/File/PositionalFile.h"
#include "Core/FileLoaders/FileLoader.h"

typedef struct {
	file_loader_t base;
	positional_file_t *file;
	char extension[32];
	char path[1];  /* goes on past the end */
} local_loader_t;

/* Not using tolower, to avoid the Turkish I problem. */
void path_lower_extension(const char *path, char *out, size_t out_size)
{
	const char *dot   = strrchr(path, '.');
	const char *slash = strrchr(path, '/');
	size_t i          = 0;
	/* Don't want to detect "df/file" from "/as.df/file" */
	if (dot && (!slash || slash < dot))
		for (; dot[i] && i + 1 < out_size; i++)
			out[i] = dot[i] >= 'A' && dot[i] <= 'Z' ? (char)(dot[i] + ('a' - 'A')) : dot[i];
	out[i] = '\0';
}

void file_loader_close(file_loader_t *loader)
{
	if (loader)
		loader->close(loader);
}

static size_t local_read(file_loader_t *base, int64_t pos, void *data, size_t bytes)
{
	local_loader_t *loader = (local_loader_t *)base;
	if (!loader->file || pos < 0)
		return 0;
	return positional_file_read(loader->file, (uint64_t)pos, data, bytes);
}

static void local_close(file_loader_t *base)
{
	positional_file_close(((local_loader_t *)base)->file);
	free(base);
}

file_loader_t *local_file_loader_open(const char *path)
{
	const size_t len       = strlen(path);
	local_loader_t *loader = (local_loader_t *)calloc(1, sizeof(*loader) + len);
	if (!loader)
		return NULL;
	memcpy(loader->path, path, len + 1);
	path_lower_extension(path, loader->extension, sizeof(loader->extension));
	loader->base.read         = local_read;
	loader->base.close        = local_close;
	loader->base.path         = loader->path;
	loader->base.extension    = loader->extension;
	loader->base.is_directory = len != 0 && path_is_directory(path);
	loader->base.exists       = loader->base.is_directory;
	if (loader->base.is_directory)
		return &loader->base;

	if (len != 0)
		loader->file = positional_file_open(path);
	if (!loader->file)
	{
		ERROR_LOG(LOG_FileSystem, "Failed to open file: '%s'", path);
		return &loader->base;
	}
	loader->base.exists = true;
	loader->base.size   = positional_file_size(loader->file);
	return &loader->base;
}
