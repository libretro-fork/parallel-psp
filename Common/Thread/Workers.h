#pragma once

#include <stddef.h>

#include <boolean.h>

#ifdef __cplusplus
extern "C" {
#endif

/* The threads that work is handed to, on libretro-common's tpool. Some are for computing, as many as
 * the CPU has, and some for work that waits for files, so that neither holds up the other.
 * Without them, or without memory, work is done right here. */

typedef void (*work_t)(void *arg);
/* lower up to but not including upper */
typedef void (*range_work_t)(void *arg, int lower, int upper);

void workers_start(int threads);
/* Finishes all work first. */
void workers_stop(void);
/* The ones for computing */
int workers_count(void);

void workers_compute(work_t work, void *arg);
void workers_wait_for_files(work_t work, void *arg);
/* On a thread of its own, for what other work waits for. */
void workers_run_alone(work_t work, void *arg);

/* Splits a range in pieces of at least min_size. This thread does its share, or all of it if the others
 * have no time. */
void parallel_range(range_work_t work, void *arg, int lower, int upper, int min_size);
/* The two must not overlap. */
void parallel_memcpy(void *dst, const void *src, size_t size);

#ifdef __cplusplus
}
#endif
