/* Copyright (c) 2015- PPSSPP Project.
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

#include <retro_atomic.h>
#include <rthreads/rthreads.h>
#include <rthreads/retro_eventcount.h>

#include "Common/LogC.h"
#include "Common/Thread/ThreadUtil.h"
#include "Core/FileLoaders/FileLoader.h"

#define CACHE_BLOCK_SHIFT   16
#define CACHE_BLOCK_SIZE    (1 << CACHE_BLOCK_SHIFT)
#define MAX_BLOCKS_PER_READ 16
#define BLOCK_READAHEAD     4
#define NO_BLOCK            0xFFFFFFFFU

/* One reader, and one worker that does all reading of the backend. */
typedef struct {
	file_loader_t base;
	file_loader_t *backend;
	uint8_t *cache;
	uint32_t block_count;

	/* One per block. Only the worker writes the cache and sets these, after the data. */
	retro_atomic_int_t *blocks;
	/* Worker only. */
	uint32_t ahead_remaining;
	retro_atomic_int_t all_loaded;

	/* One request in flight at a time: the reader fills these two, publishes req_seq, and
	 * waits for done_seq. */
	int64_t req_pos;
	size_t req_bytes;
	int req_seq_local;
	retro_atomic_int_t req_seq;
	retro_atomic_int_t done_seq;
	/* Block to read ahead from next, or -1. Reading ahead starts with the first one posted. */
	retro_atomic_int_t ahead_block;
	retro_atomic_int_t quit;
	retro_eventcount_t wake;  /* the worker waits on it */
	retro_eventcount_t done;  /* and the reader on this */
	sthread_t *worker;
} ram_loader_t;

#define BLOCK_READY(loader, block) (retro_atomic_load_acquire_int(&(loader)->blocks[block]) != 0)

static size_t read_cached(const ram_loader_t *loader, int64_t pos, void *data, size_t bytes)
{
	const uint32_t first = (uint32_t)(pos >> CACHE_BLOCK_SHIFT);
	const uint32_t last  = (uint32_t)((pos + (int64_t)bytes - 1) >> CACHE_BLOCK_SHIFT);
	uint32_t ready       = first;
	while (ready <= last && BLOCK_READY(loader, ready))
		ready++;
	if (ready == first)
		return 0;
	if (ready <= last)
		bytes = (size_t)(((int64_t)ready << CACHE_BLOCK_SHIFT) - pos);
	memcpy(data, loader->cache + (size_t)pos, bytes);
	return bytes;
}

static void request_block(ram_loader_t *loader, int64_t pos, size_t bytes)
{
	const int seq     = (int)((unsigned)loader->req_seq_local + 1);
	loader->req_pos   = pos;
	loader->req_bytes = bytes;
	loader->req_seq_local = seq;
	retro_atomic_store_release_int(&loader->req_seq, seq);
	retro_eventcount_notify(&loader->wake);
	while (retro_atomic_load_acquire_int(&loader->done_seq) != seq)
	{
		const int key = retro_eventcount_prepare_wait(&loader->done);
		if (retro_atomic_load_acquire_int(&loader->done_seq) == seq)
		{
			retro_eventcount_cancel_wait(&loader->done);
			break;
		}
		retro_eventcount_commit_wait(&loader->done, key);
	}
}

static size_t ram_read(file_loader_t *base, int64_t pos, void *data, size_t bytes)
{
	ram_loader_t *loader = (ram_loader_t *)base;
	size_t done          = 0;

	if (pos < 0 || pos >= base->size)
		return 0;
	if ((uint64_t)bytes > (uint64_t)(base->size - pos))
		bytes = (size_t)(base->size - pos);

	while (done < bytes)
	{
		size_t got = read_cached(loader, pos + done, (uint8_t *)data + done, bytes - done);
		if (got == 0)
		{
			request_block(loader, pos + done, bytes - done);
			got = read_cached(loader, pos + done, (uint8_t *)data + done, bytes - done);
			/* We can't read any more. */
			if (got == 0)
				break;
		}
		done += got;
	}

	if (!retro_atomic_load_acquire_int(&loader->all_loaded))
	{
		retro_atomic_store_release_int(&loader->ahead_block, (int)((pos + (int64_t)done) >> CACHE_BLOCK_SHIFT));
		retro_eventcount_notify(&loader->wake);
	}
	return done;
}

/* How many blocks it loaded. */
static uint32_t load_blocks(ram_loader_t *loader, uint32_t first, uint32_t last)
{
	const int64_t file_pos = (int64_t)first << CACHE_BLOCK_SHIFT;
	uint32_t count         = 0;
	uint32_t loaded;
	uint32_t i;
	size_t bytes;

	if (last >= loader->block_count)
		last = loader->block_count - 1;
	/* Stop at the first loaded block: the reader may be copying it, so it is never rewritten. */
	while (first + count <= last && count < MAX_BLOCKS_PER_READ && !BLOCK_READY(loader, first + count))
		count++;
	if (count == 0)
		return 0;

	bytes = file_loader_read(loader->backend, file_pos, loader->cache + (size_t)file_pos, (size_t)count << CACHE_BLOCK_SHIFT);

	/* A block that wasn't read in full is not marked, except the last one of the file. The
	 * cache has room for all of that one, and what is past the end is never read back. */
	loaded = (uint32_t)(bytes >> CACHE_BLOCK_SHIFT);
	if ((bytes & (CACHE_BLOCK_SIZE - 1)) != 0 && file_pos + (int64_t)bytes == loader->base.size)
		loaded++;

	for (i = 0; i < loaded; i++)
		retro_atomic_store_release_int(&loader->blocks[first + i], 1);
	loader->ahead_remaining -= loaded;
	if (loader->ahead_remaining == 0)
		retro_atomic_store_release_int(&loader->all_loaded, 1);
	return loaded;
}

static uint32_t next_missing_block(const ram_loader_t *loader, uint32_t i)
{
	for (; i < loader->block_count; i++)
		if (!BLOCK_READY(loader, i))
			return i;
	return NO_BLOCK;
}

static void ram_worker(void *userdata)
{
	ram_loader_t *loader = (ram_loader_t *)userdata;
	bool reading_ahead   = false;
	int done             = 0;

	SetCurrentThreadName("FileLoaderReadAhead");
	while (!retro_atomic_load_acquire_int(&loader->quit))
	{
		const int seq = retro_atomic_load_acquire_int(&loader->req_seq);
		int ahead, key;
		if (seq != done)
		{
			load_blocks(loader, (uint32_t)(loader->req_pos >> CACHE_BLOCK_SHIFT),
				(uint32_t)((loader->req_pos + (int64_t)loader->req_bytes - 1) >> CACHE_BLOCK_SHIFT));
			done = seq;
			retro_atomic_store_release_int(&loader->done_seq, seq);
			retro_eventcount_notify(&loader->done);
			continue;
		}

		/* If a read posted a position, go forward from there, otherwise from the start. */
		ahead = retro_atomic_exchange_int(&loader->ahead_block, -1);
		if (ahead >= 0)
			reading_ahead = true;
		if (reading_ahead && loader->ahead_remaining != 0)
		{
			const uint32_t first = next_missing_block(loader, ahead >= 0 ? (uint32_t)ahead : 0);
			/* A failed read stops reading ahead rather than retrying it in a loop. */
			if (first != NO_BLOCK && load_blocks(loader, first, first + BLOCK_READAHEAD - 1) != 0)
				continue;
		}

		/* Done until the next read posts a position. */
		reading_ahead = false;
		key           = retro_eventcount_prepare_wait(&loader->wake);
		if (retro_atomic_load_acquire_int(&loader->quit)
				|| retro_atomic_load_acquire_int(&loader->req_seq) != done
				|| retro_atomic_load_acquire_int(&loader->ahead_block) >= 0)
			retro_eventcount_cancel_wait(&loader->wake);
		else
			retro_eventcount_commit_wait(&loader->wake, key);
	}
}

static void ram_free(ram_loader_t *loader)
{
	retro_eventcount_free(&loader->wake);
	retro_eventcount_free(&loader->done);
	free(loader->cache);
	free(loader);
}

static void ram_close(file_loader_t *base)
{
	ram_loader_t *loader = (ram_loader_t *)base;
	retro_atomic_store_release_int(&loader->quit, 1);
	retro_eventcount_notify(&loader->wake);
	/* Waits out any backend read in progress. */
	sthread_join(loader->worker);
	file_loader_close(loader->backend);
	ram_free(loader);
}

file_loader_t *ram_file_loader_open(file_loader_t *backend)
{
	const uint32_t count = (uint32_t)((backend->size + CACHE_BLOCK_SIZE - 1) >> CACHE_BLOCK_SHIFT);
	const uint64_t bytes = (uint64_t)count << CACHE_BLOCK_SHIFT;
	ram_loader_t *loader;
	uint32_t i;

	if (count == 0)
		return backend;
	loader = (ram_loader_t *)calloc(1, sizeof(*loader) + count * sizeof(retro_atomic_int_t));
	if (!loader)
		return backend;
	/* Room for all of the last block. */
	if (bytes == (size_t)bytes)
		loader->cache = (uint8_t *)malloc((size_t)bytes);

	loader->base        = *backend;
	loader->base.read   = ram_read;
	loader->base.close  = ram_close;
	loader->backend     = backend;
	loader->block_count = loader->ahead_remaining = count;
	loader->blocks      = (retro_atomic_int_t *)(loader + 1);
	for (i = 0; i < count; i++)
		retro_atomic_int_init(&loader->blocks[i], 0);
	retro_atomic_int_init(&loader->all_loaded, 0);
	retro_atomic_int_init(&loader->req_seq, 0);
	retro_atomic_int_init(&loader->done_seq, 0);
	retro_atomic_int_init(&loader->ahead_block, -1);
	retro_atomic_int_init(&loader->quit, 0);
	if (loader->cache && retro_eventcount_init(&loader->wake) && retro_eventcount_init(&loader->done))
		loader->worker = sthread_create(ram_worker, loader);
	if (!loader->worker)
	{
		ERROR_LOG(LOG_IO, "Failed to allocate cache for Cache full ISO in RAM! Will fall back to regular reads.");
		ram_free(loader);
		return backend;
	}
	return &loader->base;
}
