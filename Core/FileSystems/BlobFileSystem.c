/* Copyright (c) 2017- PPSSPP Project.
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

#include "Common/LogC.h"
#include "Core/FileSystems/BlobFileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"

typedef struct {
	u32 handle;
	s64 position;
} open_file_t;

typedef struct {
	file_system_t fs;
	file_loader_t *loader;
	const char *name;
} blob_t;

static int open_path(file_system_t *fs, char *path, int access, const char *device)
{
	open_file_t file;

	(void)path;
	(void)access;
	(void)device;
	file.handle   = pspfs_new_handle();
	file.position = 0;
	return open_files_add(&fs->files, &file) ? (int)file.handle : (int)SCE_KERNEL_ERROR_ERRNO_NO_MEMORY;
}

static void close_file(file_system_t *fs, void *file)
{
	(void)fs;
	(void)file;
}

static s64 read_file(file_system_t *fs, void *item, u8 *data, s64 size, int *usec)
{
	open_file_t *file = (open_file_t *)item;
	const s64 got     = file_loader_read(((blob_t *)fs)->loader, file->position, data, (size_t)size);

	(void)usec;
	file->position += got;
	return got;
}

static s64 seek_file(file_system_t *fs, void *item, s32 position, FileMove whence)
{
	open_file_t *file = (open_file_t *)item;

	if (whence == FILEMOVE_BEGIN)
		file->position = 0;
	else if (whence == FILEMOVE_END)
		file->position = ((blob_t *)fs)->loader->size;
	file->position += position;
	return file->position;
}

static u32 dev_type(file_system_t *fs, void *file)
{
	(void)fs;
	(void)file;
	return PSP_DEV_FILE;
}

static bool path_info(file_system_t *fs, char *path, PSPFileInfo *info)
{
	(void)path;
	info->size   = ((blob_t *)fs)->loader->size;
	info->access = 0666;
	return true;
}

static bool list_dir(file_system_t *fs, char *path, psp_dir_list_t *list)
{
	PSPFileInfo *info = psp_dir_list_add(list, ((blob_t *)fs)->name);
	return info && path_info(fs, path, info);
}

/* Not used in real emulation. */
static void do_state(file_system_t *fs, PointerWrap *p)
{
	(void)fs;
	(void)p;
}

static void destroy(file_system_t *fs)
{
	(void)fs;
}

static const file_system_ops_t blob_ops = {
	destroy, do_state,
	open_path, close_file, read_file, NULL, seek_file, dev_type, NULL,
	path_info, list_dir,
	NULL, NULL, NULL, NULL, NULL, NULL,
	NULL
};

file_system_t *blob_file_system(file_loader_t *loader, const char *name)
{
	blob_t *blob = (blob_t *)calloc(1, sizeof(*blob));

	if (!blob)
		return NULL;
	NOTICE_LOG(LOG_FileSystem, "%s", loader->path);
	blob->loader             = loader;
	blob->name               = name;
	blob->fs.ops             = &blob_ops;
	blob->fs.flags           = FS_FLAG_FLASH;
	blob->fs.files.item_size = sizeof(open_file_t);
	return &blob->fs;
}
