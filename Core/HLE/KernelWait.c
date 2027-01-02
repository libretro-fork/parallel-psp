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

#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelWait.h"
#include "Core/MemMapC.h"

/* A paused wait is the key and at PAUSED_WAIT the module's struct, or if that is only a SceUID
 * the deadline. */
#define PAUSED_WAIT 8

static size_t paused_wait_size(const wait_kind_t *kind)
{
	return kind->deadline < 0 ? sizeof(u64) : kind->size;
}

static size_t paused_size(const wait_kind_t *kind)
{
	return PAUSED_WAIT + ((paused_wait_size(kind) + 7) & ~(size_t)7);
}

static wait_list_t *list_of(const wait_kind_t *kind, KernelObject *o)
{
	return (wait_list_t *)((u8 *)o + kind->list);
}

/* Makes room for one more, and returns where it goes. */
static u8 *insert_at(u8 **items, int *count, int *capacity, size_t size, int i)
{
	u8 *at;

	if (*count == *capacity)
	{
		const int more = *capacity ? *capacity * 2 : 4;
		u8 *grown      = (u8 *)pool_resize(*items, more * size);

		if (!grown)
			return NULL;
		*items    = grown;
		*capacity = more;
	}
	at = *items + i * size;
	memmove(at + size, at, (*count - i) * size);
	(*count)++;
	return at;
}

static void remove_at(u8 *items, int *count, size_t size, int i)
{
	(*count)--;
	memmove(items + i * size, items + (i + 1) * size, (*count - i) * size);
}

void wait_list_free(wait_list_t *list)
{
	pool_free(list->waiting);
	pool_free(list->paused);
	memset(list, 0, sizeof(*list));
}

void *wait_list_at(const wait_kind_t *kind, const wait_list_t *list, int i)
{
	return list->waiting + i * kind->size;
}

static SceUID thread_at(const wait_kind_t *kind, const wait_list_t *list, int i)
{
	return *(const SceUID *)wait_list_at(kind, list, i);
}

int wait_list_find(const wait_kind_t *kind, const wait_list_t *list, SceUID thread)
{
	int i;

	for (i = 0; i < list->count; i++)
	{
		if (thread_at(kind, list, i) == thread)
			return i;
	}
	return -1;
}

int wait_list_best(const wait_kind_t *kind, const wait_list_t *list)
{
	u32 best_priority = 0xFFFFFFFF;
	int best          = 0;
	int i;

	for (i = 0; i < list->count; i++)
	{
		const u32 priority = __KernelGetThreadPrio(thread_at(kind, list, i));

		if (priority < best_priority)
		{
			best          = i;
			best_priority = priority;
		}
	}
	return best;
}

void wait_list_insert(const wait_kind_t *kind, wait_list_t *list, int i, const void *waiter)
{
	u8 *at = insert_at(&list->waiting, &list->count, &list->capacity, kind->size, i);

	if (at)
		memcpy(at, waiter, kind->size);
}

void wait_list_remove(const wait_kind_t *kind, wait_list_t *list, int i)
{
	remove_at(list->waiting, &list->count, kind->size, i);
}

void wait_list_remove_thread(const wait_kind_t *kind, wait_list_t *list, SceUID thread)
{
	int i;

	while ((i = wait_list_find(kind, list, thread)) >= 0)
		wait_list_remove(kind, list, i);
}

static void swap_waiters(const wait_kind_t *kind, wait_list_t *list, int a, int b)
{
	u8 *x = (u8 *)wait_list_at(kind, list, a);
	u8 *y = (u8 *)wait_list_at(kind, list, b);
	size_t i;

	for (i = 0; i < kind->size; i++)
	{
		const u8 t = x[i];

		x[i] = y[i];
		y[i] = t;
	}
}

void wait_list_sort(const wait_kind_t *kind, wait_list_t *list)
{
	int i;
	int j;

	for (i = 1; i < list->count; i++)
	{
		for (j = i; j > 0 && __KernelThreadSortPriority(thread_at(kind, list, j), thread_at(kind, list, j - 1)); j--)
			swap_waiters(kind, list, j, j - 1);
	}
}

void wait_list_cleanup(const wait_kind_t *kind, wait_list_t *list, SceUID object)
{
	int i = 0;

	/* The last one takes the place of one that goes. */
	while (i < list->count)
	{
		if (wait_verify(thread_at(kind, list, i), kind->type, object))
		{
			i++;
			continue;
		}
		list->count--;
		if (i != list->count)
			swap_waiters(kind, list, i, list->count);
	}
}

bool wait_list_clear(const wait_kind_t *kind, KernelObject *o, int result, wait_unlock_t unlock)
{
	wait_list_t *list = list_of(kind, o);
	bool woke         = false;
	int i;

	for (i = 0; i < list->count; i++)
		unlock(o, wait_list_at(kind, list, i), result, &woke);
	list->count = 0;
	return woke;
}

static int do_count(PointerWrap *p, u8 **items, int *count, int *capacity, size_t size, size_t saved_size)
{
	if (!state_loading(p))
		return state_count(p, *count, 1);

	pool_free(*items);
	*items    = NULL;
	*capacity = 0;
	*count    = state_count(p, 0, saved_size);
	if (*count > 0)
	{
		*items = (u8 *)pool_alloc((size_t)*count * size);
		if (!*items)
		{
			*count = 0;
			state_fail(p);
		}
		*capacity = *count;
	}
	return *count;
}

void wait_list_do_state_waiting(PointerWrap *p, const wait_kind_t *kind, wait_list_t *list)
{
	const int count = do_count(p, &list->waiting, &list->count, &list->capacity, kind->size, kind->size);

	if (count > 0)
		state_do(p, list->waiting, count * kind->size);
}

void wait_list_do_state_paused(PointerWrap *p, const wait_kind_t *kind, wait_list_t *list)
{
	const size_t wait_size = paused_wait_size(kind);
	const size_t size      = paused_size(kind);
	const int count        = do_count(p, &list->paused, &list->paused_count, &list->paused_capacity, size, sizeof(SceUID) + wait_size);
	int i;

	for (i = 0; i < count; i++)
	{
		u8 *paused = list->paused + i * size;

		state_do(p, paused, sizeof(SceUID));
		state_do(p, paused + PAUSED_WAIT, wait_size);
	}
}

void wait_list_do_state(PointerWrap *p, const wait_kind_t *kind, wait_list_t *list)
{
	wait_list_do_state_waiting(p, kind, list);
	wait_list_do_state_paused(p, kind, list);
}

/* Where the paused wait with that key is, or would go. */
static int find_paused(const wait_kind_t *kind, const wait_list_t *list, SceUID key, bool *found)
{
	const size_t size = paused_size(kind);
	int i;

	for (i = 0; i < list->paused_count; i++)
	{
		const SceUID k = *(const SceUID *)(list->paused + i * size);

		if (k >= key)
		{
			*found = k == key;
			return i;
		}
	}
	*found = false;
	return i;
}

bool wait_list_is_paused(const wait_kind_t *kind, const wait_list_t *list, SceUID key)
{
	bool found;

	find_paused(kind, list, key, &found);
	return found;
}

bool wait_list_pause(const wait_kind_t *kind, wait_list_t *list, SceUID key, SceUID thread, u64 deadline)
{
	const size_t size = paused_size(kind);
	/* TODO: Hmm, what about priority/fifo order?  Does it lose its place in line? */
	const int i       = wait_list_find(kind, list, thread);
	bool found;
	const int at      = find_paused(kind, list, key, &found);
	u8 *paused;

	if (i < 0 && kind->deadline >= 0)
		return false;
	if (found)
		paused = list->paused + at * size;
	else
		paused = insert_at(&list->paused, &list->paused_count, &list->paused_capacity, size, at);
	if (!paused)
		return false;
	memset(paused, 0, size);
	memcpy(paused, &key, sizeof(key));
	if (kind->deadline >= 0)
	{
		memcpy(paused + PAUSED_WAIT, wait_list_at(kind, list, i), kind->size);
		wait_list_remove(kind, list, i);
		memcpy(paused + PAUSED_WAIT + kind->deadline, &deadline, sizeof(deadline));
	}
	else
	{
		wait_list_remove_thread(kind, list, thread);
		memcpy(paused + PAUSED_WAIT, &deadline, sizeof(deadline));
	}
	return true;
}

bool wait_list_unpause(const wait_kind_t *kind, wait_list_t *list, SceUID key, SceUID thread, void *waiter, u64 *deadline)
{
	const size_t size = paused_size(kind);
	bool found;
	const int at      = find_paused(kind, list, key, &found);
	const u8 *paused  = list->paused + at * size + PAUSED_WAIT;

	if (!found)
		return false;
	if (kind->deadline >= 0)
	{
		memcpy(waiter, paused, kind->size);
		memcpy(deadline, paused + kind->deadline, sizeof(*deadline));
	}
	else
	{
		memcpy(waiter, &thread, sizeof(thread));
		memcpy(deadline, paused, sizeof(*deadline));
	}
	remove_at(list->paused, &list->paused_count, size, at);
	return true;
}

bool wait_verify(SceUID thread, WaitType type, SceUID object)
{
	u32 error;
	const SceUID id = __KernelGetWaitID(thread, type, &error);

	return id == object && error == 0;
}

bool wait_finish(SceUID thread, WaitType type, SceUID object, int result)
{
	if (!wait_verify(thread, type, object))
		return false;
	__KernelResumeThreadFromWait(thread, result);
	return true;
}

void wait_resume(SceUID thread, int result)
{
	u32 error;
	const u32 timeout = __KernelGetWaitTimeoutPtr(thread, &error);
	const int event   = __KernelWaitTimeoutEvent();

	if (timeout != 0 && event != -1)
	{
		/* Negative if the event is already overdue but hasn't been processed yet. */
		s64 left = coretiming_unschedule(event, thread) - US_TO_CYCLES(WAIT_TIMEOUT_LATENCY_US);

		if (left < 0)
			left = 0;
		WriteOrException_U32((u32)CYCLES_TO_US(left), timeout);
	}
	__KernelResumeThreadFromWait(thread, result);
}

/* What the thread waits on, and the address of its timeout. */
static KernelObject *waited_on(const wait_kind_t *kind, SceUID thread, u32 *timeout)
{
	u32 error;
	const SceUID id = __KernelGetWaitID(thread, kind->type, &error);

	*timeout = __KernelGetWaitTimeoutPtr(thread, &error);
	return id == 0 ? NULL : kernel_object_get(id, kind->object, &error);
}

void wait_timed_out(const wait_kind_t *kind, SceUID thread)
{
	u32 timeout;

	if (!waited_on(kind, thread, &timeout))
		return;
	if (timeout != 0)
		WriteOrException_U32(0, timeout);

	/* This thread isn't waiting anymore, but it's removed from the list later. The reason is, if it
	 * times out, but what it was waiting on is DELETED prior to it actually running, it will get a
	 * DELETE result instead of a TIMEOUT. */
	__KernelResumeThreadFromWait(thread, SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	__KernelReSchedule("wait timed out");
}

wait_result_t wait_begin_callback(const wait_kind_t *kind, SceUID thread, SceUID prev_callback)
{
	const SceUID key = prev_callback == 0 ? thread : prev_callback;
	const int event  = __KernelWaitTimeoutEvent();
	u64 deadline     = 0;
	u32 timeout;
	KernelObject *o  = waited_on(kind, thread, &timeout);

	if (!o)
		return WAIT_CB_BAD_WAIT_ID;

	/* Shouldn't happen: each nesting level pauses under its own key, and on hardware a callback can
	 * nest only one level (a CB wait that would go deeper never returns.) */
	if (wait_list_is_paused(kind, list_of(kind, o), key))
		return WAIT_CB_SUCCESS;

	if (timeout != 0 && event != -1)
	{
		const s64 left = coretiming_unschedule(event, thread);

		deadline = coretiming_ticks() + left;
	}
	return wait_list_pause(kind, list_of(kind, o), key, thread, deadline) ? WAIT_CB_SUCCESS : WAIT_CB_BAD_WAIT_DATA;
}

wait_result_t wait_end_callback(const wait_kind_t *kind, SceUID thread, SceUID prev_callback, wait_unlock_t unlock)
{
	const SceUID key = prev_callback == 0 ? thread : prev_callback;
	const int event  = __KernelWaitTimeoutEvent();
	u64 waiter[8];
	u64 deadline     = 0;
	s64 left;
	u32 timeout;
	KernelObject *o  = waited_on(kind, thread, &timeout);
	bool woke        = false;
	bool has_timer;

	/* Note: Cancel does not affect suspended semaphore waits, probably same for others. */

	if (!o || !wait_list_unpause(kind, list_of(kind, o), key, thread, waiter, &deadline))
	{
		/* TODO: Since it was deleted, we don't know how long was actually left.
		 * For now, we just say the full time was taken. */
		if (timeout != 0 && event != -1)
			WriteOrException_U32(0, timeout);
		__KernelResumeThreadFromWait(thread, SCE_KERNEL_ERROR_WAIT_DELETE);
		return WAIT_CB_SUCCESS;
	}

	/* TODO: Don't wake up if __KernelCurHasReadyCallbacks()? */

	/* The timeout kept running during the callback. Put the timer back first, so that an unlock
	 * reports the time that's left. */
	left      = deadline - coretiming_ticks();
	has_timer = timeout != 0 && event != -1 && deadline != 0;
	if (has_timer)
		coretiming_schedule(left < 0 ? 0 : left, event, thread);

	if (unlock(o, waiter, 0, &woke))
		return WAIT_CB_SUCCESS;

	/* We only check if it timed out if it couldn't unlock. */
	if (left < 0 && deadline != 0)
	{
		if (has_timer)
			coretiming_unschedule(event, thread);
		if (timeout != 0 && event != -1)
			WriteOrException_U32(0, timeout);
		__KernelResumeThreadFromWait(thread, SCE_KERNEL_ERROR_WAIT_TIMEOUT);
		return WAIT_CB_TIMED_OUT;
	}

	/* TODO: Should this not go at the end? */
	if (!kind->rejoins)
		wait_list_insert(kind, list_of(kind, o), list_of(kind, o)->count, waiter);
	return WAIT_CB_RESUMED_WAIT;
}
