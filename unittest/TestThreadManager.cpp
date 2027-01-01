#include <vector>
#include <cstdio>
#include <cstring>

#include "Common/Log.h"
#include "Common/Thread/Parking.h"
#include "Common/Thread/ThreadUtil.h"
#include "Common/Thread/Workers.h"

#include "UnitTest.h"
#include "Thread.h"

struct RangeTest {
	retro_atomic_int_t hits[1000];
	retro_atomic_int_t smallest;
	RangeTest *inner;  // another loop inside of every piece
};

static void CountRange(void *arg, int lower, int upper) {
	RangeTest *test = (RangeTest *)arg;
	for (int i = lower; i < upper; i++)
		retro_atomic_fetch_add_int(&test->hits[i], 1);
	int smallest = retro_atomic_load_relaxed_int(&test->smallest);
	while (upper - lower < smallest && !retro_atomic_cas_int(&test->smallest, smallest, upper - lower))
		smallest = retro_atomic_load_relaxed_int(&test->smallest);
	if (test->inner)
		parallel_range(CountRange, test->inner, 0, 1000, 10);
}

// Everything in the range exactly once, in pieces that aren't too small.
static bool TestParallelRange() {
	static RangeTest test, inner;
	for (int round = 0; round < 3000; round++) {
		const int lower = round % 7;
		const int upper = lower + round * 37 % 990;
		const int minSize = 1 + round % 50;
		memset(&test, 0, sizeof(test));
		retro_atomic_int_init(&test.smallest, 100000);
		if (round % 100 == 0) {
			memset(&inner, 0, sizeof(inner));
			retro_atomic_int_init(&inner.smallest, 100000);
			test.inner = &inner;
		}
		parallel_range(CountRange, &test, lower, upper, minSize);
		for (int i = 0; i < 1000; i++) {
			EXPECT_EQ_INT(retro_atomic_load_relaxed_int(&test.hits[i]), i >= lower && i < upper);
			if (test.inner && upper > lower)
				EXPECT_TRUE(retro_atomic_load_relaxed_int(&inner.hits[i]) == retro_atomic_load_relaxed_int(&inner.hits[0]) && retro_atomic_load_relaxed_int(&inner.hits[i]) > 0);
		}
		if (upper - lower >= minSize)
			EXPECT_TRUE(retro_atomic_load_relaxed_int(&test.smallest) >= minSize);
	}
	return true;
}

static bool TestParallelMemcpy() {
	std::vector<uint8_t> src(5000001), dst;
	for (size_t i = 0; i < src.size(); i++)
		src[i] = (uint8_t)(i * 7 + (i >> 9));
	for (size_t size : { (size_t)0, (size_t)1, (size_t)524287, (size_t)524288, (size_t)524289, (size_t)5000000 }) {
		dst.assign(src.size(), 0xEE);
		parallel_memcpy(dst.data(), src.data(), size);
		EXPECT_TRUE(memcmp(dst.data(), src.data(), size) == 0);
		EXPECT_EQ_INT(dst[size], 0xEE);
	}
	return true;
}

static const int THREAD_COUNT = 9;
static const int ITERATIONS = 40000;

struct WorkTest {
	retro_atomic_int_t done;
	retro_atomic_int_t *total;
};

static void DoWork(void *arg) {
	WorkTest *test = (WorkTest *)arg;
	retro_atomic_fetch_add_int(test->total, 1);
	retro_atomic_store_release_int(&test->done, 1);
	parking_notify(test);
}

static bool WorkIsDone(void *arg) {
	return retro_atomic_load_acquire_int(&((WorkTest *)arg)->done) != 0;
}

static void WorkProducer(retro_atomic_int_t *total) {
	for (int i = 0; i < ITERATIONS; i++) {
		WorkTest test;
		retro_atomic_int_init(&test.done, 0);
		test.total = total;
		if (i & 1)
			workers_compute(DoWork, &test);
		else
			workers_wait_for_files(DoWork, &test);
		parking_wait(&test, WorkIsDone, &test);
	}
}

static bool TestManyProducers() {
	static retro_atomic_int_t total;
	retro_atomic_int_init(&total, 0);
	std::vector<Thread> threads;
	for (int i = 0; i < THREAD_COUNT; i++) {
		threads.push_back(Thread([] { WorkProducer(&total); }));
	}
	for (auto &t : threads) {
		t.join();
	}
	EXPECT_EQ_INT(retro_atomic_load_acquire_int(&total), THREAD_COUNT * ITERATIONS);
	return true;
}

static void AddOne(void *arg) {
	retro_atomic_fetch_add_int((retro_atomic_int_t *)arg, 1);
}

static void AddFromAlone(void *arg) {
	workers_compute(AddOne, arg);
	workers_wait_for_files(AddOne, arg);
}

// Everything that was handed in is done by the time they have stopped.
static bool TestStop() {
	static retro_atomic_int_t total;
	for (int round = 0; round < 20; round++) {
		retro_atomic_int_init(&total, 0);
		workers_start(4);
		EXPECT_EQ_INT(workers_count(), 4);
		for (int i = 0; i < 2000; i++) {
			workers_compute(AddOne, &total);
			workers_wait_for_files(AddOne, &total);
		}
		for (int i = 0; i < 10; i++)
			workers_run_alone(AddFromAlone, &total);
		workers_stop();
		EXPECT_EQ_INT(retro_atomic_load_acquire_int(&total), 4020);
	}
	// Without them, it is done right here.
	EXPECT_EQ_INT(workers_count(), 0);
	workers_compute(AddOne, &total);
	workers_wait_for_files(AddOne, &total);
	EXPECT_EQ_INT(retro_atomic_load_acquire_int(&total), 4022);
	return TestParallelMemcpy();
}

bool TestThreadManager() {
	workers_start(8);

	const bool loopOk = TestParallelRange() && TestParallelMemcpy();
	const bool workOk = TestManyProducers();
	workers_stop();
	return loopOk && workOk && TestStop();
}
