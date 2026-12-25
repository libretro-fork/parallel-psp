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

#include <retro_posix_source.h>
/* Big files, where a file's size has 32 bits otherwise. */
#ifndef _FILE_OFFSET_BITS
#define _FILE_OFFSET_BITS 64
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/stat.h>

#ifdef _WIN32
#include <windows.h>
#include <encodings/utf.h>
#ifdef __WINRT__
#include <fileapifromapp.h>
#define GetFileAttributesExW GetFileAttributesExFromAppW
#define SetFileAttributesW   SetFileAttributesFromAppW
#define FindFirstFileExW     FindFirstFileExFromAppW
#endif
#else
#include <dirent.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <sys/vfs.h>
#define statvfs  statfs
#define f_frsize f_bsize
#else
#include <sys/statvfs.h>
#endif
#endif

#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>
#include <string/stdstring.h>

#include "Common/LogC.h"
#include "Common/File/HostFile.h"

#ifdef _WIN32

static s64 unix_time(FILETIME ft, int *us)
{
	const s64 ticks = (s64)(((u64)ft.dwHighDateTime << 32) | ft.dwLowDateTime);
	*us = (int)(ticks % 10000000 / 10);
	return ticks / 10000000 - ((s64)11644473 * 1000 + 600);
}

/* The structures of the two ways to ask have the same members, in the same order. */
static void fill_info(host_file_info_t *info, const WIN32_FILE_ATTRIBUTE_DATA *attrs)
{
	info->atime        = unix_time(attrs->ftLastAccessTime, &info->atime_us);
	info->mtime        = unix_time(attrs->ftLastWriteTime, &info->mtime_us);
	info->ctime        = unix_time(attrs->ftCreationTime, &info->ctime_us);
	info->size         = ((u64)attrs->nFileSizeHigh << 32) | attrs->nFileSizeLow;
	info->is_directory = (attrs->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
	info->is_writable  = (attrs->dwFileAttributes & FILE_ATTRIBUTE_READONLY) == 0;
}

bool host_file_info(const char *path, host_file_info_t *info)
{
	WIN32_FILE_ATTRIBUTE_DATA attrs;
	wchar_t *wide = utf8_to_utf16_string_alloc(path);
	const bool found = wide && GetFileAttributesExW(wide, GetFileExInfoStandard, &attrs);

	free(wide);
	if (found)
		fill_info(info, &attrs);
	return found;
}

void host_local_time(s64 unix_time, struct tm *out)
{
	const time_t t = (time_t)unix_time;
#if defined(_MSC_VER) && _MSC_VER < 1400
	const struct tm *local = localtime(&t);
	if (local)
		*out = *local;
#else
	localtime_s(out, &t);
#endif
}

typedef struct {
	HANDLE find;
	WIN32_FIND_DATAW data;
	bool have_data;
} search_t;

static bool open_dir(host_dir_t *dir)
{
	search_t *search = (search_t *)malloc(sizeof(*search));
	wchar_t *wide;

	if (!search || dir->len + 3 > dir->size)
	{
		free(search);
		return false;
	}
	memcpy(dir->path + dir->len, "/*", 3);
	wide = utf8_to_utf16_string_alloc(dir->path);
	dir->path[dir->len] = 0;
	search->find = wide ? FindFirstFileExW(wide, FindExInfoStandard, &search->data, FindExSearchNameMatch, NULL, 0) : INVALID_HANDLE_VALUE;
	search->have_data = true;
	free(wide);
	if (search->find == INVALID_HANDLE_VALUE)
	{
		free(search);
		return false;
	}
	dir->handle = search;
	return true;
}

bool host_dir_next(host_dir_t *dir, host_file_info_t *info)
{
	search_t *search = (search_t *)dir->handle;

	for (;;)
	{
		WIN32_FILE_ATTRIBUTE_DATA attrs;
		size_t len;

		if (!search->have_data && !FindNextFileW(search->find, &search->data))
			return false;
		search->have_data = false;
		len = dir->size - dir->len - 1;
		if (!utf16_to_char_string((const uint16_t *)search->data.cFileName, dir->path + dir->len + 1, len))
			continue;
		dir->path[dir->len] = '/';
		attrs.dwFileAttributes = search->data.dwFileAttributes;
		attrs.ftCreationTime   = search->data.ftCreationTime;
		attrs.ftLastAccessTime = search->data.ftLastAccessTime;
		attrs.ftLastWriteTime  = search->data.ftLastWriteTime;
		attrs.nFileSizeHigh    = search->data.nFileSizeHigh;
		attrs.nFileSizeLow     = search->data.nFileSizeLow;
		fill_info(info, &attrs);
		return true;
	}
}

static void close_dir(host_dir_t *dir)
{
	search_t *search = (search_t *)dir->handle;

	FindClose(search->find);
	free(search);
}

bool host_set_writable(const char *path, bool writable)
{
	WIN32_FILE_ATTRIBUTE_DATA attrs;
	wchar_t *wide = utf8_to_utf16_string_alloc(path);
	bool done = false;

	if (wide && GetFileAttributesExW(wide, GetFileExInfoStandard, &attrs))
	{
		const DWORD wanted = writable ? (attrs.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY) : (attrs.dwFileAttributes | FILE_ATTRIBUTE_READONLY);
		done = wanted == attrs.dwFileAttributes || SetFileAttributesW(wide, wanted);
	}
	free(wide);
	return done;
}

bool host_free_space(const char *path, s64 *space)
{
	ULARGE_INTEGER available;
	wchar_t *wide = utf8_to_utf16_string_alloc(path);
	const bool known = wide && GetDiskFreeSpaceExW(wide, &available, NULL, NULL);

	free(wide);
	if (known)
		*space = (s64)available.QuadPart;
	return known;
}

bool host_fix_case(const char *base, char *path, host_case_t needed)
{
	/* The host doesn't mind. */
	(void)base;
	(void)path;
	(void)needed;
	return true;
}

#else

bool host_file_info(const char *path, host_file_info_t *info)
{
	struct stat st;

	if (stat(path, &st) != 0)
		return false;
	info->size         = (u64)st.st_size;
	info->atime        = st.st_atime;
	info->mtime        = st.st_mtime;
	info->ctime        = st.st_ctime;
	info->atime_us     = 0;
	info->mtime_us     = 0;
	info->ctime_us     = 0;
	info->is_directory = S_ISDIR(st.st_mode);
	info->is_writable  = (st.st_mode & 0200) != 0;
	return true;
}

void host_local_time(s64 unix_time, struct tm *out)
{
	const time_t t = (time_t)unix_time;
	localtime_r(&t, out);
}

static bool open_dir(host_dir_t *dir)
{
	dir->handle = opendir(dir->path);
	return dir->handle != NULL;
}

bool host_dir_next(host_dir_t *dir, host_file_info_t *info)
{
	const struct dirent *entry;

	while ((entry = readdir((DIR *)dir->handle)) != NULL)
	{
		dir->path[dir->len] = '/';
		if (strlcpy(dir->path + dir->len + 1, entry->d_name, dir->size - dir->len - 1) < dir->size - dir->len - 1 && host_file_info(dir->path, info))
			return true;
	}
	return false;
}

static void close_dir(host_dir_t *dir)
{
	closedir((DIR *)dir->handle);
}

bool host_set_writable(const char *path, bool writable)
{
	struct stat st;
	mode_t mode;

	if (stat(path, &st) != 0)
		return false;
	/* Who can read it can write to it, which is as near as this comes to FAT's attribute. */
	mode = st.st_mode & ~(mode_t)0222;
	if (writable)
		mode |= (st.st_mode & 0444) >> 1;
	return chmod(path, mode) == 0;
}

bool host_free_space(const char *path, s64 *space)
{
	struct statvfs st;

	if (statvfs(path, &st) != 0)
		return false;
	*space = (s64)((u64)st.f_bavail * (u64)st.f_frsize);
#ifndef __ANDROID__
	if (st.f_flag & ST_RDONLY)
		*space = 0;
#endif
	return true;
}

/* Gives the last part of path the case of what is in its directory. */
static bool fix_last_part(char *path, size_t name_at)
{
	const struct dirent *entry;
	bool found = false;
	DIR *dir;

	if (path_is_valid(path))
		return true;
	path[name_at - 1] = 0;
	dir = opendir(path);
	path[name_at - 1] = '/';
	if (!dir)
		return false;
	while (!found && (entry = readdir(dir)) != NULL)
	{
		if (string_is_equal_case_insensitive(entry->d_name, path + name_at))
		{
			memcpy(path + name_at, entry->d_name, strlen(path + name_at));
			found = true;
		}
	}
	closedir(dir);
	return found;
}

bool host_fix_case(const char *base, char *path, host_case_t needed)
{
	char full[HOST_PATH_SIZE];
	size_t len = strlcpy(full, base, sizeof(full));

	if (len >= sizeof(full))
		return false;
	while (*path)
	{
		size_t part;
		if (*path == '/')
		{
			path++;
			continue;
		}
		part = strcspn(path, "/");
		if (len + part + 2 > sizeof(full))
			return false;
		full[len++] = '/';
		memcpy(full + len, path, part);
		full[len + part] = 0;
		if (!fix_last_part(full, len))
			return needed == HOST_CASE_ANY || (needed == HOST_CASE_PARENT && !path[part + strspn(path + part, "/")]);
		memcpy(path, full + len, part);
		len  += part;
		path += part;
	}
	return true;
}

#endif

bool host_dir_open(host_dir_t *dir, char *path, size_t size)
{
	dir->path = path;
	dir->len  = strlen(path);
	dir->size = size;
	if (!open_dir(dir))
		return false;
	/* The root has a slash already. */
	dir->is_root = dir->len && path[dir->len - 1] == '/';
	if (dir->is_root)
		dir->len--;
	dir->name = path + dir->len + 1;
	return true;
}

void host_dir_close(host_dir_t *dir)
{
	close_dir(dir);
	if (dir->is_root)
		dir->path[dir->len++] = '/';
	dir->path[dir->len] = 0;
}

bool host_name_is_dots(const char *name)
{
	return name[0] == '.' && (!name[1] || (name[1] == '.' && !name[2]));
}

s64 host_dir_size(char *path, size_t size)
{
	host_dir_t dir;
	host_file_info_t info;
	s64 total = 0;

	if (!host_dir_open(&dir, path, size))
		return -1;
	while (host_dir_next(&dir, &info))
	{
		if (!info.is_directory)
			total += info.size;
		else if (!host_name_is_dots(dir.name))
		{
			const s64 inner = host_dir_size(path, size);
			if (inner > 0)
				total += inner;
		}
	}
	host_dir_close(&dir);
	return total;
}

bool host_delete_file(const char *path)
{
	if (!path_is_valid(path))
	{
		WARN_LOG(LOG_IO, "Delete: '%s' already does not exist", path);
		return true;
	}
	if (path_is_directory(path))
	{
		WARN_LOG(LOG_IO, "Delete failed: '%s' is a directory", path);
		return false;
	}
	if (filestream_delete(path) != 0)
	{
		WARN_LOG(LOG_IO, "Delete: DeleteFile failed on %s", path);
		return false;
	}
	INFO_LOG(LOG_IO, "Delete: file %s was deleted.", path);
	return true;
}

bool host_delete_dir(char *path, size_t size)
{
	host_dir_t dir;
	host_file_info_t info;
	int deleted = 1;

	/* Again until there is nothing, as some hosts skip entries while others are deleted. */
	while (deleted && host_dir_open(&dir, path, size))
	{
		deleted = 0;
		while (host_dir_next(&dir, &info))
		{
			if (info.is_directory ? !host_name_is_dots(dir.name) && host_delete_dir(path, size) : host_delete_file(path))
				deleted++;
		}
		host_dir_close(&dir);
	}
	INFO_LOG(LOG_IO, "DeleteDir: directory %s", path);
	if (!path_is_directory(path))
	{
		ERROR_LOG(LOG_IO, "DeleteDir: Not a directory %s", path);
		return false;
	}
	if (filestream_delete(path) != 0)
	{
		ERROR_LOG(LOG_IO, "DeleteDir (libretro vfs): %s", path);
		return false;
	}
	return true;
}

bool host_rename(const char *from, const char *to)
{
	INFO_LOG(LOG_IO, "Rename: %s --> %s", from, to);
	if (filestream_rename(from, to) == 0)
		return true;
	ERROR_LOG(LOG_IO, "Rename: failed %s --> %s", from, to);
	return false;
}

bool host_make_dir(const char *path)
{
	if (path_is_valid(path) || path_mkdir(path))
		return true;
	ERROR_LOG(LOG_IO, "CreateDir: mkdir failed on %s", path);
	return false;
}
