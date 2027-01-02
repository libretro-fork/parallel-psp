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

/* What a device of the PSP is behind its name: a directory of the host, a disc. Only the
 * emulation thread uses them. The devices themselves are in MetaFileSystem.h. */

#pragma once

#include <stddef.h>
#include <time.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"

/* Room for a path on a device, with its NUL. What is longer isn't there. */
#define PSP_PATH_SIZE 1024

#define FILEACCESS_NONE         0
#define FILEACCESS_READ         1
#define FILEACCESS_WRITE        2
#define FILEACCESS_APPEND       4
#define FILEACCESS_CREATE       8
#define FILEACCESS_TRUNCATE     16
#define FILEACCESS_EXCL         32
#define FILEACCESS_PSP_FLAGS    63   /* all of the above */
#define FILEACCESS_PPSSPP_QUIET 128  /* a file that isn't there isn't logged */

typedef enum FileMove {
	FILEMOVE_BEGIN   = 0,
	FILEMOVE_CURRENT = 1,
	FILEMOVE_END     = 2
} FileMove;

typedef enum FileType {
	FILETYPE_NORMAL    = 1,
	FILETYPE_DIRECTORY = 2
} FileType;

/* What an open file is on, as sceIoGetDevType() has it, and one of our own. */
#define PSP_DEV_BLOCK    0x04
#define PSP_DEV_FILE     0x10
#define PSP_DEV_EMU_MASK 0xFF
#define PSP_DEV_EMU_LBN  0x10000

#define FS_FLAG_SIMULATE_FAT32 1
#define FS_FLAG_UMD            2
#define FS_FLAG_CARD           4
#define FS_FLAG_FLASH          8
#define FS_FLAG_STRIP_PSP      16
#define FS_FLAG_CASE_SENSITIVE 32

typedef struct PSPFileInfo {
	const char *name;  /* in a listing only, and in its memory */
	s64 size;
	u32 access;  /* unix 777 */
	FileType type;
	struct tm atime, ctime, mtime;
	int atimeUs, ctimeUs, mtimeUs;
	u32 startSector;
	u32 numSectors;
	u32 sectorSize;
	bool exists;
	bool isOnSectorSystem;
} PSPFileInfo;

/* The name is on its own: to name, of size bytes, when it is read. */
void psp_file_info_do_state(PointerWrap *p, PSPFileInfo *info, char *name, size_t size);

/* What is in a directory. Starts as zeroes. */
typedef struct psp_dir_list {
	PSPFileInfo *entries;
	int count;
	int capacity;
	char *names;
	size_t names_used;
	size_t names_size;
} psp_dir_list_t;

/* A file that exists and nothing else is known of. NULL without memory for it. Good until the
 * next one. */
PSPFileInfo *psp_dir_list_add(psp_dir_list_t *list, const char *name);
/* Directories first, then by name in any case. */
void psp_dir_list_sort(psp_dir_list_t *list);
void psp_dir_list_do_state(PointerWrap *p, psp_dir_list_t *list);
void psp_dir_list_free(psp_dir_list_t *list);

/* The FAT 8.3 names of what is in a directory, count of them. Games read these out of d_private
 * in sceIoDread and may then open files by them. False without memory. */
typedef struct {
	char text[13];
} fat_short_name_t;
bool fat_short_names(const PSPFileInfo *entries, int count, fat_short_name_t *out);

/* The files a file system has open: structures of one size that start with the u32 handle, by
 * handle. A pointer to one is good until the next is added or removed. */
typedef struct open_files {
	u8 *items;
	int count;
	int capacity;
	size_t item_size;
} open_files_t;

#define open_files_at(files, i) ((void *)((files)->items + (size_t)(i) * (files)->item_size))
void *open_files_find(const open_files_t *files, u32 handle);
/* A copy of item. False without memory. */
bool open_files_add(open_files_t *files, const void *item);
void open_files_remove(open_files_t *files, void *item);
void open_files_free(open_files_t *files);

typedef struct file_system file_system_t;

/* A path is what comes after the device's name, "/PSP/GAME", and may be written to: it has room
 * for PSP_PATH_SIZE. What is NULL can't be done on such a file system. */
typedef struct file_system_ops {
	/* Closes its files, frees all but the open_files. */
	void (*destroy)(file_system_t *fs);
	void (*do_state)(file_system_t *fs, PointerWrap *p);
	/* The new handle or an error. device is the name it was mounted by. */
	int (*open)(file_system_t *fs, char *path, int access, const char *device);
	void (*close)(file_system_t *fs, void *file);
	/* How many bytes it was. usec is how long it takes on a PSP and is left alone if that
	 * isn't known. A file that is a whole disc has sectors for bytes. */
	s64 (*read)(file_system_t *fs, void *file, u8 *data, s64 size, int *usec);
	s64 (*write)(file_system_t *fs, void *file, const u8 *data, s64 size);
	s64 (*seek)(file_system_t *fs, void *file, s32 position, FileMove whence);
	u32 (*dev_type)(file_system_t *fs, void *file);
	int (*ioctl)(file_system_t *fs, void *file, u32 cmd, u32 out, u32 out_len);
	/* These two get zeroes and FILETYPE_NORMAL. False if it isn't there. */
	bool (*info)(file_system_t *fs, char *path, PSPFileInfo *info);
	bool (*list)(file_system_t *fs, char *path, psp_dir_list_t *list);
	bool (*make_dir)(file_system_t *fs, char *path);
	bool (*remove_dir)(file_system_t *fs, char *path);
	int (*rename)(file_system_t *fs, char *from, const char *to);
	bool (*remove)(file_system_t *fs, char *path);
	bool (*set_writable)(file_system_t *fs, char *path, bool writable);
	u64 (*free_space)(file_system_t *fs, char *path);
	/* read(), but the data is only there after disc_read_wait(), unless it sets it to 0. */
	s64 (*start_read)(file_system_t *fs, void *file, u8 *data, s64 size, int *usec, u32 *read);
} file_system_ops_t;

/* What every one of them starts with. */
struct file_system {
	const file_system_ops_t *ops;
	u32 flags;
	int mounts;  /* how many devices it is */
	open_files_t files;
};
