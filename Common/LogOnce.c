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

#include <stdint.h>

#include <retro_atomic.h>

#include "Common/LogOnce.h"

/* Keeps track of log identifiers.  Since they're always constants, a pointer is okay.
 * Fixed open-addressed table: slots are claimed with CAS and never freed. */
#define LOG_N_TIMES_SLOTS 1024

typedef struct
{
	retro_atomic_ptr_t key;
	retro_atomic_int_t count;
} slot_t;

static slot_t slots[LOG_N_TIMES_SLOTS];

static slot_t *find_slot(const char *identifier)
{
	uint32_t h = (uint32_t)((uintptr_t)identifier >> 2);
	int probe;

	h ^= h >> 13;
	h *= 0x9E3779B9u;
	h ^= h >> 16;
	for (probe = 0; probe < LOG_N_TIMES_SLOTS; probe++)
	{
		slot_t *slot = &slots[(h + probe) & (LOG_N_TIMES_SLOTS - 1)];
		void *key    = retro_atomic_load_acquire_ptr(&slot->key);

		if (key == identifier)
			return slot;
		if (!key)
		{
			if (retro_atomic_cas_ptr(&slot->key, NULL, (void *)identifier))
				return slot;
			/* Another thread was first, maybe with the same one. */
			if (retro_atomic_load_acquire_ptr(&slot->key) == identifier)
				return slot;
		}
	}
	return NULL;
}

bool should_log_n_times(const char *identifier, int n)
{
	slot_t *slot = find_slot(identifier);

	while (slot)
	{
		const int count = retro_atomic_load_relaxed_int(&slot->count);

		if (count >= n)
			return false;
		if (retro_atomic_cas_int(&slot->count, count, count + 1))
			return true;
	}
	return false;
}

void log_n_times_reset(void)
{
	int i;

	for (i = 0; i < LOG_N_TIMES_SLOTS; i++)
		retro_atomic_store_relaxed_int(&slots[i].count, 0);
}
