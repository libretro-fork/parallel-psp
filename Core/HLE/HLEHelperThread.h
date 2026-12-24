/* Copyright (c) 2014- PPSSPP Project.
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

/* A thread of the emulated machine that runs code of the emulator's. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelThreadC.h"

/* All 0 while there is none. */
typedef struct
{
	SceUID id;
	u32 entry;      /* its code, 0 if there is no thread */
} helper_thread_t;

#ifdef __cplusplus
extern "C" {
#endif

/* The code is copied, and a return put after it. False if there is no memory for it. */
bool helper_thread_create(helper_thread_t *t, const char *name, const u32 *code, int count, u32 prio, int stacksize);
/* The same for a single system call. */
bool helper_thread_create_call(helper_thread_t *t, const char *name, const char *module, const char *func, u32 prio, int stacksize);
/* Also if it still runs. */
void helper_thread_destroy(helper_thread_t *t);
/* The kernel doesn't have it anymore, or not this one: a state was loaded. */
void helper_thread_forget(helper_thread_t *t);
void helper_thread_do_state(PointerWrap *p, helper_thread_t *t);

void helper_thread_start(const helper_thread_t *t, u32 a0, u32 a1);
void helper_thread_terminate(const helper_thread_t *t);
/* False if there is none. */
bool helper_thread_is_running(const helper_thread_t *t);
void helper_thread_set_priority(const helper_thread_t *t, u32 prio);
/* Ends its wait. */
void helper_thread_resume(const helper_thread_t *t, WaitType type, SceUID object, int result);

#ifdef __cplusplus
}
#endif
