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

#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "Common/File/VFS/AssetC.h"

static char directory[2048];

void asset_set_directory(const char *path)
{
	strlcpy(directory, path ? path : "", sizeof(directory));
}

bool asset_path(const char *name, char *path, size_t size)
{
	return strlcpy(path, directory, size) < size && strlcat(path, "/", size) < size && strlcat(path, name, size) < size;
}

u8 *asset_read(const char *name, size_t *size)
{
	char path[2048];
	void *data     = NULL;
	int64_t length = 0;

	*size = 0;
	if (path_is_absolute(name))
		strlcpy(path, name, sizeof(path));
	else if (!directory[0] || !asset_path(name, path, sizeof(path)))
		return NULL;
	if (!filestream_read_file(path, &data, &length))
		return NULL;
	*size = (size_t)length;
	return (u8 *)data;
}

void asset_free(u8 *data)
{
	free(data);
}
