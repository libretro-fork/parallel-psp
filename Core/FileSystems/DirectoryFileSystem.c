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

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#ifndef _MSC_VER
#include <strings.h>
#endif

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <retro_miscellaneous.h>
#include <streams/file_stream.h>

#include "Common/Data/Collections/Pool.h"
#include "Common/LogC.h"
#include "Common/File/HostFile.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/FileSystems/DirectoryFileSystem.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HW/MemoryStick.h"

typedef struct {
	u32 handle;
	int access;
	RFILE *stream;
	bool was_read; /* since the last seek: a write needs one in between */
	u32 seen;      /* what was written when it was read last */
	u32 moves;     /* what was removed or renamed when it was opened */
	s64 trunc_at;  /* the size the file is to have when it is closed, or -1 */
	char *path;    /* on the device, for save states */
} open_file_t;

typedef struct {
	file_system_t fs;
	u32 writes;    /* counts them */
	u32 moves;     /* and what was removed or renamed */
	char base[1];  /* goes on past the end */
} directory_t;

#define BASE(fs) (((directory_t *)(fs))->base)

/* The part of a path that is below base. */
static char *below_base(const file_system_t *fs, char *path)
{
	if (*path == '/')
		path++;
	if (fs->flags & FS_FLAG_STRIP_PSP)
	{
		if (!strcmp(path, "PSP"))
			path += 3;
		else if (!strncasecmp(path, "PSP/", 4))
			path += 4;
	}
	return path;
}

/* Where path is on the host. False if that is too long. */
static bool host_path(const file_system_t *fs, const char *path, char *out)
{
	size_t len = strlcpy(out, BASE(fs), HOST_PATH_SIZE);

	path = below_base(fs, (char *)path);
	if (*path && len < HOST_PATH_SIZE - 1)
	{
		if (!len || out[len - 1] != '/')
			out[len++] = '/';
		len += strlcpy(out + len, path, HOST_PATH_SIZE - len);
	}
	if (len >= HOST_PATH_SIZE)
		return false;
	if (len > 1 && out[len - 1] == '/')
		out[len - 1] = 0;
	return true;
}

/* Where path is once it has the case of what is on the host. False if there is none, and always
 * where the host doesn't mind the case. */
static bool fixed_host_path(const file_system_t *fs, char *path, host_case_t needed, char *out)
{
	return (fs->flags & FS_FLAG_CASE_SENSITIVE) && host_fix_case(BASE(fs), below_base(fs, path), needed) && host_path(fs, path, out);
}

/* Files */

static RFILE *open_stream(const char *path, int access)
{
	unsigned mode = RETRO_VFS_FILE_ACCESS_READ;
	bool existing = true;

	if (access & FILEACCESS_WRITE)
		mode = access & FILEACCESS_READ ? RETRO_VFS_FILE_ACCESS_READ_WRITE : RETRO_VFS_FILE_ACCESS_WRITE;
	else if ((access & FILEACCESS_READ) && (access & FILEACCESS_CREATE))
		mode = RETRO_VFS_FILE_ACCESS_READ_WRITE;
	if (access & FILEACCESS_CREATE)
	{
		existing = path_is_valid(path);
		if (existing && (access & FILEACCESS_EXCL))
			return NULL;
	}
	/* The host may let it be opened for reading. */
	else if (mode == RETRO_VFS_FILE_ACCESS_READ && path_is_directory(path))
		return NULL;
	if ((mode & RETRO_VFS_FILE_ACCESS_WRITE) && existing)
		mode |= RETRO_VFS_FILE_ACCESS_UPDATE_EXISTING;
	return filestream_open(path, mode, RETRO_VFS_FILE_ACCESS_HINT_NONE);
}

/* To file. False if that fails. */
static bool open_file(file_system_t *fs, char *path, int access, open_file_t *file)
{
	const bool changes = (access & (FILEACCESS_APPEND | FILEACCESS_CREATE | FILEACCESS_WRITE)) != 0;
	char host[HOST_PATH_SIZE];

	file->stream   = NULL;
	file->was_read = false;
	file->moves    = ((directory_t *)fs)->moves;
	file->access   = access;
	/* On the PSP, truncating doesn't lose data.  If you seek later, you'll recover it.
	 * This is abnormal, so we deviate from the PSP's behavior and truncate on write/close.
	 * This means it's incorrectly not truncated before the write. */
	file->trunc_at = access & FILEACCESS_TRUNCATE ? 0 : -1;

	/* When only reading, try to be lucky before looking for another case. */
	if (changes && (fs->flags & FS_FLAG_CASE_SENSITIVE))
	{
		DEBUG_LOG(LOG_FileSystem, "Checking case for path %s", path);
		if (!host_fix_case(BASE(fs), below_base(fs, path), HOST_CASE_PARENT))
			return false;
	}
	if (host_path(fs, path, host))
		file->stream = open_stream(host, access);
	if (!file->stream && !(access & FILEACCESS_CREATE) && (fs->flags & FS_FLAG_CASE_SENSITIVE))
	{
		if (!fixed_host_path(fs, path, HOST_CASE_PARENT, host))
			return false;
		DEBUG_LOG(LOG_FileSystem, "Case may have been incorrect, second try opening %s (%s)", host, path);
		file->stream = open_stream(host, access);
	}
	if (changes)
		MemoryStick_NotifyWrite();
	return file->stream != NULL;
}

static s64 seek_file(file_system_t *fs, void *item, s32 position, FileMove whence)
{
	open_file_t *file = (open_file_t *)item;
	s64 offset        = position;
	int from          = whence == FILEMOVE_BEGIN ? RETRO_VFS_SEEK_POSITION_START : whence == FILEMOVE_CURRENT ? RETRO_VFS_SEEK_POSITION_CURRENT : RETRO_VFS_SEEK_POSITION_END;

	(void)fs;
	/* If the file is "currently truncated" move to the end based on that position.
	 * The actual, underlying file hasn't been truncated (yet.) */
	if (file->trunc_at != -1 && whence == FILEMOVE_END)
	{
		from   = RETRO_VFS_SEEK_POSITION_START;
		offset = (s32)(file->trunc_at + position);
	}
	/* Where it is needs no seek, which would drop what the stream has read ahead. */
	if (offset || from != RETRO_VFS_SEEK_POSITION_CURRENT)
	{
		file->was_read = false;
		if (filestream_seek(file->stream, offset, from) != 0)
			return -1;
	}
	return filestream_tell(file->stream);
}

static s64 read_file(file_system_t *fs, void *item, u8 *data, s64 size, int *usec)
{
	open_file_t *file = (open_file_t *)item;
	const u32 writes  = ((directory_t *)fs)->writes;

	(void)usec;
	/* What the stream has read ahead may have been written to since. */
	if (file->seen != writes)
	{
		filestream_seek(file->stream, 0, RETRO_VFS_SEEK_POSITION_CURRENT);
		filestream_flush(file->stream);
	}
	file->seen = writes;
	if (file->trunc_at != -1)
	{
		/* If the file was marked to be truncated, pretend there's nothing.
		 * On a PSP. it actually is truncated, but the data wasn't erased. */
		const s64 left = file->trunc_at - filestream_tell(file->stream);
		if (size > left)
			size = left;
	}
	if (size <= 0)
		return 0;
	file->was_read = true;
	return filestream_read(file->stream, data, size);
}

static s64 write_file(file_system_t *fs, void *item, const u8 *data, s64 size)
{
	open_file_t *file = (open_file_t *)item;
	s64 written;

	((directory_t *)fs)->writes++;
	if (file->was_read)
		filestream_seek(file->stream, 0, RETRO_VFS_SEEK_POSITION_CURRENT);
	file->was_read = false;
	written = filestream_write(file->stream, data, size);
	/* For who else has it open, or asks for its size. */
	filestream_flush(file->stream);
	if (file->trunc_at != -1)
	{
		const s64 at = filestream_tell(file->stream);
		if (file->trunc_at < at)
			file->trunc_at = at;
	}
	MemoryStick_NotifyWrite();
	return written;
}

static void close_file(file_system_t *fs, void *item)
{
	open_file_t *file = (open_file_t *)item;

	(void)fs;
	if (file->stream)
	{
		if (file->trunc_at != -1 && filestream_truncate(file->stream, file->trunc_at) != 0)
			ERROR_LOG(LOG_FileSystem, "Failed to truncate file to %d bytes", (int)file->trunc_at);
		filestream_close(file->stream);
	}
	pool_free(file->path);
}

static u32 dev_type(file_system_t *fs, void *file)
{
	(void)fs;
	(void)file;
	return PSP_DEV_FILE;
}

/* Keeps an open file by its handle, with a copy of path. */
static bool keep_file(file_system_t *fs, open_file_t *file, const char *path)
{
	const size_t size = strlen(path) + 1;

	file->path = (char *)pool_alloc(size);
	if (file->path)
	{
		memcpy(file->path, path, size);
		if (open_files_add(&fs->files, file))
			return true;
	}
	close_file(fs, file);
	return false;
}

/* Names */

/* The PSP has no host permission bits to report. Its FAT driver makes a mode up from the entry
 * type and whether it can be written, so a file that happens to be 0644 on the host still looks
 * like 0664 to the game, and a 0755 directory looks like 0777. Passing the host's bits through
 * meant games saw different modes on Windows and Linux - see io/directory and io/file. */
static void fill_info(PSPFileInfo *out, const host_file_info_t *info)
{
	if (info->is_directory)
	{
		out->type   = FILETYPE_DIRECTORY;
		out->access = 0777;
	}
	else
	{
		out->size   = info->size;
		out->access = info->is_writable ? 0664 : 0444;
	}
	host_local_time(info->atime, &out->atime);
	host_local_time(info->ctime, &out->ctime);
	host_local_time(info->mtime, &out->mtime);
}

/* This simulates a bug in the PSP VFAT driver.
 *
 * Windows NT VFAT optimizes valid DOS filenames that are in lowercase.
 * The PSP VFAT driver doesn't support this optimization, and behaves like Windows 98.
 * Some homebrew depends on this bug in the PSP firmware.
 *
 * This essentially tries to simulate the "Windows 98 world view" on modern operating systems.
 * Essentially all lowercase files are seen as UPPERCASE.
 *
 * Note: PSP-created files would stay lowercase, but this uppercases them too.
 * Hopefully no PSP games read directories after they create files in them... */
static void simulate_vfat_bug(char *name)
{
	/* These are the characters allowed in DOS filenames, but for the letters. */
	static const char allowed[] = "0123456789!@#$%^&'(){}-_`~";
	const char *dot  = strchr(name, '.');
	const size_t len = strlen(name);
	bool lower[2]    = { false, false };
	bool upper[2]    = { false, false };
	char *c;

	/* The filename must be short enough to fit. */
	if (dot ? dot - name > 8 || len - (dot + 1 - name) > 3 : len > 8)
		return;
	for (c = name; *c; c++)
	{
		const int part = dot && c > dot;
		if (*c >= 'a' && *c <= 'z')
			lower[part] = true;
		else if (*c >= 'A' && *c <= 'Z')
			upper[part] = true;
		else if (c != dot && !strchr(allowed, *c))
			return;
	}
	/* There's a separate flag for each, but they both have to either be all upper or lowercase.
	 * NT would write UPPERCASE, and just set a flag to say "actually lowercase". That VFAT flag
	 * isn't read by the PSP firmware, so let's pretend to "not read it." */
	if ((!lower[0] && !lower[1]) || (lower[0] && upper[0]) || (lower[1] && upper[1]))
		return;
	VERBOSE_LOG(LOG_FileSystem, "Applying VFAT hack to filename: %s", name);
	for (c = name; *c; c++)
		*c = (char)toupper((unsigned char)*c);
}

static bool ends_with(const char *text, const char *end)
{
	const size_t len     = strlen(text);
	const size_t end_len = strlen(end);
	return len >= end_len && !strcasecmp(text + len - end_len, end);
}

/* Workaround for DJ Max Portable, see compat.ini: it scans folders on startup, which can take
 * time, and misinterprets the save data of other games. */
static bool is_hidden(const char *dir, const char *name, bool is_directory)
{
	static const char *const folders[] = { "GAME", "TEXTURES", "PPSSPP_STATE", "PLUGINS", "SYSTEM" };
	static const char *const images[]  = { ".cso", ".iso", ".chd" };
	size_t i;

	for (i = 0; i < ARRAY_SIZE(images); i++)
		if (ends_with(name, images[i]))
			return true;
	if (!is_directory)
		return false;
	if (ends_with(dir, "SAVEDATA"))
	{
		char game[16];
		psp_disc_id(game, sizeof(game));
		return strlen(name) > 2 && strncasecmp(name, game, strlen(game)) != 0;
	}
	for (i = 0; i < ARRAY_SIZE(folders); i++)
		if (!strcmp(name, folders[i]))
			return true;
	return !strcasecmp(name, "Cheats");
}

static bool open_dir(file_system_t *fs, char *path, host_dir_t *dir, char *host)
{
	return (host_path(fs, path, host) && host_dir_open(dir, host, HOST_PATH_SIZE)) ||
		(fixed_host_path(fs, path, HOST_CASE_ALL, host) && host_dir_open(dir, host, HOST_PATH_SIZE));
}

/* With the names that path has, and not looking for short ones. */
static bool list_long_names(file_system_t *fs, char *path, psp_dir_list_t *list)
{
	const bool hide = psp_compat_flags()->HideISOFiles;
	host_dir_t dir;
	host_file_info_t info;
	PSPFileInfo *entry;
	char host[HOST_PATH_SIZE];

	if (!open_dir(fs, path, &dir, host))
		return false;
	while (host_dir_next(&dir, &info))
	{
		if (hide && is_hidden(path, dir.name, info.is_directory))
			continue;
		entry = psp_dir_list_add(list, dir.name);
		if (!entry)
			break;
		if (fs->flags & FS_FLAG_SIMULATE_FAT32)
			simulate_vfat_bug((char *)entry->name);
		fill_info(entry, &info);
		/* The PSP reports a size for the parent entry, but not for directories in general. */
		if (!strcmp(dir.name, ".."))
			entry->size = 4096;
	}
	host_dir_close(&dir);
	psp_dir_list_sort(list);

	/* Artificially add the /PSP directory to the root listing. */
	if ((fs->flags & FS_FLAG_STRIP_PSP) && !strcmp(path, "/"))
	{
		entry = psp_dir_list_add(list, "PSP");
		if (entry)
		{
			entry->type   = FILETYPE_DIRECTORY;
			entry->size   = 4096;
			entry->access = 0777;
		}
	}
	return true;
}

/* The long name in dir of a short one, over the one at name, which has room for size bytes. */
static void find_long_name(file_system_t *fs, char *dir, char *name, size_t size)
{
	psp_dir_list_t list;
	fat_short_name_t *names = NULL;
	int i;

	memset(&list, 0, sizeof(list));
	if (list_long_names(fs, dir, &list) && list.count)
		names = (fat_short_name_t *)pool_alloc(list.count * sizeof(*names));
	if (names && fat_short_names(list.entries, list.count, names))
	{
		for (i = 0; i < list.count; i++)
		{
			if (!strcasecmp(names[i].text, name))
			{
				strlcpy(name, list.entries[i].name, size);
				break;
			}
		}
	}
	pool_free(names);
	psp_dir_list_free(&list);
}

/* Rewrites any FAT 8.3 short-name components of a path to the long names they were generated from,
 * so a game that read a short name out of d_private can open the file by it.
 *
 * Note that this runs *before* the literal path is tried, not as a fallback after it fails. That's
 * deliberate: on Windows the host resolves its own 8.3 aliases, which are generated by a different
 * rule than ours, so opening the literal name can quietly land on a different file than the one we
 * handed the game in sceIoDread. Everywhere else the literal name simply wouldn't exist. */
static void resolve_short_names(file_system_t *fs, char *path)
{
	char given[PSP_PATH_SIZE];
	const char *in = given;
	size_t len     = 0;

	/* Only the memory stick is FAT, and only a name with a counter in it can be a short name, so
	 * ordinary paths cost one character scan and nothing more. */
	if (!(fs->flags & FS_FLAG_SIMULATE_FAT32) || !strchr(path, '~'))
		return;
	strlcpy(given, path, sizeof(given));
	path[0] = 0;
	while (*in)
	{
		const size_t part = strcspn(in, "/");
		if (part)
		{
			char name[PSP_PATH_SIZE];

			memcpy(name, in, part);
			name[part] = 0;
			if (strchr(name, '~'))
				find_long_name(fs, path, name, sizeof(name));
			if (len + strlen(name) + 2 > PSP_PATH_SIZE)
			{
				strlcpy(path, given, PSP_PATH_SIZE);
				return;
			}
			if (len)
				path[len++] = '/';
			strlcpy(path + len, name, PSP_PATH_SIZE - len);
			len += strlen(name);
		}
		in += part;
		if (*in)
			in++;
	}
}

/* What a device does */

static int open_path(file_system_t *fs, char *path, int access, const char *device)
{
	const int psp_access = access & FILEACCESS_PSP_FLAGS;
	open_file_t file;

	(void)device;
	if (!psp_access)
		return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
	resolve_short_names(fs, path);
	if (!open_file(fs, path, psp_access, &file))
	{
		if (!(access & FILEACCESS_PPSSPP_QUIET))
			ERROR_LOG(LOG_FileSystem, "DirectoryFileSystem::OpenFile('%s'): FAILED, %d - access = %d", path, errno, psp_access);
		return SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
	}
	if (access & FILEACCESS_APPEND)
		seek_file(fs, &file, 0, FILEMOVE_END);
	file.handle = pspfs_new_handle();
	return keep_file(fs, &file, path) ? (int)file.handle : (int)SCE_KERNEL_ERROR_ERRNO_NO_MEMORY;
}

static bool path_info(file_system_t *fs, char *path, PSPFileInfo *out)
{
	host_file_info_t info;
	char host[HOST_PATH_SIZE];

	resolve_short_names(fs, path);
	if (!(host_path(fs, path, host) && host_file_info(host, &info)) &&
		!(fixed_host_path(fs, path, HOST_CASE_ALL, host) && host_file_info(host, &info)))
		return false;
	fill_info(out, &info);
	out->atimeUs = info.atime_us;
	out->ctimeUs = info.ctime_us;
	out->mtimeUs = info.mtime_us;
	return true;
}

static bool list_dir(file_system_t *fs, char *path, psp_dir_list_t *list)
{
	/* A game can open a subdirectory by its short name too. */
	resolve_short_names(fs, path);
	return list_long_names(fs, path, list);
}

static bool make_dir(file_system_t *fs, char *path)
{
	char host[HOST_PATH_SIZE];
	bool made;

	/* Must fix case BEFORE attempting, because it would create duplicate (different case)
	 * directories. */
	if (fs->flags & FS_FLAG_CASE_SENSITIVE)
		host_fix_case(BASE(fs), below_base(fs, path), HOST_CASE_ANY);
	made = host_path(fs, path, host) && host_make_dir(host);
	MemoryStick_NotifyWrite();
	return made;
}

static bool remove_dir(file_system_t *fs, char *path)
{
	char host[HOST_PATH_SIZE];
	const bool removed = (host_path(fs, path, host) && host_delete_dir(host, sizeof(host))) ||
		(fixed_host_path(fs, path, HOST_CASE_ALL, host) && host_delete_dir(host, sizeof(host)));

	((directory_t *)fs)->moves++;
	MemoryStick_NotifyWrite();
	return removed;
}

static int rename_path(file_system_t *fs, char *from, const char *to)
{
	const char *slash  = strrchr(to, '/');
	const char *in_dir = strrchr(from, '/');
	const size_t dir   = in_dir ? in_dir + 1 - from : 0;
	char full_to[PSP_PATH_SIZE];
	char host_from[HOST_PATH_SIZE];
	char host_to[HOST_PATH_SIZE];
	bool renamed;

	/* Rename ignores the path (even if specified) on to. It goes in the same directory as from. */
	if (slash)
		to = slash + 1;
	memcpy(full_to, from, dir);
	if (strlcpy(full_to + dir, to, sizeof(full_to) - dir) >= sizeof(full_to) - dir)
		return -1;
	/* At this point, we should check if the paths match and give an already exists error. */
	if (!strcmp(from, full_to))
		return SCE_KERNEL_ERROR_ERRNO_FILE_ALREADY_EXISTS;

	/* In case TO should overwrite a file with different case.  Check error code? */
	if ((fs->flags & FS_FLAG_CASE_SENSITIVE) && !host_fix_case(BASE(fs), below_base(fs, full_to), HOST_CASE_PARENT))
		return -1;
	if (!host_path(fs, from, host_from) || !host_path(fs, full_to, host_to))
		return -1;
	renamed = host_rename(host_from, host_to);
	if (!renamed && (fs->flags & FS_FLAG_CASE_SENSITIVE))
	{
		/* May have failed due to case sensitivity on FROM, so try again.  Check error code? */
		if (!fixed_host_path(fs, from, HOST_CASE_ALL, host_from))
			return -1;
		renamed = host_rename(host_from, host_to);
	}
	/* TODO: Better error codes. */
	((directory_t *)fs)->moves++;
	MemoryStick_NotifyWrite();
	return renamed ? 0 : (int)SCE_KERNEL_ERROR_ERRNO_FILE_ALREADY_EXISTS;
}

static bool remove_path(file_system_t *fs, char *path)
{
	char host[HOST_PATH_SIZE];
	bool removed;

	resolve_short_names(fs, path);
	/* One of another case would be left. */
	removed = (fs->flags & FS_FLAG_CASE_SENSITIVE ? fixed_host_path(fs, path, HOST_CASE_ALL, host) : host_path(fs, path, host)) && host_delete_file(host);
	((directory_t *)fs)->moves++;
	MemoryStick_NotifyWrite();
	return removed;
}

static bool set_writable(file_system_t *fs, char *path, bool writable)
{
	char host[HOST_PATH_SIZE];
	return host_path(fs, path, host) && host_set_writable(host, writable);
}

static u64 free_space(file_system_t *fs, char *path)
{
	char host[HOST_PATH_SIZE];
	s64 space;

	if ((host_path(fs, path, host) && host_free_space(host, &space)) ||
		(fixed_host_path(fs, path, HOST_CASE_ALL, host) && host_free_space(host, &space)))
		return space;
	/* Just assume they're swimming in free disk space if we don't know otherwise. */
	return ~(u64)0;
}

static void close_all(file_system_t *fs)
{
	int i;

	for (i = 0; i < fs->files.count; i++)
	{
		open_file_t *file = (open_file_t *)open_files_at(&fs->files, i);
		INFO_LOG(LOG_FileSystem, "DirectoryFileSystem::CloseAll(): Force closing %d (%s)", (int)file->handle, file->path);
		close_file(fs, file);
	}
	fs->files.count = 0;
}

/* To file, the same one if it is open already: a state is loaded every frame for run-ahead. */
static bool take_open_file(const open_files_t *before, u32 handle, const char *path, int access, u32 moves, open_file_t *file)
{
	open_file_t *old = (open_file_t *)open_files_find(before, handle);

	if (!old || !old->stream || old->access != access || old->trunc_at != -1 || old->moves != moves || strcmp(old->path, path))
		return false;
	*file       = *old;
	old->stream = NULL;
	return true;
}

/* What is in a state: how many there are open, and for each its handle, its path on the device,
 * how it was opened, where in it the next read is, and since version 2 where it ends. */
static void do_state(file_system_t *fs, PointerWrap *p)
{
	const int version = state_section(p, "DirectoryFileSystem", 0, 2);
	open_files_t before;
	u32 position;
	int count, i;

	if (!version)
		return;
	count = state_count(p, fs->files.count, 17);
	if (!state_loading(p))
	{
		for (i = 0; i < count; i++)
		{
			open_file_t *file = (open_file_t *)open_files_at(&fs->files, i);
			position = (u32)filestream_tell(file->stream);
			STATE_DO(p, file->handle);
			state_string(p, file->path, 0);
			STATE_DO(p, file->access);
			STATE_DO(p, position);
			STATE_DO(p, file->trunc_at);
		}
		state_section_end(p, "DirectoryFileSystem");
		return;
	}

	before             = fs->files;
	fs->files.items    = NULL;
	fs->files.count    = 0;
	fs->files.capacity = 0;
	for (i = 0; i < count && !state_failed(p); i++)
	{
		open_file_t file;
		char path[PSP_PATH_SIZE];
		u32 handle = 0;
		int access = 0;
		s64 trunc_at;
		bool opened, kept;

		position = 0;
		STATE_DO(p, handle);
		state_string(p, path, sizeof(path));
		STATE_DO(p, access);
		STATE_DO(p, position);
		kept = take_open_file(&before, handle, path, access, ((directory_t *)fs)->moves, &file);
		/* The original open created the file, so an exclusive create would fail now. */
		opened = kept || open_file(fs, path, access & ~FILEACCESS_EXCL, &file);
		if (!opened)
			ERROR_LOG(LOG_FileSystem, "Failed to reopen file while loading state: %s", path);
		/* Where it is needs no seek, which would drop what the stream has read ahead. */
		else if ((!kept || (u32)filestream_tell(file.stream) != position) && (u32)seek_file(fs, &file, position, FILEMOVE_BEGIN) != position)
		{
			ERROR_LOG(LOG_FileSystem, "Failed to restore seek position while loading state: %s", path);
			/* Don't truncate a file we couldn't restore. */
			file.trunc_at = -1;
			file.path     = NULL;
			close_file(fs, &file);
			opened = false;
		}
		trunc_at = file.trunc_at;
		if (version >= 2)
			STATE_DO(p, trunc_at);
		/* Let's hope that things don't go that badly with the file mysteriously auto-closed.
		 * Better than not loading the save state at all, hopefully. */
		if (opened)
		{
			file.handle   = handle;
			file.access   = access;
			file.trunc_at = trunc_at;
			keep_file(fs, &file, path);
		}
	}
	/* What the state doesn't have. */
	for (i = 0; i < before.count; i++)
		close_file(fs, open_files_at(&before, i));
	open_files_free(&before);
	state_section_end(p, "DirectoryFileSystem");
}

static const file_system_ops_t directory_ops = {
	close_all, do_state,
	open_path, close_file, read_file, write_file, seek_file, dev_type, NULL,
	path_info, list_dir,
	make_dir, remove_dir, rename_path, remove_path, set_writable, free_space,
	NULL
};

#ifndef _WIN32
/* Whether the host has names apart that differ in their case. TODO: Add more special cases to
 * avoid the file creation dance. */
static bool is_case_sensitive(const char *base)
{
	char mixed[HOST_PATH_SIZE];
	char upper[HOST_PATH_SIZE];
	RFILE *file;
	bool made, sensitive;

	if (strlcpy(mixed, base, sizeof(mixed)) + 18 > sizeof(mixed))
		return true;
	strcpy(upper, mixed);
	strlcat(mixed, "/wJpCzSBNnZfxSgoS", sizeof(mixed));
	strlcat(upper, "/WJPCZSBNNZFXSGOS", sizeof(upper));
	file = filestream_open(mixed, RETRO_VFS_FILE_ACCESS_WRITE, RETRO_VFS_FILE_ACCESS_HINT_NONE);
	if (file)
		filestream_close(file);
	made      = path_is_valid(mixed);
	sensitive = made && !path_is_valid(upper);
	host_delete_file(mixed);
	INFO_LOG(LOG_IO, "Is file system case sensitive? %s (base: '%s') (checkOK: %d)", sensitive ? "yes" : "no", base, made);
	return sensitive;
}
#endif

file_system_t *directory_file_system(const char *base, u32 flags)
{
	const size_t len = strlen(base);
	directory_t *dir = (directory_t *)calloc(1, sizeof(*dir) + len);

	if (!dir)
		return NULL;
	memcpy(dir->base, base, len + 1);
	host_make_dir(base);
#ifndef _WIN32
	if (is_case_sensitive(base))
		flags |= FS_FLAG_CASE_SENSITIVE;
#endif
	dir->fs.ops             = &directory_ops;
	dir->fs.flags           = flags;
	dir->fs.files.item_size = sizeof(open_file_t);
	return &dir->fs;
}
