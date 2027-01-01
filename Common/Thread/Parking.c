/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The eventcounts are there as long as the workers, by the address, so that what is waited for never has one of its own. Who
 * notifies only looks at the address once it has published, never at what is there: who waits may free it the moment that it is
 * done. They are shared: a wake may be for somebody else. */

#include <retro_posix_source.h>

#include <stdint.h>

#include <rthreads/retro_eventcount.h>

#include "Common/Thread/Parking.h"

#define SPACES 64

static retro_eventcount_t spaces[SPACES];

void parking_init(void)
{
	int i;

	for (i = 0; i < SPACES; i++)
		retro_eventcount_init(&spaces[i]);
}

void parking_free(void)
{
	int i;

	for (i = 0; i < SPACES; i++)
		retro_eventcount_free(&spaces[i]);
}

static retro_eventcount_t *find_space(const void *address)
{
	uintptr_t h = (uintptr_t)address;

	h ^= h >> 17;
	h *= (uintptr_t)0x9E3779B97F4A7C15ULL;
	h ^= h >> 29;
	return &spaces[h & (SPACES - 1)];
}

void parking_notify(const void *address)
{
	retro_eventcount_notify(find_space(address));
}

void parking_wait(const void *address, parking_done_t done, void *arg)
{
	retro_eventcount_t *space = find_space(address);

	while (!done(arg))
	{
		const int key = retro_eventcount_prepare_wait(space);

		if (done(arg))
		{
			retro_eventcount_cancel_wait(space);
			return;
		}
		retro_eventcount_commit_wait(space, key);
	}
}

static bool is_zero(void *value)
{
	return retro_atomic_load_acquire_int((retro_atomic_int_t *)value) == 0;
}

void parking_wait_for_zero(retro_atomic_int_t *value)
{
	parking_wait(value, is_zero, value);
}
