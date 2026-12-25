/* Copyright (C) 2003 Dolphin Project.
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
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */

/* The host's files and directories. Paths are UTF-8, with '/' between their parts. */

#pragma once

#include <stddef.h>
#include <time.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

/* Room for a path, with its NUL. What is longer isn't there. */
#define HOST_PATH_SIZE 4096

#ifdef __cplusplus
extern "C" {
#endif

typedef struct host_file_info {
	u64 size;
	/* Unix time, and the microseconds on top of it where the host has them. */
	s64 atime, mtime, ctime;
	int atime_us, mtime_us, ctime_us;
	bool is_directory;
	bool is_writable;
} host_file_info_t;

/* False if there is no such file or directory. */
bool host_file_info(const char *path, host_file_info_t *info);
void host_local_time(s64 unix_time, struct tm *out);

/* What is in a directory, in the host's order and with "." and "..". path is the caller's, of
 * size bytes, and has the path of the entry in it until the next one or the close:
 *
 *	if (!host_dir_open(&dir, path, size))
 *		return;
 *	while (host_dir_next(&dir, &info))
 *		use(dir.name, path);
 *	host_dir_close(&dir);
 */
typedef struct host_dir {
	const char *name;  /* the last part of path */
	char *path;
	size_t len;
	size_t size;
	void *handle;
	bool is_root;
} host_dir_t;

bool host_dir_open(host_dir_t *dir, char *path, size_t size);
bool host_dir_next(host_dir_t *dir, host_file_info_t *info);
void host_dir_close(host_dir_t *dir);
bool host_name_is_dots(const char *name);  /* "." or ".." */

/* These two use path, of size bytes, as host_dir_open() does. */
s64 host_dir_size(char *path, size_t size);  /* of all the files under it, -1 if it isn't one */
bool host_delete_dir(char *path, size_t size);  /* with what is in it */

/* True if there is no such file afterwards. Not for directories. */
bool host_delete_file(const char *path);
bool host_rename(const char *from, const char *to);
/* With the directories it is in. True if it was there. */
bool host_make_dir(const char *path);
bool host_set_writable(const char *path, bool writable);
bool host_free_space(const char *path, s64 *space);

/* How much of a path has to be there. */
typedef enum {
	HOST_CASE_ALL,     /* all of it */
	HOST_CASE_PARENT,  /* all but the last part */
	HOST_CASE_ANY
} host_case_t;
/* Gives the parts of path, below base, the case they have on the host. */
bool host_fix_case(const char *base, char *path, host_case_t needed);

#ifdef __cplusplus
}
#endif
