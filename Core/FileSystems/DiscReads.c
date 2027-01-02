#include <boolean.h>
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>

#include "Common/Thread/ThreadUtil.h"
#include "Core/FileSystems/DiscReads.h"

enum
{
	READS_MAX = 16              /* a power of two */
};

typedef struct
{
	block_device_t *device;
	u64 offset;                 /* or the first block */
	size_t len;                 /* or the count of them */
	bool blocks;
	u8 *out;
} disc_read_t;

static sthread_t *thread;
static int users;
/* Both only go up. The emulation thread adds reads, and the other one does them. */
static disc_read_t reads[READS_MAX];
static retro_atomic_int_t asked;
static retro_atomic_int_t finished;
static retro_atomic_int_t quit;
static retro_atomic_ptr_t bad;      /* a device that has an error to tell */
static retro_eventcount_t work_event;
static retro_eventcount_t done_event;

static u32 count_of(retro_atomic_int_t *count)
{
	return (u32)retro_atomic_load_acquire_int(count);
}

static bool has_work(u32 done)
{
	return count_of(&asked) != done || retro_atomic_load_acquire_int(&quit);
}

static void thread_main(void *arg)
{
	u32 done = count_of(&finished);

	(void)arg;
	SetCurrentThreadName("DiscReads");
	for (;;)
	{
		const disc_read_t *r;

		while (!has_work(done))
		{
			const int key = retro_eventcount_prepare_wait(&work_event);

			if (has_work(done))
				retro_eventcount_cancel_wait(&work_event);
			else
				retro_eventcount_commit_wait(&work_event, key);
		}
		/* What was asked for is done before it quits. */
		if (count_of(&asked) == done)
			return;
		r = &reads[done % READS_MAX];
		if (r->blocks)
			r->device->read_blocks(r->device, (u32)r->offset, (u32)r->len, r->out);
		else
			r->device->read_bytes(r->device, r->offset, r->len, r->out);
		if (r->device->error_to_tell)
			retro_atomic_store_release_ptr(&bad, r->device);
		retro_atomic_store_release_int(&finished, (int)++done);
		retro_eventcount_notify(&done_event);
	}
}

void disc_reads_open(void)
{
	if (users++)
		return;
	retro_atomic_int_init(&asked, 0);
	retro_atomic_int_init(&finished, 0);
	retro_atomic_int_init(&quit, 0);
	retro_atomic_store_release_ptr(&bad, NULL);
	if (!retro_eventcount_init(&work_event))
		return;
	if (retro_eventcount_init(&done_event))
	{
		thread = sthread_create(thread_main, NULL);
		if (thread)
			return;
		retro_eventcount_free(&done_event);
	}
	retro_eventcount_free(&work_event);
}

void disc_reads_close(void)
{
	disc_reads_finish();
	if (!users || --users || !thread)
		return;
	retro_atomic_store_release_int(&quit, 1);
	retro_eventcount_notify(&work_event);
	sthread_join(thread);
	thread = NULL;
	retro_eventcount_free(&work_event);
	retro_eventcount_free(&done_event);
}

static bool is_done(u32 read)
{
	return (int)(count_of(&finished) - read) >= 0;
}

/* What was wrong with a disc is told here, where the rest of the core runs. */
static void tell_error(void)
{
	block_device_t *device;

	if (!retro_atomic_load_acquire_ptr(&bad))
		return;
	device = (block_device_t *)retro_atomic_exchange_ptr(&bad, NULL);
	block_device_tell_error(device);
}

void disc_read_wait(u32 read)
{
	if (!read || !thread)
		return;
	while (!is_done(read))
	{
		const int key = retro_eventcount_prepare_wait(&done_event);

		if (is_done(read))
			retro_eventcount_cancel_wait(&done_event);
		else
			retro_eventcount_commit_wait(&done_event, key);
	}
	tell_error();
}

void disc_reads_finish(void)
{
	if (thread)
		disc_read_wait((u32)retro_atomic_load_relaxed_int(&asked));
}

/* Waking the thread takes longer than a small read, unless that had to wait for others. */
static bool is_worth_it(const block_device_t *device, size_t bytes)
{
	return thread && device->any_thread
		&& (bytes >= device->worth_a_thread || !is_done((u32)retro_atomic_load_relaxed_int(&asked)));
}

static u32 ask(block_device_t *device, u64 offset, size_t len, bool blocks, u8 *out)
{
	const u32 last = (u32)retro_atomic_load_relaxed_int(&asked);
	disc_read_t *r;

	if (last >= READS_MAX)
		disc_read_wait(last - READS_MAX + 1);
	r         = &reads[last % READS_MAX];
	r->device = device;
	r->offset = offset;
	r->len    = len;
	r->blocks = blocks;
	r->out    = out;
	retro_atomic_store_release_int(&asked, (int)(last + 1));
	retro_eventcount_notify(&work_event);
	return last + 1;
}

u32 disc_read_start(block_device_t *device, u64 offset, size_t len, u8 *out)
{
	if (is_worth_it(device, len))
		return ask(device, offset, len, false, out);
	block_device_read_bytes(device, offset, len, out);
	return 0;
}

u32 disc_read_start_blocks(block_device_t *device, u32 first, u32 count, u8 *out)
{
	if (is_worth_it(device, (size_t)count * BLOCK_DEVICE_SECTOR))
		return ask(device, first, count, true, out);
	block_device_read_blocks(device, first, count, out);
	return 0;
}
