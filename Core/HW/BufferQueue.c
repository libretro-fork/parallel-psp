/* Copyright (c) 2013- PPSSPP Project.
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

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/HW/BufferQueue.h"

bool buffer_queue_init(buffer_queue_t *q, int size)
{
	memset(q, 0, sizeof(*q));
	/* Zeroed: the whole buffer goes into save states, and they have to be the same every time. */
	q->data = (u8 *)pool_alloc(size);
	q->size = q->data ? size : 0;
	return q->data != NULL;
}

void buffer_queue_free(buffer_queue_t *q)
{
	pool_free(q->data);
	pool_free(q->marks);
	memset(q, 0, sizeof(*q));
}

void buffer_queue_clear(buffer_queue_t *q)
{
	q->start  = 0;
	q->end    = 0;
	q->filled = 0;
}

/* The first mark at or after a place. */
static int find_mark(const buffer_queue_t *q, u32 at)
{
	int i;

	for (i = 0; i < q->mark_count && q->marks[i].at < at; i++)
		;
	return i;
}

static bool reserve_marks(buffer_queue_t *q, int count)
{
	pts_mark_t *grown;
	int capacity = q->mark_capacity ? q->mark_capacity : 16;

	if (count <= q->mark_capacity)
		return true;
	while (capacity < count)
		capacity *= 2;
	grown = (pts_mark_t *)pool_resize(q->marks, capacity * sizeof(*grown));
	if (!grown)
		return false;
	q->marks         = grown;
	q->mark_capacity = capacity;
	return true;
}

static void add_mark(buffer_queue_t *q, u32 at, s64 pts)
{
	const int i = find_mark(q, at);

	if (i == q->mark_count || q->marks[i].at != at)
	{
		if (!reserve_marks(q, q->mark_count + 1))
			return;
		memmove(&q->marks[i + 1], &q->marks[i], (q->mark_count - i) * sizeof(*q->marks));
		q->mark_count++;
	}
	q->marks[i].at  = at;
	q->marks[i].pts = pts;
}

/* Takes out the marks from one place up to another, and returns the first. */
static s64 take_marks(buffer_queue_t *q, u32 from, u32 to)
{
	const int first = find_mark(q, from);
	const int last  = find_mark(q, to);
	s64 pts;

	if (last <= first)
		return 0;
	pts = q->marks[first].pts;
	memmove(&q->marks[first], &q->marks[last], (q->mark_count - last) * sizeof(*q->marks));
	q->mark_count -= last - first;
	return pts;
}

bool buffer_queue_push(buffer_queue_t *q, const u8 *data, int size, s64 pts)
{
	int first;

	if (size < 0 || q->size - q->filled < size)
		return false;
	if (pts != 0)
		add_mark(q, q->end, pts);
	/* If end is before start, there's enough space.  Otherwise, we're nearing the queue size. */
	first = q->size - q->end;
	if (size < first)
	{
		memcpy(q->data + q->end, data, size);
		q->end += size;
	}
	else
	{
		/* Fill what remains, then before start. */
		memcpy(q->data + q->end, data, first);
		memcpy(q->data, data + first, size - first);
		q->end = size - first;
	}
	q->filled += size;
	return true;
}

int buffer_queue_peek(const buffer_queue_t *q, u8 *data, int size)
{
	const int first = q->size - q->start;

	if (size <= 0)
		return 0;
	if (size > q->filled)
		size = q->filled;
	if (size <= first)
		memcpy(data, q->data + q->start, size);
	else
	{
		memcpy(data, q->data + q->start, first);
		memcpy(data + first, q->data, size - first);
	}
	return size;
}

const u8 *buffer_queue_front(const buffer_queue_t *q, u8 *spare, int size, int *got)
{
	*got = size < q->filled ? size : q->filled;
	if (*got <= q->size - q->start)
		return q->data + q->start;
	buffer_queue_peek(q, spare, *got);
	return spare;
}

int buffer_queue_pop(buffer_queue_t *q, u8 *data, int size, s64 *pts)
{
	if (size <= 0)
		return 0;
	if (size > q->filled)
		size = q->filled;
	if (pts)
	{
		*pts = take_marks(q, q->start, q->start + size);
		/* If it wraps around, we have to look at the other half too, and clear it. */
		if (q->start + size > q->size)
		{
			const s64 late = take_marks(q, 0, q->start + size - q->size);

			if (*pts == 0)
				*pts = late;
		}
	}
	if (data)
		buffer_queue_peek(q, data, size);
	q->start += size;
	if (q->start >= q->size)
		q->start -= q->size;
	q->filled -= size;
	return size;
}

static void marks_state(PointerWrap *p, buffer_queue_t *q)
{
	const int count = state_count(p, q->mark_count, sizeof(u32) + sizeof(s64));
	int i;

	if (state_loading(p))
	{
		q->mark_count = 0;
		if (!reserve_marks(q, count))
		{
			state_fail(p);
			return;
		}
	}
	for (i = 0; i < count; i++)
	{
		pts_mark_t mark;

		mark.at  = 0;
		mark.pts = 0;
		if (!state_loading(p))
			mark = q->marks[i];
		STATE_DO(p, mark.at);
		STATE_DO(p, mark.pts);
		if (state_loading(p))
			add_mark(q, mark.at, mark.pts);
	}
}

void buffer_queue_state(PointerWrap *p, buffer_queue_t *q)
{
	const int ver = state_section(p, "BufferQueue", 0, 2);
	int size      = q->size;
	int start     = q->start;
	int end       = q->end;
	int filled    = q->filled;

	STATE_DO(p, size);
	STATE_DO(p, start);
	STATE_DO(p, end);
	if (state_loading(p) && (size <= 0 || start < 0 || end < 0 || start > size || end > size || (size_t)size > state_remaining(p)))
		state_fail(p);
	/* Normally the owner allocated the same size. */
	else if (state_loading(p) && size != q->size)
	{
		u8 *data = (u8 *)pool_resize(q->data, size);

		if (data)
		{
			q->data = data;
			q->size = size;
		}
		else
			state_fail(p);
	}
	if (state_failed(p))
	{
		buffer_queue_clear(q);
		return;
	}
	state_do(p, q->data, q->size);

	if (ver >= 1)
		marks_state(p, q);
	else
		q->mark_count = 0;
	if (ver >= 2)
		STATE_DO(p, filled);
	else
		filled = end < start ? size + end - start : end - start;
	if (state_loading(p) && (filled < 0 || filled > size))
		state_fail(p);
	if (state_failed(p))
	{
		buffer_queue_clear(q);
		return;
	}
	q->start  = start;
	q->end    = end;
	q->filled = filled;
	if (ver)
		state_section_end(p, "BufferQueue");
}
