/* Copyright (c) 2026- PPSSPP Project.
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

#pragma once

#include <boolean.h>
#include <rthreads/rthreads.h>

#include "Common/CommonTypes.h"
#include "Common/Net/NetWait.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelThreadC.h"

/* A guest thread waits for the network; the emulator doesn't. The network is looked at again and again
 * in emulated time, or a thread of the host's does what can only be done by blocking. */

#ifdef __cplusplus
extern "C" {
#endif

/* The most a wait can keep */
#define NET_CHECK_BYTES 160

/* One look, never blocking: true if the wait is over, with the thread's result. */
typedef bool (*net_check_t)(void *data, SceUID thread, int *result);

/* The current thread waits, at most for wait_us, and then gets late_result. data is copied. Returns
 * what the system call has to. */
int net_check_wait(net_check_t check, const void *data, size_t size, u64 wait_us, int late_result, const char *reason);

/* First in the struct of what is to be done. */
typedef struct net_job
{
	void (*run)(struct net_job *job);                 /* on a thread of the host's: nothing of the emulator's */
	int (*finish)(struct net_job *job, SceUID thread); /* The guest thread's result. Not called if nobody waits. */
	void (*release)(struct net_job *job);             /* frees it */
	cancel_token_t cancel;
	/* NetWaits.c only */
	retro_atomic_int_t done;
	sthread_t *thread;
	struct net_job *next;
} net_job_t;

/* The current thread waits until the job is done, or cancelled. */
int net_job_wait(net_job_t *job, const char *reason);

void __NetWaitsInit(void);
void __NetWaitsShutdown(void);
/* present: the state has the event's id. */
void __NetWaitsDoState(PointerWrap *p, bool present);

#ifdef __cplusplus
}
#endif
