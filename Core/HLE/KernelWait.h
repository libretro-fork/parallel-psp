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

/* The threads that wait on a kernel object.
 *
 * What is known of a waiter is a struct of the module's own that starts with the SceUID of the
 * thread. It ends up in save states as it is. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelObject.h"
#include "Core/HLE/KernelThreadC.h"

typedef struct
{
	WaitType type;
	const kernel_type_t *object;
	size_t list;          /* where in the object the wait_list_t is */
	size_t size;          /* of the module's struct */
	int deadline;         /* where in it the u64 is for a wait that is paused. -1 if there is
	                       * only the SceUID, then states have that u64 alone */
	bool rejoins;         /* the module's unlock puts a waiter that isn't done back in the list */
} wait_kind_t;

typedef struct
{
	u8 *waiting;          /* in the order they came */
	int count;
	int capacity;
	/* During a callback a wait is paused. By the callback, or if there is none the thread. */
	u8 *paused;
	int paused_count;
	int paused_capacity;
} wait_list_t;

/* Lets a thread go on: with result 0 only if it can have what it waits for, otherwise in any case.
 * True if it's not waiting anymore. woke is set, never cleared. */
typedef bool (*wait_unlock_t)(KernelObject *o, void *waiter, int result, bool *woke);

typedef enum
{
	/* The thread cannot be found in the list. */
	WAIT_CB_BAD_WAIT_DATA = -2,
	/* The wait ID of the thread no longer matches the kernel object. */
	WAIT_CB_BAD_WAIT_ID = -1,
	/* Success, whether that means the wait was paused, deleted, etc. */
	WAIT_CB_SUCCESS = 0,
	/* The other two are useful for logging. */
	WAIT_CB_RESUMED_WAIT = 1,
	WAIT_CB_TIMED_OUT = 2
} wait_result_t;

#ifdef __cplusplus
extern "C" {
#endif

void wait_list_free(wait_list_t *list);
/* The threads that wait, and then the paused waits. */
void wait_list_do_state(PointerWrap *p, const wait_kind_t *kind, wait_list_t *list);
/* The same one at a time, for states that have them apart. */
void wait_list_do_state_waiting(PointerWrap *p, const wait_kind_t *kind, wait_list_t *list);
void wait_list_do_state_paused(PointerWrap *p, const wait_kind_t *kind, wait_list_t *list);

void *wait_list_at(const wait_kind_t *kind, const wait_list_t *list, int i);
/* The index, or -1. */
int wait_list_find(const wait_kind_t *kind, const wait_list_t *list, SceUID thread);
/* The first one with the best priority, 0 without any. */
int wait_list_best(const wait_kind_t *kind, const wait_list_t *list);
/* Copies it to before the one at i, or with i = count to the end. */
void wait_list_insert(const wait_kind_t *kind, wait_list_t *list, int i, const void *waiter);
void wait_list_remove(const wait_kind_t *kind, wait_list_t *list, int i);
/* If it is there. */
void wait_list_remove_thread(const wait_kind_t *kind, wait_list_t *list, SceUID thread);
/* Best priority first, and among equals the order they came in. */
void wait_list_sort(const wait_kind_t *kind, wait_list_t *list);
/* Drops threads that were released some other way. */
void wait_list_cleanup(const wait_kind_t *kind, wait_list_t *list, SceUID object);
/* Ends all the waits with this result, for cancel and delete. True if that woke a thread. */
bool wait_list_clear(const wait_kind_t *kind, KernelObject *o, int result, wait_unlock_t unlock);

/* For waits that are on no object: moves a thread between the two lists, under the key it has while it
 * is paused. The key is the callback's id, or without one the thread's. */
bool wait_list_is_paused(const wait_kind_t *kind, const wait_list_t *list, SceUID key);
/* False if what is known of the waiter is needed and not there. */
bool wait_list_pause(const wait_kind_t *kind, wait_list_t *list, SceUID key, SceUID thread, u64 deadline);
/* False if it isn't paused. Copies out what was known of the waiter, but adds it to no list. */
bool wait_list_unpause(const wait_kind_t *kind, wait_list_t *list, SceUID key, SceUID thread, void *waiter, u64 *deadline);

/* Whether the thread still waits on the object, it can be released e.g. by
 * sceKernelReleaseWaitThread(). */
bool wait_verify(SceUID thread, WaitType type, SceUID object);
/* Wakes the thread if it still waits on that. */
bool wait_finish(SceUID thread, WaitType type, SceUID object, int result);
/* Wakes the thread, with its timeout cancelled and the time that was left written back. */
void wait_resume(SceUID thread, int result);

/* For the functions a wait type registers. While inside a callback, waits are released. Once the
 * callback returns the wait should be resumed, or completed if it's no longer needed. */
wait_result_t wait_begin_callback(const wait_kind_t *kind, SceUID thread, SceUID prev_callback);
wait_result_t wait_end_callback(const wait_kind_t *kind, SceUID thread, SceUID prev_callback, wait_unlock_t unlock);
void wait_timed_out(const wait_kind_t *kind, SceUID thread);

#ifdef __cplusplus
}
#endif
