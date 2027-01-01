#include <stdio.h>
#include <string.h>

#include <rthreads/rthreads.h>

#include "Common/Thread/Parking.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/Thread/Workers.h"

#include "unittest/UnitTest.h"

#define COPY_SIZE 5000000

typedef struct range_test
{
	retro_atomic_int_t hits[1000];
	retro_atomic_int_t smallest;
	struct range_test *inner;  /* another loop inside of every piece */
} range_test_t;

static void CountRange(void *arg, int lower, int upper)
{
	range_test_t *test = (range_test_t *)arg;
	int i, smallest;

	for (i = lower; i < upper; i++)
		retro_atomic_fetch_add_int(&test->hits[i], 1);
	smallest = retro_atomic_load_relaxed_int(&test->smallest);
	while (upper - lower < smallest && !retro_atomic_cas_int(&test->smallest, smallest, upper - lower))
		smallest = retro_atomic_load_relaxed_int(&test->smallest);
	if (test->inner)
		parallel_range(CountRange, test->inner, 0, 1000, 10);
}

/* Everything in the range exactly once, in pieces that aren't too small. */
static bool TestParallelRange(void)
{
	static range_test_t test, inner;
	int round;

	for (round = 0; round < 3000; round++)
	{
		const int lower = round % 7;
		const int upper = lower + round * 37 % 990;
		const int minSize = 1 + round % 50;
		int i;

		memset(&test, 0, sizeof(test));
		retro_atomic_int_init(&test.smallest, 100000);
		if (round % 100 == 0)
		{
			memset(&inner, 0, sizeof(inner));
			retro_atomic_int_init(&inner.smallest, 100000);
			test.inner = &inner;
		}
		parallel_range(CountRange, &test, lower, upper, minSize);
		for (i = 0; i < 1000; i++)
		{
			EXPECT_EQ_INT(retro_atomic_load_relaxed_int(&test.hits[i]), i >= lower && i < upper);
			if (test.inner && upper > lower)
				EXPECT_TRUE(retro_atomic_load_relaxed_int(&inner.hits[i]) == retro_atomic_load_relaxed_int(&inner.hits[0]) && retro_atomic_load_relaxed_int(&inner.hits[i]) > 0);
		}
		if (upper - lower >= minSize)
			EXPECT_TRUE(retro_atomic_load_relaxed_int(&test.smallest) >= minSize);
	}
	return true;
}

static bool TestParallelMemcpy(void)
{
	static const size_t sizes[] = { 0, 1, 524287, 524288, 524289, COPY_SIZE };
	uint8_t *src = (uint8_t *)test_alloc(COPY_SIZE + 1), *dst = (uint8_t *)test_alloc(COPY_SIZE + 1);
	size_t i;
	int s;

	for (i = 0; i < COPY_SIZE + 1; i++)
		src[i] = (uint8_t)(i * 7 + (i >> 9));
	for (s = 0; s < 6; s++)
	{
		const size_t size = sizes[s];
		memset(dst, 0xEE, COPY_SIZE + 1);
		parallel_memcpy(dst, src, size);
		EXPECT_TRUE(memcmp(dst, src, size) == 0);
		EXPECT_EQ_INT(dst[size], 0xEE);
	}
	free(src);
	free(dst);
	return true;
}

#define THREAD_COUNT 9
#define ITERATIONS 40000

typedef struct work_test
{
	retro_atomic_int_t done;
	retro_atomic_int_t *total;
} work_test_t;

static void DoWork(void *arg)
{
	work_test_t *test = (work_test_t *)arg;
	retro_atomic_fetch_add_int(test->total, 1);
	retro_atomic_store_release_int(&test->done, 1);
	parking_notify(test);
}

static bool WorkIsDone(void *arg)
{
	return retro_atomic_load_acquire_int(&((work_test_t *)arg)->done) != 0;
}

static void WorkProducer(void *arg)
{
	int i;

	for (i = 0; i < ITERATIONS; i++)
	{
		work_test_t test;
		retro_atomic_int_init(&test.done, 0);
		test.total = (retro_atomic_int_t *)arg;
		if (i & 1)
			workers_compute(DoWork, &test);
		else
			workers_wait_for_files(DoWork, &test);
		parking_wait(&test, WorkIsDone, &test);
	}
}

static bool TestManyProducers(void)
{
	static retro_atomic_int_t total;
	sthread_t *threads[THREAD_COUNT];
	int i;

	retro_atomic_int_init(&total, 0);
	for (i = 0; i < THREAD_COUNT; i++)
	{
		threads[i] = sthread_create(WorkProducer, &total);
		EXPECT_TRUE(threads[i]);
	}
	for (i = 0; i < THREAD_COUNT; i++)
	{
		sthread_join(threads[i]);
	}
	EXPECT_EQ_INT(retro_atomic_load_acquire_int(&total), THREAD_COUNT * ITERATIONS);
	return true;
}

static void AddOne(void *arg)
{
	retro_atomic_fetch_add_int((retro_atomic_int_t *)arg, 1);
}

static void AddFromAlone(void *arg)
{
	workers_compute(AddOne, arg);
	workers_wait_for_files(AddOne, arg);
}

/* Everything that was handed in is done by the time they have stopped. */
static bool TestStop(void)
{
	static retro_atomic_int_t total;
	int round;

	for (round = 0; round < 20; round++)
	{
		int i;

		retro_atomic_int_init(&total, 0);
		workers_start(4);
		EXPECT_EQ_INT(workers_count(), 4);
		for (i = 0; i < 2000; i++)
		{
			workers_compute(AddOne, &total);
			workers_wait_for_files(AddOne, &total);
		}
		for (i = 0; i < 10; i++)
			workers_run_alone(AddFromAlone, &total);
		workers_stop();
		EXPECT_EQ_INT(retro_atomic_load_acquire_int(&total), 4020);
	}
	/* Without them, it is done right here. */
	EXPECT_EQ_INT(workers_count(), 0);
	workers_compute(AddOne, &total);
	workers_wait_for_files(AddOne, &total);
	EXPECT_EQ_INT(retro_atomic_load_acquire_int(&total), 4022);
	return TestParallelMemcpy();
}

bool TestThreadManager(void)
{
	bool loopOk, workOk;

	workers_start(8);

	loopOk = TestParallelRange() && TestParallelMemcpy();
	workOk = TestManyProducers();
	workers_stop();
	return loopOk && workOk && TestStop();
}
