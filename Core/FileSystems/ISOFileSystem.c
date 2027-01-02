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

#include <retro_endianness.h>

#include "Common/LogC.h"
#include "Common/File/HostFile.h"
#include "Core/FileSystems/DiscReads.h"
#include "Core/FileSystems/ISOFileSystem.h"
#include "Core/FileSystems/IsoImage.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/MemMapC.h"

typedef struct {
	u32 handle;
	u32 position;             /* TODO: Make 64-bit? */
	const iso_entry_t *entry; /* NULL for raw sectors */
	bool raw_sectors;         /* "/sce_lbn" mode */
	bool block_mode;          /* "umd:" mode: all sizes and offsets are in 2048 byte chunks */
	u32 first_sector;
	u32 size;
} open_file_t;

typedef struct {
	file_system_t fs;
	block_device_t *device;
	iso_image_t *iso;  /* NULL for a disc in another format */
} iso_t;

#define DEVICE(fs) (((iso_t *)(fs))->device)
#define ISO(fs)    (((iso_t *)(fs))->iso)

static bool is_lbn(const char *path)
{
	return !strncmp(path, "/sce_lbn", 8);
}

static int open_path(file_system_t *fs, char *path, int access, const char *device)
{
	open_file_t file;

	if (!ISO(fs))
		return SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
	if (access & FILEACCESS_WRITE)
	{
		ERROR_LOG(LOG_FileSystem, "Can't open file '%s' with write access on an ISO partition", path);
		return SCE_KERNEL_ERROR_ERRNO_INVALID_FLAG;
	}

	memset(&file, 0, sizeof(file));
	if (is_lbn(path))
	{
		const u32 blocks = DEVICE(fs)->num_blocks;

		file.first_sector = 0xFFFFFFFF;
		file.size         = 0xFFFFFFFF;
		iso_parse_lbn(path, &file.first_sector, &file.size);
		if (file.first_sector > blocks)
		{
			WARN_LOG(LOG_FileSystem, "Unable to open raw sector, out of range: '%s', sector %08x, max %08x", path, file.first_sector, blocks);
			return SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
		}
		if (file.first_sector == blocks)
			ERROR_LOG(LOG_FileSystem, "Should not be able to open the block after the last on disc! %08x", file.first_sector);
		DEBUG_LOG(LOG_FileSystem, "Got a raw sector open: '%s', sector %08x, size %08x", path, file.first_sector, file.size);
		file.raw_sectors = true;
		/* when open as "umd1:/sce_lbn0x0_size0x6B49D200", that mean open umd1 as a block device.
		 * the param in sceIoLseek and sceIoRead is lba mode. we must mark it. */
		file.block_mode = !strcmp(device, "umd0:") || !strcmp(device, "umd1:");
	}
	else
	{
		file.entry = iso_image_find_str(ISO(fs), path);
		if (!file.entry)
			return SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
		file.block_mode = file.entry == &ISO(fs)->whole;
	}
	file.handle = pspfs_new_handle();
	return open_files_add(&fs->files, &file) ? (int)file.handle : (int)SCE_KERNEL_ERROR_ERRNO_NO_MEMORY;
}

static void close_file(file_system_t *fs, void *file)
{
	(void)fs;
	(void)file;
}

/* A drive that has far to go takes its time. This is an estimate, sometimes it takes 1+ seconds,
 * but it definitely takes time. */
static void account_seek(iso_image_t *iso, u32 sector, u32 next, int *usec)
{
	if (abs((int)(iso->last_read_block - sector)) > 100)
		*usec = 100000;
	iso->last_read_block = next;
}

/* The result is known before the data is there. */
static s64 start_read(file_system_t *fs, void *item, u8 *data, s64 size, int *usec, u32 *read)
{
	open_file_t *file = (open_file_t *)item;
	const u32 at      = file->position;
	s64 end;
	u64 on_disc;
	u32 sector;

	/* Whole sectors! Shortcut to this simple code. */
	if (file->block_mode)
	{
		*read = disc_read_start_blocks(DEVICE(fs), at, (u32)size, data);
		file->position += (u32)size;
		account_seek(ISO(fs), at, file->position, usec);
		return (int)size;
	}

	on_disc = (u64)(file->raw_sectors ? file->first_sector : file->entry->first_sector) * BLOCK_DEVICE_SECTOR + at;
	end     = file->raw_sectors ? (s64)file->size : file->entry->size;
	if (at > end)
	{
		WARN_LOG(LOG_FileSystem, "Read starting outside of file, at %lld / %lld", (long long)at, (long long)end);
		return 0;
	}
	/* Reading beyond the file is really quite normal behavior, if the result is handled correctly. */
	if (size > end - at)
	{
		DEBUG_LOG(LOG_FileSystem, "Reading beyond end of file from seekPos %d, clamping size %lld to %lld", at, (long long)size, (long long)(end - at));
		size = end - at;
	}
	*read = disc_read_start(DEVICE(fs), on_disc, (size_t)size, data);
	/* The sector after the last one touched, for the seek-time estimate. */
	sector = (u32)((on_disc + size + (size > 0 ? BLOCK_DEVICE_SECTOR - 1 : 0)) / BLOCK_DEVICE_SECTOR);
	account_seek(ISO(fs), sector, sector, usec);
	file->position += (u32)size;
	return size;
}

static s64 read_file(file_system_t *fs, void *item, u8 *data, s64 size, int *usec)
{
	u32 read         = 0;
	const s64 result = start_read(fs, item, data, size, usec, &read);

	disc_read_wait(read);
	return result;
}

static s64 seek_file(file_system_t *fs, void *item, s32 position, FileMove whence)
{
	open_file_t *file = (open_file_t *)item;

	(void)fs;
	if (whence == FILEMOVE_CURRENT)
		position += file->position;
	else if (whence == FILEMOVE_END)
		position += file->raw_sectors ? file->size : (u32)file->entry->size;
	file->position = position;
	return file->position;
}

static u32 dev_type(file_system_t *fs, void *item)
{
	const open_file_t *file = (const open_file_t *)item;

	(void)fs;
	return (file->block_mode ? PSP_DEV_BLOCK : PSP_DEV_FILE) | (file->raw_sectors ? PSP_DEV_EMU_LBN : 0);
}

static int read_volume_descriptor(file_system_t *fs, u32 out, u32 out_len)
{
	if (!IsValidRange(out, BLOCK_DEVICE_SECTOR) || out_len < BLOCK_DEVICE_SECTOR)
	{
		WARN_LOG(LOG_FileSystem, "sceIoIoctl: Invalid out pointer %08x while reading ISO9660 volume descriptor", out);
		return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
	}
	INFO_LOG(LOG_sceIo, "sceIoIoctl: reading ISO9660 volume descriptor read");
	PrepareVideoMemoryAccess(out, BLOCK_DEVICE_SECTOR);
	block_device_read_blocks(DEVICE(fs), 16, 1, GetPointerWriteUnchecked(out));
	return 0;
}

static int read_path_table(file_system_t *fs, u32 out, u32 out_len)
{
	u8 desc[BLOCK_DEVICE_SECTOR];
	u32 length, valid;
	u16 first_sector;
	u8 *data;

	if (!block_device_read_blocks(DEVICE(fs), 16, 1, desc))
	{
		block_device_report_error(DEVICE(fs));
		ERROR_LOG(LOG_FileSystem, "Failed to read volume descriptor for the path table");
		return SCE_KERNEL_ERROR_ERRNO_IO_ERROR;
	}
	memcpy(&length, desc + 132, sizeof(length));
	memcpy(&first_sector, desc + 140, sizeof(first_sector));
	length       = retro_le_to_cpu32(length);
	first_sector = retro_le_to_cpu16(first_sector);
	if (out_len < length)
		return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
	valid = ClampValidSizeAt(out, length);
	data  = GetPointerWriteRangeOrException(out, valid);
	if (data)
		block_device_read_bytes(DEVICE(fs), (u64)first_sector * BLOCK_DEVICE_SECTOR, valid, data);
	return 0;
}

static int ioctl_file(file_system_t *fs, void *file, u32 cmd, u32 out, u32 out_len)
{
	/* From an open ISO9660 file. */
	if (cmd != 0x01020001 && cmd != 0x01020002)
		return SCE_KERNEL_ERROR_ERRNO_FUNCTION_NOT_SUPPORTED;
	if (((const open_file_t *)file)->block_mode)
	{
		ERROR_LOG(LOG_FileSystem, "Unsupported read %s command on a umd block device", cmd == 0x01020001 ? "volume descriptor" : "path table");
		return SCE_KERNEL_ERROR_ERRNO_FUNCTION_NOT_SUPPORTED;
	}
	return cmd == 0x01020001 ? read_volume_descriptor(fs, out, out_len) : read_path_table(fs, out, out_len);
}

static void fill_info(PSPFileInfo *info, const iso_entry_t *entry)
{
	/* Strangely, it seems to be executable even for files. */
	info->access           = 0555;
	info->size             = entry->size;
	info->type             = entry->is_directory ? FILETYPE_DIRECTORY : FILETYPE_NORMAL;
	info->isOnSectorSystem = true;
	/* The root has always been reported at 0. */
	info->startSector      = entry->parent ? entry->first_sector : 0;
	if (entry->record_time)
	{
		host_local_time(entry->record_time, &info->mtime);
		info->atime = info->mtime;
		info->ctime = info->mtime;
	}
}

static bool path_info(file_system_t *fs, char *path, PSPFileInfo *info)
{
	const iso_entry_t *entry;

	if (is_lbn(path))
	{
		u32 first = 0xFFFFFFFF, size = 0xFFFFFFFF;
		iso_parse_lbn(path, &first, &size);
		info->size             = size;
		info->access           = 0444;
		info->startSector      = first;
		info->isOnSectorSystem = true;
		info->numSectors       = (size + BLOCK_DEVICE_SECTOR - 1) / BLOCK_DEVICE_SECTOR;
		return true;
	}
	entry = ISO(fs) ? iso_image_find_str(ISO(fs), path) : NULL;
	if (entry)
		fill_info(info, entry);
	return entry != NULL;
}

static bool list_dir(file_system_t *fs, char *path, psp_dir_list_t *list)
{
	const iso_entry_t *entry = ISO(fs) ? iso_image_find_str(ISO(fs), path) : NULL;

	if (!entry)
	{
		ERROR_LOG(LOG_FileSystem, "File '%s' not found", path);
		return false;
	}
	if (entry == &ISO(fs)->whole)
		entry = iso_image_find_str(ISO(fs), "/");
	for (entry = entry->children; entry; entry = entry->next)
	{
		PSPFileInfo *info;
		/* do not include the relative entries in the list */
		if (host_name_is_dots(entry->name))
			continue;
		info = psp_dir_list_add(list, entry->name);
		if (!info)
			break;
		fill_info(info, entry);
		info->sectorSize = BLOCK_DEVICE_SECTOR;
		info->numSectors = (u32)((entry->size + BLOCK_DEVICE_SECTOR - 1) / BLOCK_DEVICE_SECTOR);
	}
	return true;
}

static void do_state(file_system_t *fs, PointerWrap *p)
{
	u32 last_read     = ISO(fs) ? ISO(fs)->last_read_block : 0;
	const int version = state_section(p, "ISOFileSystem", 1, 2);
	const bool load   = state_loading(p);
	int count, i;

	if (!version)
		return;
	count = state_count(p, fs->files.count, 19);
	if (load)
		fs->files.count = 0;
	for (i = 0; i < count && !state_failed(p); i++)
	{
		open_file_t file;
		bool has_entry;

		memset(&file, 0, sizeof(file));
		if (!load)
			memcpy(&file, open_files_at(&fs->files, i), sizeof(file));
		has_entry = file.entry != NULL;
		STATE_DO(p, file.handle);
		STATE_DO(p, file.position);
		STATE_DO(p, file.raw_sectors);
		STATE_DO(p, file.block_mode);
		STATE_DO(p, file.first_sector);
		STATE_DO(p, file.size);
		STATE_DO(p, has_entry);
		if (has_entry)
		{
			char path[PSP_PATH_SIZE];
			path[0] = 0;
			if (!load && iso_entry_path(file.entry, path, sizeof(path)) >= sizeof(path))
				path[0] = 0;
			state_string(p, path, sizeof(path));
			if (load)
				file.entry = ISO(fs) ? iso_image_find_str(ISO(fs), path) : NULL;
			/* Loaded against a different image. Like a file that's gone from a directory,
			 * drop the handle rather than keep one that points at nothing. */
			if (!file.entry)
			{
				ERROR_LOG(LOG_FileSystem, "Failed to reopen file while loading state: %s", path);
				continue;
			}
		}
		/* A file is one or the other. */
		if (load && ISO(fs) && (file.entry || file.raw_sectors))
			open_files_add(&fs->files, &file);
	}
	if (version >= 2)
		STATE_DO(p, last_read);
	else
		last_read = 0;
	if (ISO(fs))
		ISO(fs)->last_read_block = last_read;
	state_section_end(p, "ISOFileSystem");
}

static void destroy(file_system_t *fs)
{
	iso_image_close(ISO(fs));
	block_device_close(DEVICE(fs));
	disc_reads_close();
}

static const file_system_ops_t iso_ops = {
	destroy, do_state,
	open_path, close_file, read_file, NULL, seek_file, dev_type, ioctl_file,
	path_info, list_dir,
	NULL, NULL, NULL, NULL, NULL, NULL,
	start_read
};

file_system_t *iso_file_system(block_device_t *device)
{
	iso_t *iso        = (iso_t *)calloc(1, sizeof(*iso));
	const char *error = "";

	if (!iso)
	{
		block_device_close(device);
		return NULL;
	}
	iso->device = device;
	disc_reads_open();
	iso->iso    = iso_image_open(device, &error);
	if (!iso->iso)
		ERROR_LOG(LOG_FileSystem, "%s", error);
	iso->fs.ops             = &iso_ops;
	/* TODO: Here may be a good place to force things, in case users recompress games
	 * as PBP or CSO when they were originally the other type. */
	iso->fs.flags           = device->is_disc ? FS_FLAG_UMD : FS_FLAG_CARD;
	iso->fs.files.item_size = sizeof(open_file_t);
	return &iso->fs;
}
