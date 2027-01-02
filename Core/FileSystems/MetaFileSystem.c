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
#ifndef _MSC_VER
#include <strings.h>
#endif

#include <compat/posix_string.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelThreadC.h"

/* All there are, and more. */
#define MAX_MOUNTS 24

typedef struct {
	const char *device;
	file_system_t *fs;
	bool whole;
} mount_t;

typedef struct {
	s32 thread;
	char path[PSP_PATH_SIZE];
} thread_dir_t;

/* The order of these is meaningful - lookups are always a linear search from the start. */
static mount_t mounts[MAX_MOUNTS];
static int mount_count;
/* For the UMD host0 hack. */
static bool host0_mapped;

static s32 next_handle = 1;

static char starting_dir[PSP_PATH_SIZE];
/* By thread, as a save state has them. */
static thread_dir_t *thread_dirs;
static int thread_dir_count;
static int thread_dir_capacity;

/* What a device goes by, when it has more than one name. This can change without breaking save
 * states. */
static const char *normal_device(const char *path, size_t *len)
{
	static const char *const same[][2] = {
		{ "memstick:", "ms0:" },
		/* Should we simply make this case insensitive? */
		{ "DISC0:", "disc0:" }
	};
	const char *name = path;
	size_t i;

	for (i = 0; i < ARRAY_SIZE(same); i++)
		if (strlen(same[i][0]) == *len && !strncmp(path, same[i][0], *len))
			name = same[i][1];
	/* Seems like umd00: etc. work just fine... avoid umd1/umd for tests. */
	if (*len >= 3 && !strncmp(path, "umd", 3) && !(*len == 5 && path[3] == '1') && *len != 4)
		name = "umd0:";
	if (*len >= 4 && !strncmp(path, "host", 4))
		name = "host0:";
	if (name != path)
		*len = strlen(name);
	return name;
}

static mount_t *find_mount(const char *device, size_t len, bool any_case)
{
	int i;

	device = normal_device(device, &len);
	for (i = 0; i < mount_count; i++)
	{
		const char *name = mounts[i].device;
		if (strlen(name) == len && !(any_case ? strncasecmp(name, device, len) : strncmp(name, device, len)))
			return &mounts[i];
	}
	return NULL;
}

/* The one of a path that names it. */
static mount_t *mount_of(const char *path)
{
	const char *colon = strchr(path, ':');
	return colon ? find_mount(path, colon + 1 - path, false) : NULL;
}

/* Adds the parts of path to out, past the device's name in there, without "." and with ".."
 * applied. False if it doesn't fit. */
static bool add_parts(char *out, size_t device_len, const char *path)
{
	const char *whole = path;
	size_t len = strlen(out);

	while (*path)
	{
		/* TODO: This should only be done for ms0:/ etc. */
		const size_t part = strcspn(path, "/\\");
		if (part == 2 && path[0] == '.' && path[1] == '.')
		{
			/* The PSP silently ignores attempts to .. to parent of root directory */
			if (len == device_len)
				WARN_LOG(LOG_FileSystem, "RealPath: ignoring .. beyond root - root directory is its own parent: \"%s\"", whole);
			while (len > device_len && out[--len] != '/')
				;
		}
		else if (part && !(part == 1 && path[0] == '.'))
		{
			if (len + part + 2 > PSP_PATH_SIZE)
				return false;
			out[len++] = '/';
			memcpy(out + len, path, part);
			len += part;
		}
		path += part;
		if (*path)
			path++;
	}
	out[len] = 0;
	return true;
}

/* Changes relative paths to absolute, removes ".", "..", and trailing "/"
 * "drive:./blah" is absolute (ignore the dot) and "/blah" is relative (because it's missing "drive:")
 * babel (and possibly other games) use "/directoryThatDoesNotExist/../directoryThatExists/filename" */
static bool real_path(const char *current, const char *path, char *out)
{
	const char *colon = strchr(path, ':');
	size_t device_len;

	if (!*path)
		return strlcpy(out, current, PSP_PATH_SIZE) < PSP_PATH_SIZE;
	/* There's nothing after the colon, e.g. umd0: - this is perfectly valid. And "disc0:" is
	 * different from "disc0:/". */
	if (colon && (!colon[1] || (colon[1] == '/' && !colon[2])))
		return strlcpy(out, path, PSP_PATH_SIZE) < PSP_PATH_SIZE;

	if (colon)
	{
		device_len = colon + 1 - path;
		if (device_len >= PSP_PATH_SIZE)
			return false;
		memcpy(out, path, device_len);
		out[device_len] = 0;
		return add_parts(out, device_len, colon + 1);
	}

	if (!*current)
	{
		ERROR_LOG(LOG_FileSystem, "RealPath: inPath \"%s\" is relative, but current directory is empty", path);
		return false;
	}
	colon = strchr(current, ':');
	if (!colon)
	{
		ERROR_LOG(LOG_FileSystem, "RealPath: inPath \"%s\" is relative, but current directory \"%s\" has no prefix", path, current);
		return false;
	}
	if (!colon[1])
		WARN_LOG(LOG_FileSystem, "RealPath: inPath \"%s\" is relative, but current directory \"%s\" is all prefix and no path. Using \"/\" as path for current directory.", path, current);
	device_len = colon + 1 - current;
	memcpy(out, current, device_len);
	out[device_len] = 0;
	return add_parts(out, device_len, colon + 1) && add_parts(out, device_len, path);
}

/* The first that isn't before thread. */
static int find_thread_dir(s32 thread)
{
	int i = 0;
	while (i < thread_dir_count && thread_dirs[i].thread < thread)
		i++;
	return i;
}

/* What path is on, and with that what it is there: to out, which has room for PSP_PATH_SIZE. */
static int map_path(const char *path, char *out, mount_t **mount)
{
	const s32 thread    = __KernelGetCurThread();
	const int i         = find_thread_dir(thread);
	const char *current = starting_dir;
	int error           = SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
	const char *given;
	const char *colon;
	char umd_path[PSP_PATH_SIZE];

	/* "ms0:/file.txt" is equivalent to "   ms0:/file.txt".  Yes, really. */
	if (strchr(path, ':'))
		while (*path == ' ')
			path++;
	given = path;

	/* Special handling: host0:command.txt (as seen in Super Monkey Ball Adventures, for example)
	 * appears to mean the current directory on the UMD.
	 * Actually, not sure if this is still needed. It doesn't make a whole lot of sense. */
	if (!host0_mapped && !strncasecmp(path, "host0:", 6))
	{
		strlcpy(umd_path, "umd0:", sizeof(umd_path));
		if (strlcat(umd_path, path + 6, sizeof(umd_path)) >= sizeof(umd_path))
			return error;
		path = umd_path;
	}

	/* Hm, does this make sense? Doesn't each drive has its own currentDir per thread, or maybe not? */
	if (i < thread_dir_count && thread_dirs[i].thread == thread)
		current = thread_dirs[i].path;
	else if (!strchr(path, ':'))
	{
		/* Attempt to emulate SCE_KERNEL_ERROR_NOCWD / 8002032C: may break things requiring fixes elsewhere */
		error = SCE_KERNEL_ERROR_NOCWD;
		WARN_LOG(LOG_FileSystem, "Path is relative, but current directory not set for thread %i. returning 8002032C(SCE_KERNEL_ERROR_NOCWD) instead.", thread);
	}

	if (real_path(current, path, out))
	{
		colon  = strchr(out, ':');
		*mount = colon ? find_mount(out, colon + 1 - out, true) : NULL;
		if (*mount)
		{
			memmove(out, colon + 1, strlen(colon + 1) + 1);
			return error == (int)SCE_KERNEL_ERROR_NOCWD ? error : 0;
		}
		error = SCE_KERNEL_ERROR_NODEV;
	}
	DEBUG_LOG(LOG_FileSystem, "MapFilePath: failed mapping \"%s\", returning false", given);
	return error;
}

/* The same for what the file system gets: the disc is "", whatever was asked for on it. */
static int map_file(const char *path, char *out, mount_t **mount)
{
	const int error = map_path(path, out, mount);
	if (!error && (*mount)->whole)
		*out = 0;
	return error;
}

static file_system_t *file_of(u32 handle, void **file)
{
	int i;

	for (i = 0; i < mount_count; i++)
	{
		*file = open_files_find(&mounts[i].fs->files, handle);
		if (*file)
			return mounts[i].fs;
	}
	return NULL;
}

static void release(file_system_t *fs)
{
	if (--fs->mounts)
		return;
	fs->ops->destroy(fs);
	open_files_free(&fs->files);
	free(fs);
}

static void mount_device(const char *device, file_system_t *fs, bool whole)
{
	mount_t *mount = NULL;
	int i;

	fs->mounts++;
	for (i = 0; i < mount_count; i++)
		if (!strcmp(mounts[i].device, device))
			mount = &mounts[i];
	if (mount)
		release(mount->fs);
	else
	{
		if (mount_count == MAX_MOUNTS)
		{
			release(fs);
			return;
		}
		if (!strcmp(device, "host0:"))
			host0_mapped = true;
		mount = &mounts[mount_count++];
	}
	mount->device = device;
	mount->fs     = fs;
	mount->whole  = whole;
}

void pspfs_mount(const char *device, file_system_t *fs)
{
	if (fs)
		mount_device(device, fs, false);
}

void pspfs_mount_whole(const char *device, file_system_t *fs)
{
	if (fs)
		mount_device(device, fs, true);
}

void pspfs_shutdown(void)
{
	int i;

	for (i = 0; i < mount_count; i++)
		release(mounts[i].fs);
	mount_count  = 0;
	host0_mapped = false;
	next_handle  = 1;
	*starting_dir = 0;
	free(thread_dirs);
	thread_dirs         = NULL;
	thread_dir_count    = 0;
	thread_dir_capacity = 0;
}

u32 pspfs_new_handle(void)
{
	const s32 handle = next_handle;
	/* Some code assumes it'll never become 0. */
	next_handle = handle == 0x7FFFFFFF ? 1 : handle + 1;
	return handle;
}

void pspfs_set_starting_directory(const char *path)
{
	strlcpy(starting_dir, path, sizeof(starting_dir));
}

static bool set_thread_dir(s32 thread, const char *device, const char *path)
{
	const int i = find_thread_dir(thread);

	if (i == thread_dir_count || thread_dirs[i].thread != thread)
	{
		if (thread_dir_count == thread_dir_capacity)
		{
			const int wanted    = thread_dir_capacity ? thread_dir_capacity * 2 : 8;
			thread_dir_t *grown = (thread_dir_t *)realloc(thread_dirs, wanted * sizeof(*grown));
			if (!grown)
				return false;
			thread_dirs         = grown;
			thread_dir_capacity = wanted;
		}
		memmove(&thread_dirs[i + 1], &thread_dirs[i], (thread_dir_count - i) * sizeof(*thread_dirs));
		thread_dirs[i].thread = thread;
		thread_dir_count++;
	}
	strlcpy(thread_dirs[i].path, device, PSP_PATH_SIZE);
	strlcat(thread_dirs[i].path, path, PSP_PATH_SIZE);
	return true;
}

void pspfs_thread_ended(int thread)
{
	const int i = find_thread_dir(thread);

	if (i == thread_dir_count || thread_dirs[i].thread != thread)
		return;
	thread_dir_count--;
	memmove(&thread_dirs[i], &thread_dirs[i + 1], (thread_dir_count - i) * sizeof(*thread_dirs));
}

int pspfs_change_dir(const char *path)
{
	const s32 thread = __KernelGetCurThread();
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];
	int i;

	/* Retain the old path and fail if the arg is 1023 bytes or longer. */
	if (strlen(path) >= 1023)
		return SCE_KERNEL_ERROR_NAMETOOLONG;

	if (map_path(path, mapped, &mount) == 0)
		return set_thread_dir(thread, mount->device, mapped) ? 0 : (int)SCE_KERNEL_ERROR_NO_MEMORY;
	for (i = 0; i < mount_count; i++)
	{
		const char *device = mounts[i].device;
		if (!strncasecmp(device, path, strlen(device)))
		{
			/* The PSP is completely happy with invalid current dirs as long as they have a valid device. */
			WARN_LOG(LOG_FileSystem, "ChDir failed to map path \"%s\", saving as current directory anyway", path);
			return set_thread_dir(thread, "", path) ? 0 : (int)SCE_KERNEL_ERROR_NO_MEMORY;
		}
	}
	WARN_LOG(LOG_FileSystem, "ChDir failed to map device for \"%s\", failing", path);
	return SCE_KERNEL_ERROR_NODEV;
}

u32 pspfs_flags(const char *path)
{
	const mount_t *mount = mount_of(path);
	return mount ? mount->fs->flags : 0;
}

bool pspfs_has_device(const char *path)
{
	return mount_of(path) != NULL;
}

bool pspfs_is_host(const char *path)
{
	const mount_t *host = mount_of("host0:");
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];

	return host && map_file(path, mapped, &mount) == 0 && mount->fs == host->fs;
}

int pspfs_open(const char *path, int access)
{
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];
	const int error = map_file(path, mapped, &mount);

	return error ? error : mount->fs->ops->open(mount->fs, mapped, access, mount->device);
}

void pspfs_close(u32 handle)
{
	void *file;
	file_system_t *fs = file_of(handle, &file);

	if (!fs)
		return;
	fs->ops->close(fs, file);
	open_files_remove(&fs->files, file);
}

s64 pspfs_start_read(u32 handle, void *data, s64 size, int *usec, u32 *read)
{
	void *file;
	file_system_t *fs = file_of(handle, &file);

	*read = 0;
	if (!fs || size < 0 || !fs->ops->start_read)
		return pspfs_read(handle, data, size, usec);
	return fs->ops->start_read(fs, file, (u8 *)data, size, usec, read);
}

s64 pspfs_read(u32 handle, void *data, s64 size, int *usec)
{
	void *file;
	file_system_t *fs = file_of(handle, &file);
	int ignored;

	if (!fs)
		return 0;
	if (size < 0)
	{
		ERROR_LOG(LOG_FileSystem, "Invalid read for %lld bytes", (long long)size);
		return 0;
	}
	return fs->ops->read(fs, file, (u8 *)data, size, usec ? usec : &ignored);
}

s64 pspfs_write(u32 handle, const void *data, s64 size)
{
	void *file;
	file_system_t *fs = file_of(handle, &file);

	if (!fs)
		return 0;
	if (!fs->ops->write)
	{
		ERROR_LOG(LOG_FileSystem, "This can only be read, not written");
		return 0;
	}
	return fs->ops->write(fs, file, (const u8 *)data, size);
}

s64 pspfs_seek(u32 handle, s32 position, FileMove whence)
{
	void *file;
	file_system_t *fs = file_of(handle, &file);

	return fs ? fs->ops->seek(fs, file, position, whence) : 0;
}

u32 pspfs_dev_type(u32 handle)
{
	void *file;
	file_system_t *fs = file_of(handle, &file);

	return fs ? fs->ops->dev_type(fs, file) : 0;
}

int pspfs_ioctl(u32 handle, u32 cmd, u32 out, u32 out_len)
{
	void *file;
	file_system_t *fs = file_of(handle, &file);

	if (!fs)
		return SCE_KERNEL_ERROR_ERROR;
	return fs->ops->ioctl ? fs->ops->ioctl(fs, file, cmd, out, out_len) : (int)SCE_KERNEL_ERROR_ERRNO_FUNCTION_NOT_SUPPORTED;
}

bool pspfs_info(const char *path, PSPFileInfo *info)
{
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];

	memset(info, 0, sizeof(*info));
	info->type   = FILETYPE_NORMAL;
	info->exists = map_file(path, mapped, &mount) == 0 && mount->fs->ops->info(mount->fs, mapped, info);
	return info->exists;
}

bool pspfs_exists(const char *path)
{
	PSPFileInfo info;
	return pspfs_info(path, &info);
}

bool pspfs_list(const char *path, psp_dir_list_t *list)
{
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];

	memset(list, 0, sizeof(*list));
	if (map_file(path, mapped, &mount) != 0)
		return false;
	return mount->whole || mount->fs->ops->list(mount->fs, mapped, list);
}

bool pspfs_make_dir(const char *path)
{
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];

	return map_file(path, mapped, &mount) == 0 && mount->fs->ops->make_dir && mount->fs->ops->make_dir(mount->fs, mapped);
}

bool pspfs_remove_dir(const char *path)
{
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];

	return map_file(path, mapped, &mount) == 0 && mount->fs->ops->remove_dir && mount->fs->ops->remove_dir(mount->fs, mapped);
}

int pspfs_rename(const char *from, const char *to)
{
	mount_t *mount, *to_mount;
	char mapped[PSP_PATH_SIZE], to_mapped[PSP_PATH_SIZE];

	if (map_file(from, mapped, &mount) != 0)
		return -1;
	/* If it's a relative path, it seems to always use from's filesystem. */
	if (strstr(to, ":/"))
	{
		if (map_file(to, to_mapped, &to_mount) < 0)
			return -1;
		if (mount->fs != to_mount->fs || mount->whole != to_mount->whole)
			return SCE_KERNEL_ERROR_XDEV;
		to = to_mapped;
	}
	return mount->fs->ops->rename ? mount->fs->ops->rename(mount->fs, mapped, to) : -1;
}

bool pspfs_remove(const char *path)
{
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];

	return map_file(path, mapped, &mount) == 0 && mount->fs->ops->remove && mount->fs->ops->remove(mount->fs, mapped);
}

bool pspfs_set_writable(const char *path, bool writable)
{
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];

	return map_file(path, mapped, &mount) == 0 && mount->fs->ops->set_writable && mount->fs->ops->set_writable(mount->fs, mapped, writable);
}

u64 pspfs_free_space(const char *path)
{
	mount_t *mount;
	char mapped[PSP_PATH_SIZE];

	return map_file(path, mapped, &mount) == 0 && mount->fs->ops->free_space ? mount->fs->ops->free_space(mount->fs, mapped) : 0;
}

u8 *pspfs_read_file(const char *path, size_t *size, bool quiet)
{
	const int handle = pspfs_open(path, FILEACCESS_READ | (quiet ? FILEACCESS_PPSSPP_QUIET : 0));
	u8 *data = NULL;
	s64 end;

	*size = 0;
	if (handle < 0)
		return NULL;
	end = pspfs_seek(handle, 0, FILEMOVE_END);
	pspfs_seek(handle, 0, FILEMOVE_BEGIN);
	if (end >= 0 && (u64)end < (size_t)-1)
		data = (u8 *)malloc((size_t)end + 1);
	if (data && pspfs_read(handle, data, end, NULL) != end)
	{
		free(data);
		data = NULL;
	}
	pspfs_close(handle);
	if (data)
	{
		data[end] = 0;
		*size     = (size_t)end;
	}
	return data;
}

bool pspfs_write_file(const char *path, const void *data, size_t size)
{
	const int handle = pspfs_open(path, FILEACCESS_WRITE | FILEACCESS_CREATE | FILEACCESS_TRUNCATE);
	s64 written;

	if (handle < 0)
		return false;
	written = pspfs_write(handle, data, size);
	pspfs_close(handle);
	return written == (s64)size;
}

void pspfs_do_state(PointerWrap *p)
{
	/* The mounts are serialized positionally: one section per mount, in mount order, with no
	 * length to skip by. That order is the order pspfs_mount() first saw each device during boot,
	 * which spans more than MountFileSystems() - booting an ISO, MountGameISO() has already added
	 * umd0:, umd1:, umd: and disc0: by the time we get there. An older build's savestate simply
	 * lacks the sections for mounts that didn't exist yet, and we have to leave out exactly those
	 * to stay lined up. We only know how many are missing, not which, hence the list below.
	 *
	 * ADDING A NEW MOUNT: prepend its device here, or every existing savestate stops loading with
	 * "Failure at <whatever section follows>". Newest first, because a state missing k mounts is
	 * missing the k most recently added ones. Where the new mount falls in the order doesn't
	 * matter - skipping it by name leaves the relative order of all the others unchanged.
	 *
	 * DO NOT REORDER EXISTING MOUNTS. Sections are paired with filesystems purely by position, so
	 * swapping two mounts feeds every old savestate's sections to the wrong filesystems, silently
	 * and with no version to catch it.
	 *
	 * RENAMING OR REMOVING A MOUNT isn't handled here either: a section in the state we have no
	 * mount for can't be skipped, because we can't know how long it is. Either of those needs a
	 * format change - storing the devices, or a length per section. */
	static const char *const added_over_time[] = { "flash1:", "pfat0:" };
	u32 found = mount_count;
	int missing, count, i, j;

	if (!state_section(p, "MetaFileSystem", 1, 1))
		return;
	STATE_DO(p, next_handle);

	count = state_count(p, thread_dir_count, 9);
	if (state_loading(p))
		thread_dir_count = 0;
	for (i = 0; i < count && !state_failed(p); i++)
	{
		s32 thread = 0;
		char path[PSP_PATH_SIZE];
		if (!state_loading(p))
		{
			STATE_DO(p, thread_dirs[i].thread);
			state_string(p, thread_dirs[i].path, PSP_PATH_SIZE);
			continue;
		}
		STATE_DO(p, thread);
		state_string(p, path, sizeof(path));
		if (!set_thread_dir(thread, "", path))
			state_fail(p);
	}

	STATE_DO(p, found);
	missing = found < (u32)mount_count ? mount_count - (int)found : 0;
	if (found > (u32)mount_count || missing > (int)ARRAY_SIZE(added_over_time))
	{
		state_fail(p);
		ERROR_LOG(LOG_FileSystem, "Savestate failure: number of filesystems doesn't match (%d in state, %d mounted).", (int)found, mount_count);
		return;
	}
	for (i = 0; i < mount_count; i++)
	{
		bool skip = false;
		for (j = 0; j < missing; j++)
			skip = skip || !strcmp(mounts[i].device, added_over_time[j]);
		if (!skip)
			mounts[i].fs->ops->do_state(mounts[i].fs, p);
	}
	state_section_end(p, "MetaFileSystem");
}
