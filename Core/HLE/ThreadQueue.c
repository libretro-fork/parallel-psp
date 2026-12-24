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

#include <compat/intrinsics.h>

#include "Common/LogC.h"
#include "Core/HLE/ThreadQueue.h"

static u32 clamp_priority(u32 priority)
{
	return priority < THREAD_QUEUE_LEVELS ? priority : THREAD_QUEUE_LEVELS - 1;
}

static void update_used(thread_queue_t *q, u32 priority)
{
	const thread_queue_level_t *level = &q->levels[priority];
	const u32 bit                     = 1u << (priority & 31);

	if (level->first != level->end)
		q->used[priority >> 5] |= bit;
	else
		q->used[priority >> 5] &= ~bit;
}

/* THREAD_QUEUE_LEVELS if all are empty. */
static u32 best_level(const thread_queue_t *q)
{
	u32 i;

	for (i = 0; i < THREAD_QUEUE_LEVELS / 32; i++)
	{
		if (q->used[i] != 0)
			return i * 32 + compat_ctz(q->used[i]);
	}
	return THREAD_QUEUE_LEVELS;
}

/* False if there is no memory for it. */
static bool set_capacity(thread_queue_t *q, u32 priority, int capacity)
{
	thread_queue_level_t *level = &q->levels[priority];
	SceUID *data;

	if (capacity <= THREAD_QUEUE_ROOM)
		data = q->room[priority];
	else
	{
		SceUID *old = level->data != q->room[priority] ? level->data : NULL;

		data = (SceUID *)realloc(old, capacity * sizeof(*data));
		if (!data)
			return false;
		if (!old && level->data)
			memcpy(data, level->data, level->capacity * sizeof(*data));
	}
	level->data     = data;
	level->capacity = capacity;
	return true;
}

/* Moves or allocates as necessary to maintain free space on both sides. */
static void rebalance(thread_queue_t *q, u32 priority)
{
	thread_queue_level_t *level = &q->levels[priority];
	const int size              = level->end - level->first;
	int first;

	/* Basically full.  Time for a larger queue? */
	if (size >= level->capacity - 2)
		set_capacity(q, priority, level->capacity * 2);

	/* If we center all the items, it should start here. */
	first = (level->capacity - size) / 2;
	if (first != level->first)
	{
		memmove(&level->data[first], &level->data[level->first], size * sizeof(*level->data));
		level->first = first;
		level->end   = first + size;
	}
}

void thread_queue_clear(thread_queue_t *q)
{
	int i;

	for (i = 0; i < THREAD_QUEUE_LEVELS; i++)
	{
		if (q->levels[i].data != q->room[i])
			free(q->levels[i].data);
	}
	memset(q->levels, 0, sizeof(q->levels));
	memset(q->used, 0, sizeof(q->used));
}

void thread_queue_prepare(thread_queue_t *q, u32 priority)
{
	thread_queue_level_t *level = &q->levels[clamp_priority(priority)];

	if (level->data)
		return;
	level->data     = q->room[clamp_priority(priority)];
	level->capacity = THREAD_QUEUE_ROOM;
	/* Start smack in the middle so it can move both directions. */
	level->first    = THREAD_QUEUE_ROOM / 2;
	level->end      = THREAD_QUEUE_ROOM / 2;
}

SceUID thread_queue_peek(const thread_queue_t *q)
{
	const u32 best = best_level(q);

	return best < THREAD_QUEUE_LEVELS ? q->levels[best].data[q->levels[best].first] : 0;
}

SceUID thread_queue_pop_better(thread_queue_t *q, u32 priority)
{
	const u32 best = best_level(q);
	SceUID thread;

	if (best >= priority || best >= THREAD_QUEUE_LEVELS)
		return 0;
	thread = q->levels[best].data[q->levels[best].first++];
	update_used(q, best);
	return thread;
}

SceUID thread_queue_pop(thread_queue_t *q)
{
	return thread_queue_pop_better(q, THREAD_QUEUE_LEVELS);
}

void thread_queue_push_front(thread_queue_t *q, u32 priority, SceUID thread)
{
	thread_queue_level_t *level;

	priority = clamp_priority(priority);
	level    = &q->levels[priority];
	thread_queue_prepare(q, priority);
	level->data[--level->first] = thread;
	/* If we ran out of room toward the front, add more room for next time. */
	if (level->first == 0)
		rebalance(q, priority);
	update_used(q, priority);
}

void thread_queue_push_back(thread_queue_t *q, u32 priority, SceUID thread)
{
	thread_queue_level_t *level;

	priority = clamp_priority(priority);
	level    = &q->levels[priority];
	thread_queue_prepare(q, priority);
	level->data[level->end++] = thread;
	if (level->end == level->capacity)
		rebalance(q, priority);
	update_used(q, priority);
}

void thread_queue_remove(thread_queue_t *q, u32 priority, SceUID thread)
{
	thread_queue_level_t *level;
	int i;

	priority = clamp_priority(priority);
	level    = &q->levels[priority];
	for (i = level->first; i < level->end; i++)
	{
		if (level->data[i] == thread)
		{
			level->end--;
			memmove(&level->data[i], &level->data[i + 1], (level->end - i) * sizeof(*level->data));
			update_used(q, priority);
			return;
		}
	}
}

void thread_queue_rotate(thread_queue_t *q, u32 priority)
{
	thread_queue_level_t *level;

	priority = clamp_priority(priority);
	level    = &q->levels[priority];
	if (level->end - level->first > 1)
	{
		const SceUID thread = level->data[level->first++];

		thread_queue_push_back(q, priority, thread);
	}
}

bool thread_queue_is_empty(const thread_queue_t *q, u32 priority)
{
	const thread_queue_level_t *level = &q->levels[clamp_priority(priority)];

	return level->first == level->end;
}

void thread_queue_do_state(PointerWrap *p, thread_queue_t *q)
{
	int levels = THREAD_QUEUE_LEVELS;
	int i;

	if (!state_section(p, "ThreadQueueList", 1, 1))
		return;
	STATE_DO(p, levels);
	if (levels != THREAD_QUEUE_LEVELS)
	{
		state_fail(p);
		ERROR_LOG(LOG_sceKernel, "Savestate loading error: invalid data");
		return;
	}

	if (state_loading(p))
		thread_queue_clear(q);

	for (i = 0; i < THREAD_QUEUE_LEVELS && !state_failed(p); i++)
	{
		thread_queue_level_t *level = &q->levels[i];
		int size                    = level->end - level->first;
		int capacity                = level->capacity;

		STATE_DO(p, size);
		STATE_DO(p, capacity);
		if (capacity == 0)
			continue;

		if (state_loading(p))
		{
			int room = THREAD_QUEUE_ROOM;

			if (size < 0 || size > KERNEL_OBJECT_MAX || capacity > 4 * KERNEL_OBJECT_MAX)
			{
				state_fail(p);
				break;
			}
			while (room < capacity || room < size + 2)
				room *= 2;
			if (!set_capacity(q, i, room))
			{
				state_fail(p);
				break;
			}
			level->first = (room - size) / 2;
			level->end   = level->first + size;
			update_used(q, i);
		}
		if (size != 0)
			state_do(p, &level->data[level->first], size * sizeof(*level->data));
	}
	state_section_end(p, "ThreadQueueList");
}
