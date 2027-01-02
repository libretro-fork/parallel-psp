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

#include <compat/strl.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "Common/LogC.h"
#include "Common/File/HostFile.h"
#include "Core/FileSystems/IsoImage.h"
#include "Core/FileSystems/MetaFileSystem.h"
#include "Core/FileSystems/VirtualDiscFileSystem.h"
#include "Core/HLE/ErrorCodes.h"

#define SECTOR 2048

/* What a file is open as. These are in save states. */
#define OPEN_NORMAL 0
#define OPEN_LBN    1  /* some of the sectors, which are in one file */
#define OPEN_WHOLE  2  /* the disc, in sectors */

typedef struct {
	u32 handle;
	int kind;
	u32 index;       /* in the list of files, ~0 for the disc */
	RFILE *stream;
	u32 stream_index;  /* the file stream is, for the disc */
	u64 position;    /* not of OPEN_NORMAL */
	u64 start;       /* of OPEN_LBN in its file */
	u64 size;        /* of OPEN_LBN */
} open_file_t;

/* A file that has sectors. */
typedef struct {
	size_t name;  /* where in names */
	u32 first_sector;
	u32 size;
} disc_file_t;

typedef struct {
	file_system_t fs;
	disc_file_t *files;
	int file_count;
	int file_capacity;
	char *names;
	size_t names_used;
	size_t names_size;
	u32 next_sector;
	u32 last_read_sector;
	char base[1];  /* goes on past the end */
} virtual_disc_t;

static const char *file_name(const virtual_disc_t *disc, u32 index)
{
	return disc->names + disc->files[index].name;
}

/* The number of the new one, -1 without memory. */
static int add_file(virtual_disc_t *disc, const char *name, u32 first_sector, u32 size)
{
	const size_t len = strlen(name) + 1;

	if (disc->file_count == disc->file_capacity)
	{
		const int wanted   = disc->file_capacity ? disc->file_capacity * 2 : 64;
		disc_file_t *files = (disc_file_t *)realloc(disc->files, wanted * sizeof(*files));
		if (!files)
			return -1;
		disc->files         = files;
		disc->file_capacity = wanted;
	}
	if (disc->names_used + len > disc->names_size)
	{
		const size_t wanted = (disc->names_used + len) * 2 + 1024;
		char *names         = (char *)realloc(disc->names, wanted);
		if (!names)
			return -1;
		disc->names      = names;
		disc->names_size = wanted;
	}
	memcpy(disc->names + disc->names_used, name, len);
	disc->files[disc->file_count].name         = disc->names_used;
	disc->files[disc->file_count].first_sector = first_sector;
	disc->files[disc->file_count].size         = size;
	disc->names_used += len;
	return disc->file_count++;
}

/* -1 if it has no sectors yet. */
static int find_file(const virtual_disc_t *disc, const char *name)
{
	int i;

	for (i = 0; i < disc->file_count; i++)
		if (!strcmp(file_name(disc, i), name))
			return i;
	return -1;
}

static int find_or_add_file(virtual_disc_t *disc, const char *name, u64 size)
{
	int index = find_file(disc, name);

	if (index == -1)
	{
		index = add_file(disc, name, disc->next_sector, (u32)size);
		if (index != -1)
			disc->next_sector += ((u32)size + SECTOR - 1) / SECTOR;
	}
	return index;
}

/* The one that has all of size bytes from first_sector on. */
static int find_sectors(const virtual_disc_t *disc, u32 first_sector, u32 size, bool whole_sectors)
{
	int i;

	for (i = 0; i < disc->file_count; i++)
	{
		const disc_file_t *file = &disc->files[i];
		const u32 has = whole_sectors ? (file->size + SECTOR - 1) & ~(SECTOR - 1) : file->size;
		if (file->first_sector <= first_sector && (u64)(first_sector - file->first_sector) * SECTOR + size <= has)
			return i;
	}
	return -1;
}

static const char *without_slash(const char *path)
{
	while (*path == '/')
		path++;
	return path;
}

static bool host_path(const virtual_disc_t *disc, const char *path, char *out)
{
	strlcpy(out, disc->base, HOST_PATH_SIZE);
	path = without_slash(path);
	if (*path)
	{
		strlcat(out, "/", HOST_PATH_SIZE);
		return strlcat(out, path, HOST_PATH_SIZE) < HOST_PATH_SIZE;
	}
	return true;
}

/* What path is on the host, whose case it gets. */
static bool locate(const virtual_disc_t *disc, char *path, host_file_info_t *info)
{
	char host[HOST_PATH_SIZE];
	return host_fix_case(disc->base, path, HOST_CASE_ALL) && host_path(disc, path, host) && host_file_info(host, info);
}

static RFILE *open_stream(const virtual_disc_t *disc, u32 index)
{
	char host[HOST_PATH_SIZE];
	return host_path(disc, file_name(disc, index), host) ? filestream_open(host, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE) : NULL;
}

static bool has_parent_dir(const char *path)
{
	while (*path)
	{
		const size_t part = strcspn(path, "/\\");
		if (part == 2 && path[0] == '.' && path[1] == '.')
			return true;
		path += part;
		if (*path)
			path++;
	}
	return false;
}

static void load_index(virtual_disc_t *disc)
{
	char line[2048];
	char host[HOST_PATH_SIZE];
	RFILE *file = NULL;

	if (host_path(disc, VIRTUAL_DISC_INDEX, host) && path_is_valid(host))
		file = filestream_open(host, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
	if (!file)
		return;
	while (filestream_gets(file, line, sizeof(line)))
	{
		host_file_info_t info;
		char *text = line;
		char *name;
		char *plugin;
		u32 first, end;

		text[strcspn(text, "\r\n")] = 0;
		/* Ignore any UTF-8 BOM. */
		if (!strncmp(text, "\xEF\xBB\xBF", 3))
			text += 3;
		if (!*text || *text == ';')
			continue;
		name = strchr(text, ' ');
		if (!name)
		{
			ERROR_LOG(LOG_FileSystem, "Unexpected line in %s: %s", VIRTUAL_DISC_INDEX, text);
			continue;
		}
		name++;
		while (*name == '/')
			name++;
		/* PPSSPP can have a library here that makes the file up. */
		plugin = strchr(name, ':');
		if (plugin)
		{
			*plugin++ = 0;
			ERROR_LOG(LOG_FileSystem, "File handler plugins are not supported, ignoring handler %s for file %s", plugin, name);
		}
		/* This index file comes from the (often shared/downloaded) "virtual disc" folder itself.
		 * Without this check, a ".." component would let a crafted index file probe or open
		 * arbitrary host files/directories outside of it. */
		if (has_parent_dir(name))
		{
			ERROR_LOG(LOG_FileSystem, "Ignoring index entry with parent directory reference: %s", name);
			continue;
		}
		if (!host_path(disc, name, host) || !host_file_info(host, &info) || info.is_directory)
			info.size = 0;
		first = (u32)strtoul(text, NULL, 16);
		/* Keep what comes next past all of them, in case there are other files. */
		end = first + ((u32)info.size + SECTOR - 1) / SECTOR;
		if (end > disc->next_sector)
			disc->next_sector = end;
		add_file(disc, name, first, (u32)info.size);
	}
	filestream_close(file);
}

static bool is_lbn(const char *path)
{
	return !strncmp(path, "/sce_lbn", 8);
}

static int open_path(file_system_t *fs, char *path, int access, const char *device)
{
	virtual_disc_t *disc = (virtual_disc_t *)fs;
	host_file_info_t info;
	open_file_t file;
	int index = -1;

	(void)device;
	memset(&file, 0, sizeof(file));
	if (!*path)
	{
		file.kind  = OPEN_WHOLE;
		file.index = ~(u32)0;
	}
	else
	{
		if (is_lbn(path))
		{
			u32 first = 0xFFFFFFFF, size = 0xFFFFFFFF;
			iso_parse_lbn(path, &first, &size);
			index = find_sectors(disc, first, size, false);
			if (index == -1)
			{
				ERROR_LOG(LOG_FileSystem, "VirtualDiscFileSystem: sce_lbn used without calling fileinfo.");
				return 0;
			}
			file.kind  = OPEN_LBN;
			file.size  = size;
			file.start = (u64)(first - disc->files[index].first_sector) * SECTOR;
		}
		else if (locate(disc, path, &info) && !info.is_directory)
			index = find_or_add_file(disc, without_slash(path), info.size);
		file.index  = index;
		file.stream = index != -1 ? open_stream(disc, index) : NULL;
		if (!file.stream)
		{
			if (!(access & FILEACCESS_PPSSPP_QUIET))
				ERROR_LOG(LOG_FileSystem, "VirtualDiscFileSystem::OpenFile: FAILED, access = %i", access);
			return file.kind == OPEN_LBN ? 0 : (int)SCE_KERNEL_ERROR_ERRNO_FILE_NOT_FOUND;
		}
		if (file.start)
			filestream_seek(file.stream, file.start, RETRO_VFS_SEEK_POSITION_START);
	}
	file.handle = pspfs_new_handle();
	if (open_files_add(&fs->files, &file))
		return file.handle;
	if (file.stream)
		filestream_close(file.stream);
	return SCE_KERNEL_ERROR_ERRNO_NO_MEMORY;
}

static void close_file(file_system_t *fs, void *item)
{
	open_file_t *file = (open_file_t *)item;

	(void)fs;
	if (file->stream)
		filestream_close(file->stream);
}

static s64 seek_file(file_system_t *fs, void *item, s32 position, FileMove whence)
{
	open_file_t *file = (open_file_t *)item;

	if (file->kind == OPEN_NORMAL)
	{
		const int from = whence == FILEMOVE_BEGIN ? RETRO_VFS_SEEK_POSITION_START : whence == FILEMOVE_CURRENT ? RETRO_VFS_SEEK_POSITION_CURRENT : RETRO_VFS_SEEK_POSITION_END;
		if ((position || whence != FILEMOVE_CURRENT) && filestream_seek(file->stream, position, from) != 0)
			return -1;
		return filestream_tell(file->stream);
	}
	if (whence == FILEMOVE_BEGIN)
		file->position = (s64)position;
	else if (whence == FILEMOVE_CURRENT)
		file->position += (s64)position;
	else
		file->position = (file->kind == OPEN_LBN ? file->size : ((virtual_disc_t *)fs)->next_sector) + (s64)position;
	if (file->kind == OPEN_LBN && (position || whence != FILEMOVE_CURRENT))
		filestream_seek(file->stream, (u32)(file->start + file->position), RETRO_VFS_SEEK_POSITION_START);
	return file->position;
}

/* Any of the files on the disc, as many sectors as size is. */
static s64 read_sectors(virtual_disc_t *disc, open_file_t *file, u8 *data, s64 size, int *usec)
{
	const s64 bytes = size * SECTOR;
	const int index = find_sectors(disc, (u32)file->position, (u32)bytes, true);
	u32 start, left;
	s64 got;

	if (index == -1)
	{
		ERROR_LOG(LOG_FileSystem, "VirtualDiscFileSystem: Reading from unknown address in %08x at %08llx", file->handle, (unsigned long long)file->position);
		return 0;
	}
	if (file->stream && file->stream_index != (u32)index)
	{
		filestream_close(file->stream);
		file->stream = NULL;
	}
	if (!file->stream)
		file->stream = open_stream(disc, index);
	file->stream_index = index;
	if (!file->stream)
	{
		ERROR_LOG(LOG_FileSystem, "VirtualDiscFileSystem: Error opening file %s", file_name(disc, index));
		return 0;
	}

	start = ((u32)file->position - disc->files[index].first_sector) * SECTOR;
	left  = disc->files[index].size - start;
	filestream_seek(file->stream, start, RETRO_VFS_SEEK_POSITION_START);
	/* the file doesn't fill the whole last sector
	 * read what's there and zero fill the rest like on a real disc */
	got = filestream_read(file->stream, data, left < bytes ? left : bytes);
	if (got < 0)
		got = 0;
	memset(data + got, 0, (size_t)(bytes - got));

	file->position += size;
	/* This is an estimate, sometimes it takes 1+ seconds, but it definitely takes time.
	 * TODO: This probably isn't enough... */
	if (abs((int)disc->last_read_sector - (int)file->position) > 100)
		*usec = 100000;
	disc->last_read_sector = (u32)file->position;
	return size;
}

static s64 read_file(file_system_t *fs, void *item, u8 *data, s64 size, int *usec)
{
	open_file_t *file = (open_file_t *)item;
	s64 got;

	if (file->kind == OPEN_WHOLE)
		return read_sectors((virtual_disc_t *)fs, file, data, size, usec);
	if (file->kind == OPEN_LBN && file->position + size > file->size)
	{
		/* Clamp to the remaining size, but read what we can. */
		const s64 left = file->size - file->position;
		WARN_LOG(LOG_FileSystem, "VirtualDiscFileSystem: Reading beyond end of file, clamping size %lld to %lld", (long long)size, (long long)left);
		size = left;
	}
	got = size > 0 ? filestream_read(file->stream, data, size) : 0;
	file->position += got;
	return got;
}

static u32 dev_type(file_system_t *fs, void *item)
{
	const int kind = ((const open_file_t *)item)->kind;

	(void)fs;
	return kind == OPEN_WHOLE ? PSP_DEV_BLOCK : kind == OPEN_LBN ? PSP_DEV_FILE | PSP_DEV_EMU_LBN : PSP_DEV_FILE;
}

static void fill_times(PSPFileInfo *out, const host_file_info_t *info)
{
	host_local_time(info->atime, &out->atime);
	host_local_time(info->ctime, &out->ctime);
	host_local_time(info->mtime, &out->mtime);
}

static bool path_info(file_system_t *fs, char *path, PSPFileInfo *out)
{
	virtual_disc_t *disc = (virtual_disc_t *)fs;
	host_file_info_t info;
	int index;

	if (is_lbn(path))
	{
		u32 first = 0xFFFFFFFF, size = 0xFFFFFFFF;
		iso_parse_lbn(path, &first, &size);
		out->size             = size;
		out->access           = 0444;
		out->startSector      = first;
		out->isOnSectorSystem = true;
		out->numSectors       = (size + SECTOR - 1) / SECTOR;
		return true;
	}
	if (!locate(disc, path, &info))
		return false;
	out->access = 0555;
	if (info.is_directory)
	{
		out->type = FILETYPE_DIRECTORY;
		return true;
	}
	index = find_or_add_file(disc, without_slash(path), info.size);
	if (index != -1)
	{
		out->isOnSectorSystem = true;
		out->startSector      = disc->files[index].first_sector;
	}
	out->size       = info.size;
	out->numSectors = (u32)((info.size + SECTOR - 1) / SECTOR);
	fill_times(out, &info);
	return true;
}

static bool list_dir(file_system_t *fs, char *path, psp_dir_list_t *list)
{
	virtual_disc_t *disc = (virtual_disc_t *)fs;
	const size_t base    = strlen(disc->base);
	host_dir_t dir;
	host_file_info_t info;
	char host[HOST_PATH_SIZE];

	if (!host_fix_case(disc->base, path, HOST_CASE_ALL) || !host_path(disc, path, host) || !host_dir_open(&dir, host, sizeof(host)))
	{
		ERROR_LOG(LOG_FileSystem, "Error opening directory %s", path);
		return false;
	}
	while (host_dir_next(&dir, &info))
	{
		PSPFileInfo *entry;
		if (host_name_is_dots(dir.name))
			continue;
		entry = psp_dir_list_add(list, dir.name);
		if (!entry)
			break;
		entry->access           = 0555;
		entry->size             = info.size;
		entry->isOnSectorSystem = true;
		fill_times(entry, &info);
		if (info.is_directory)
			entry->type = FILETYPE_DIRECTORY;
		else
		{
			const int index = find_or_add_file(disc, without_slash(host + base), info.size);
			if (index != -1)
				entry->startSector = disc->files[index].first_sector;
		}
	}
	host_dir_close(&dir);
	return true;
}

static void close_all(file_system_t *fs)
{
	int i;

	for (i = 0; i < fs->files.count; i++)
		close_file(fs, open_files_at(&fs->files, i));
	fs->files.count = 0;
}

static void load_open_file(virtual_disc_t *disc, const open_files_t *before, PointerWrap *p)
{
	open_file_t *old;
	open_file_t file;

	memset(&file, 0, sizeof(file));
	STATE_DO(p, file.handle);
	STATE_DO(p, file.index);
	STATE_DO(p, file.kind);
	STATE_DO(p, file.position);
	STATE_DO(p, file.start);
	STATE_DO(p, file.size);
	/* The same stream if it is open already: a state is loaded every frame for run-ahead. */
	old = (open_file_t *)open_files_find(before, file.handle);
	if (old && (old->kind != file.kind || old->index != file.index))
		old = NULL;
	if (old)
	{
		file.stream       = old->stream;
		file.stream_index = old->stream_index;
		old->stream       = NULL;
	}
	if (file.kind != OPEN_WHOLE)
	{
		if (file.index >= (u32)disc->file_count)
		{
			ERROR_LOG(LOG_FileSystem, "Savestate has an invalid file index %u", file.index);
			state_fail(p);
			return;
		}
		if (!file.stream)
			file.stream = open_stream(disc, file.index);
		if (!file.stream)
		{
			ERROR_LOG(LOG_FileSystem, "Failed to create file handle for %s.", file_name(disc, file.index));
			return;
		}
		filestream_seek(file.stream, file.position + (file.kind == OPEN_LBN ? file.start : 0), RETRO_VFS_SEEK_POSITION_START);
	}
	if (!open_files_add(&disc->fs.files, &file) && file.stream)
		filestream_close(file.stream);
}

/* The files from i on go, and with them all that is open. */
static void forget_files(virtual_disc_t *disc, int i)
{
	close_all(&disc->fs);
	if (i < disc->file_count)
		disc->names_used = disc->files[i].name;
	disc->file_count = i;
}

static void do_state(file_system_t *fs, PointerWrap *p)
{
	virtual_disc_t *disc = (virtual_disc_t *)fs;
	const int version    = state_section(p, "VirtualDiscFileSystem", 1, 2);
	const bool load      = state_loading(p);
	open_files_t before;
	int file_count, open_count, i;
	bool same = true;

	if (!version)
		return;
	file_count = state_count(p, disc->file_count, 13);
	open_count = state_count(p, fs->files.count, 36);
	STATE_DO(p, disc->next_sector);

	for (i = 0; i < file_count && !state_failed(p); i++)
	{
		char name[PSP_PATH_SIZE];
		u32 first = 0, size = 0;
		if (!load)
		{
			state_string(p, disc->names + disc->files[i].name, 0);
			STATE_DO(p, disc->files[i].first_sector);
			STATE_DO(p, disc->files[i].size);
			continue;
		}
		state_string(p, name, sizeof(name));
		STATE_DO(p, first);
		STATE_DO(p, size);
		/* Most of them, if not all, are there already. */
		same = same && i < disc->file_count && !strcmp(file_name(disc, i), without_slash(name))
			&& disc->files[i].first_sector == first && disc->files[i].size == size;
		if (same)
			continue;
		if (i < disc->file_count)
			forget_files(disc, i);
		if (add_file(disc, without_slash(name), first, size) == -1)
			state_fail(p);
	}
	before = fs->files;
	if (load)
	{
		if (same && file_count < disc->file_count)
			forget_files(disc, file_count);
		before             = fs->files;
		fs->files.items    = NULL;
		fs->files.count    = 0;
		fs->files.capacity = 0;
	}
	for (i = 0; i < open_count && !state_failed(p); i++)
	{
		open_file_t file;
		if (load)
		{
			load_open_file(disc, &before, p);
			continue;
		}
		memcpy(&file, open_files_at(&fs->files, i), sizeof(file));
		if (file.kind == OPEN_NORMAL)
			file.position = filestream_tell(file.stream);
		STATE_DO(p, file.handle);
		STATE_DO(p, file.index);
		STATE_DO(p, file.kind);
		STATE_DO(p, file.position);
		STATE_DO(p, file.start);
		STATE_DO(p, file.size);
	}
	if (load)
	{
		/* What the state doesn't have. */
		for (i = 0; i < before.count; i++)
			close_file(fs, open_files_at(&before, i));
		open_files_free(&before);
	}
	if (version >= 2)
		STATE_DO(p, disc->last_read_sector);
	else
		disc->last_read_sector = 0;
	state_section_end(p, "VirtualDiscFileSystem");
}

static void destroy(file_system_t *fs)
{
	virtual_disc_t *disc = (virtual_disc_t *)fs;

	close_all(fs);
	free(disc->files);
	free(disc->names);
}

static const file_system_ops_t virtual_disc_ops = {
	destroy, do_state,
	open_path, close_file, read_file, NULL, seek_file, dev_type, NULL,
	path_info, list_dir,
	NULL, NULL, NULL, NULL, NULL, NULL,
	NULL
};

file_system_t *virtual_disc_file_system(const char *base)
{
	const size_t len     = strlen(base);
	virtual_disc_t *disc = (virtual_disc_t *)calloc(1, sizeof(*disc) + len);

	if (!disc)
		return NULL;
	memcpy(disc->base, base, len + 1);
	disc->fs.ops             = &virtual_disc_ops;
	disc->fs.flags           = FS_FLAG_UMD;
	disc->fs.files.item_size = sizeof(open_file_t);
	load_index(disc);
	return &disc->fs;
}
