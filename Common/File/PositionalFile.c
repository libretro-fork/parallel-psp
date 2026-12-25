#include <stdlib.h>
#include <string.h>

#include <retro_atomic.h>
#include <streams/file_stream.h>

#include "Common/File/PositionalFile.h"

#define MAX_HANDLES 8

typedef struct {
	RFILE *stream;
	int64_t pos;  /* where the stream is, -1 when unknown */
} file_handle_t;

struct positional_file {
	int64_t size;
	/* Whoever makes one of these 1 has the handle of that number. */
	retro_atomic_int_t taken[MAX_HANDLES];
	file_handle_t handles[MAX_HANDLES];
	char path[1];  /* goes on past the end */
};

static RFILE *open_stream(const char *path)
{
	return filestream_open(path, RETRO_VFS_FILE_ACCESS_READ, RETRO_VFS_FILE_ACCESS_HINT_NONE);
}

positional_file_t *positional_file_open(const char *path)
{
	const size_t len = strlen(path);
	positional_file_t *file;
	RFILE *stream = open_stream(path);
	int i;

	if (!stream)
		return NULL;
	file = (positional_file_t *)calloc(1, sizeof(*file) + len);
	if (file)
		file->size = filestream_get_size(stream);
	if (!file || file->size < 0)
	{
		free(file);
		filestream_close(stream);
		return NULL;
	}
	memcpy(file->path, path, len + 1);
	for (i = 0; i < MAX_HANDLES; i++)
		retro_atomic_int_init(&file->taken[i], 0);
	file->handles[0].stream = stream;
	file->handles[0].pos    = -1;
	return file;
}

void positional_file_close(positional_file_t *file)
{
	int i;
	if (!file)
		return;
	for (i = 0; i < MAX_HANDLES; i++)
		if (file->handles[i].stream)
			filestream_close(file->handles[i].stream);
	free(file);
}

int64_t positional_file_size(const positional_file_t *file)
{
	return file->size;
}

static size_t read_handle(const positional_file_t *file, file_handle_t *handle, uint64_t offset, void *dst, size_t len)
{
	int64_t got;
	if (!handle->stream)
	{
		handle->stream = open_stream(file->path);
		handle->pos    = 0;
		if (!handle->stream)
			return 0;
	}
	if (handle->pos != (int64_t)offset
			&& filestream_seek(handle->stream, (int64_t)offset, RETRO_VFS_SEEK_POSITION_START) != 0)
	{
		handle->pos = -1;
		return 0;
	}
	got         = filestream_read(handle->stream, dst, (int64_t)len);
	handle->pos = got == (int64_t)len ? (int64_t)offset + got : -1;
	return got > 0 ? (size_t)got : 0;
}

size_t positional_file_read(positional_file_t *file, uint64_t offset, void *dst, size_t len)
{
	file_handle_t extra;
	size_t got;
	int i;

	if (len == 0)
		return 0;
	for (i = 0; i < MAX_HANDLES; i++)
	{
		if (retro_atomic_exchange_int(&file->taken[i], 1) == 0)
		{
			got = read_handle(file, &file->handles[i], offset, dst, len);
			retro_atomic_store_release_int(&file->taken[i], 0);
			return got;
		}
	}
	/* More readers at once than there are handles to keep. */
	extra.stream = NULL;
	extra.pos    = -1;
	got = read_handle(file, &extra, offset, dst, len);
	if (extra.stream)
		filestream_close(extra.stream);
	return got;
}
