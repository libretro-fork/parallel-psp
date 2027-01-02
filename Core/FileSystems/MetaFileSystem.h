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

/* The devices of the PSP, "ms0:" or "disc0:", and the files on them. Everything that touches
 * these runs on the emulation thread: sceIo, the utility dialogs, save states, boot. */

#pragma once

#include "Core/FileSystems/FileSystem.h"

/* The devices share fs, which goes with the last of them. Another one of that name goes. The
 * order of the first mounts is what a save state has, see pspfs_do_state(). */
void pspfs_mount(const char *device, file_system_t *fs);
/* Where any file is the whole disc. */
void pspfs_mount_whole(const char *device, file_system_t *fs);
void pspfs_shutdown(void);  /* unmounts them */
void pspfs_do_state(PointerWrap *p);

/* For the file systems. */
u32 pspfs_new_handle(void);

/* The directory of a thread that hasn't set one. */
void pspfs_set_starting_directory(const char *path);
int pspfs_change_dir(const char *path);
void pspfs_thread_ended(int thread);

/* FS_FLAG_*, 0 without a mounted device in path. */
u32 pspfs_flags(const char *path);
bool pspfs_has_device(const char *path);
bool pspfs_is_host(const char *path);  /* it is on host0: */

/* A handle, or an error below 0. */
int pspfs_open(const char *path, int access);
void pspfs_close(u32 handle);
/* usec is how long it takes on a PSP, is left alone if that isn't known, and can be NULL. */
s64 pspfs_read(u32 handle, void *data, s64 size, int *usec);
/* The same, but the data is there after disc_read_wait(*read). */
s64 pspfs_start_read(u32 handle, void *data, s64 size, int *usec, u32 *read);
s64 pspfs_write(u32 handle, const void *data, s64 size);
s64 pspfs_seek(u32 handle, s32 position, FileMove whence);
#define pspfs_tell(handle) pspfs_seek((handle), 0, FILEMOVE_CURRENT)
u32 pspfs_dev_type(u32 handle);  /* PSP_DEV_*, 0 if it isn't open */
int pspfs_ioctl(u32 handle, u32 cmd, u32 out, u32 out_len);

/* False if there is no such file: info is zeroes then. */
bool pspfs_info(const char *path, PSPFileInfo *info);
bool pspfs_exists(const char *path);
/* False if there is no such directory. list is to be freed either way. */
bool pspfs_list(const char *path, psp_dir_list_t *list);

bool pspfs_make_dir(const char *path);
bool pspfs_remove_dir(const char *path);
int pspfs_rename(const char *from, const char *to);
bool pspfs_remove(const char *path);
bool pspfs_set_writable(const char *path, bool writable);
u64 pspfs_free_space(const char *path);

/* A whole file, to be freed, with a NUL after it. NULL if that fails. */
u8 *pspfs_read_file(const char *path, size_t *size, bool quiet);
/* False if not all of it was written. */
bool pspfs_write_file(const char *path, const void *data, size_t size);
