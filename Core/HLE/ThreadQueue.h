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

/* The threads that are ready to run, by priority: 0 is the best. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelObject.h"

enum {
	THREAD_QUEUE_LEVELS = 128,
	THREAD_QUEUE_ROOM   = 32       /* what a level has without asking the heap */
};

typedef struct
{
	SceUID *data;     /* with room on the front and the end. NULL if it never had a thread */
	int first;
	int end;
	int capacity;
} thread_queue_level_t;

typedef struct
{
	u32 used[THREAD_QUEUE_LEVELS / 32];    /* a bit for each level that has a thread */
	thread_queue_level_t levels[THREAD_QUEUE_LEVELS];
	SceUID room[THREAD_QUEUE_LEVELS][THREAD_QUEUE_ROOM];
} thread_queue_t;

#ifdef __cplusplus
extern "C" {
#endif

void thread_queue_clear(thread_queue_t *q);
/* For a priority that a thread has now. States have which ones there were. */
void thread_queue_prepare(thread_queue_t *q, u32 priority);
/* These return 0 if there is none. */
SceUID thread_queue_peek(const thread_queue_t *q);
SceUID thread_queue_pop(thread_queue_t *q);
SceUID thread_queue_pop_better(thread_queue_t *q, u32 priority);
void thread_queue_push_front(thread_queue_t *q, u32 priority, SceUID thread);
void thread_queue_push_back(thread_queue_t *q, u32 priority, SceUID thread);
/* If it is there. */
void thread_queue_remove(thread_queue_t *q, u32 priority, SceUID thread);
/* The first of that priority becomes the last. */
void thread_queue_rotate(thread_queue_t *q, u32 priority);
bool thread_queue_is_empty(const thread_queue_t *q, u32 priority);
void thread_queue_do_state(PointerWrap *p, thread_queue_t *q);

#ifdef __cplusplus
}
#endif
