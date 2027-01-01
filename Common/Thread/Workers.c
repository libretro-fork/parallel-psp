#include <stdlib.h>
#include <string.h>

#include <queues/mpsc_stack.h>
#include <retro_atomic.h>
#include <rthreads/retro_eventcount.h>
#include <rthreads/rthreads.h>
#include <rthreads/tpool.h>

#include "Common/CommonTypes.h"
#include "Common/Thread/Parking.h"
#include "Common/Thread/Workers.h"

#define MIN_FILE_THREADS 4
/* That can run at once with others helping. More are done by the thread that asks. */
#define MAX_LOOPS 16
#define MEMCPY_PIECE (512 * 1024)

/* A range that is being worked on. The jobs for it can get their turn long after it is done, so it
 * isn't on the stack. */
typedef struct
{
	retro_atomic_int_t users;   /* the one who asked and the jobs, 0 for unused */
	retro_atomic_int_t next;    /* piece to take */
	retro_atomic_int_t left;    /* pieces that aren't done */
	int pieces;
	int lower;
	int upper;
	range_work_t work;
	void *arg;
} loop_t;

/* A thread for one piece of work */
typedef struct
{
	mpsc_stack_node_t node;
	retro_atomic_int_t done;
	sthread_t *thread;
	work_t work;
	void *arg;
} alone_t;

static tpool_t *compute;
static tpool_t *files;
static int count;
static loop_t loops[MAX_LOOPS];
static retro_eventcount_t loop_done;
static mpsc_stack_t alone;

/* The threads that are done, or all */
static void join_alone(bool all)
{
	mpsc_stack_node_t *node = mpsc_stack_drain(&alone);

	while (node)
	{
		alone_t *a = (alone_t *)node;

		node = node->next;
		if (all || retro_atomic_load_acquire_int(&a->done))
		{
			sthread_join(a->thread);
			free(a);
		}
		else
			mpsc_stack_push(&alone, &a->node);
		/* Work can start more of them until the pools are gone. */
		if (all && !node)
			node = mpsc_stack_drain(&alone);
	}
}

void workers_start(int threads)
{
	int i;

	workers_stop();
	parking_init();
	mpsc_stack_init(&alone);
	if (threads < 1)
		threads = 1;
	if (!retro_eventcount_init(&loop_done))
		return;
	for (i = 0; i < MAX_LOOPS; i++)
		retro_atomic_int_init(&loops[i].users, 0);
	compute = tpool_create(threads);
	files   = tpool_create(threads > MIN_FILE_THREADS ? threads : MIN_FILE_THREADS);
	if (!compute)
		retro_eventcount_free(&loop_done);
	count = compute ? threads : 0;
}

void workers_stop(void)
{
	/* What a thread of its own does can need the others, and the other way around. */
	join_alone(true);
	if (files)
	{
		tpool_wait(files);
		tpool_destroy(files);
		files = NULL;
	}
	if (compute)
	{
		tpool_wait(compute);
		tpool_destroy(compute);
		compute = NULL;
		retro_eventcount_free(&loop_done);
	}
	join_alone(true);
	count = 0;
	parking_free();
}

int workers_count(void)
{
	return count;
}

void workers_compute(work_t work, void *arg)
{
	if (!compute || !tpool_add_work(compute, work, arg))
		work(arg);
}

void workers_wait_for_files(work_t work, void *arg)
{
	if (!files || !tpool_add_work(files, work, arg))
		work(arg);
}

static void alone_main(void *arg)
{
	alone_t *a = (alone_t *)arg;

	a->work(a->arg);
	retro_atomic_store_release_int(&a->done, 1);
}

void workers_run_alone(work_t work, void *arg)
{
	alone_t *a = (alone_t *)malloc(sizeof(*a));

	join_alone(false);
	if (a)
	{
		retro_atomic_int_init(&a->done, 0);
		a->work   = work;
		a->arg    = arg;
		a->thread = sthread_create(alone_main, a);
		if (a->thread)
		{
			mpsc_stack_push(&alone, &a->node);
			return;
		}
		free(a);
	}
	work(arg);
}

/* Until there is nothing left to take */
static void do_pieces(loop_t *loop)
{
	int piece;

	while ((piece = retro_atomic_fetch_add_int(&loop->next, 1)) < loop->pieces)
	{
		const s64 size  = loop->upper - loop->lower;
		const int lower = loop->lower + (int)(size * piece / loop->pieces);
		const int upper = loop->lower + (int)(size * (piece + 1) / loop->pieces);

		loop->work(loop->arg, lower, upper);
		if (retro_atomic_fetch_sub_int(&loop->left, 1) == 1)
			retro_eventcount_notify(&loop_done);
	}
}

static void loop_job(void *arg)
{
	loop_t *loop = (loop_t *)arg;

	do_pieces(loop);
	retro_atomic_fetch_sub_int(&loop->users, 1);
}

static loop_t *get_loop(int users)
{
	int i;

	for (i = 0; i < MAX_LOOPS; i++)
		if (retro_atomic_load_relaxed_int(&loops[i].users) == 0 && retro_atomic_cas_int(&loops[i].users, 0, users))
			return &loops[i];
	return NULL;
}

void parallel_range(range_work_t work, void *arg, int lower, int upper, int min_size)
{
	const int size = upper - lower;
	int pieces     = size / (min_size < 1 ? 1 : min_size);
	loop_t *loop;
	int i;

	if (size <= 0)
		return;
	if (pieces > count)
		pieces = count;
	loop = pieces > 1 ? get_loop(pieces) : NULL;
	if (!loop)
	{
		work(arg, lower, upper);
		return;
	}

	loop->pieces = pieces;
	loop->lower  = lower;
	loop->upper  = upper;
	loop->work   = work;
	loop->arg    = arg;
	retro_atomic_store_relaxed_int(&loop->left, pieces);
	retro_atomic_store_release_int(&loop->next, 0);
	for (i = 1; i < pieces; i++)
		if (!tpool_add_work(compute, loop_job, loop))
			retro_atomic_fetch_sub_int(&loop->users, 1);
	do_pieces(loop);
	while (retro_atomic_load_acquire_int(&loop->left) != 0)
	{
		const int key = retro_eventcount_prepare_wait(&loop_done);

		if (retro_atomic_load_acquire_int(&loop->left) == 0)
			retro_eventcount_cancel_wait(&loop_done);
		else
			retro_eventcount_commit_wait(&loop_done, key);
	}
	retro_atomic_fetch_sub_int(&loop->users, 1);
}

typedef struct
{
	u8 *dst;
	const u8 *src;
	size_t size;
} copy_t;

static void copy_piece(void *arg, int lower, int upper)
{
	const copy_t *copy = (const copy_t *)arg;
	const size_t start = (size_t)lower * MEMCPY_PIECE;
	const size_t end   = (size_t)upper * MEMCPY_PIECE;

	memcpy(copy->dst + start, copy->src + start, (end < copy->size ? end : copy->size) - start);
}

void parallel_memcpy(void *dst, const void *src, size_t size)
{
	copy_t copy;

	copy.dst  = (u8 *)dst;
	copy.src  = (const u8 *)src;
	copy.size = size;
	if (size > 0)
		parallel_range(copy_piece, &copy, 0, (int)((size + MEMCPY_PIECE - 1) / MEMCPY_PIECE), 1);
}
