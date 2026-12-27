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

#include <string.h>

#include "Common/LogC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/NetWaits.h"

#define CHECK_US  1000
#define MOST      32
#define NO_LIMIT  (~(u64)0)

typedef struct
{
	SceUID thread;             /* 0 if it isn't used */
	net_check_t check;
	net_job_t *job;
	u64 deadline_us;
	int late_result;
	u64 data[NET_CHECK_BYTES / 8];
} waiting_t;

static waiting_t waits[MOST];
static int check_event = -1;
/* Cancelled, but not over */
static net_job_t *left_jobs;

static void free_job(net_job_t *job)
{
	if (job->thread)
		sthread_join(job->thread);
	cancel_token_free(&job->cancel);
	job->release(job);
}

static bool job_done(const net_job_t *job)
{
	return retro_atomic_load_acquire_int((retro_atomic_int_t *)&job->done) != 0;
}

static void free_left_jobs(bool all)
{
	net_job_t **at = &left_jobs;

	while (*at)
	{
		net_job_t *job = *at;

		if (!all && !job_done(job))
		{
			at = &job->next;
			continue;
		}
		*at = job->next;
		free_job(job);
	}
}

/* Without a result: its thread is gone, or has another life in a state. */
static void drop(waiting_t *w)
{
	if (w->job)
	{
		cancel_token_cancel(&w->job->cancel);
		w->job->next = left_jobs;
		left_jobs    = w->job;
	}
	memset(w, 0, sizeof(*w));
}

static waiting_t *find(SceUID thread)
{
	int i;

	for (i = 0; i < MOST; i++)
		if (waits[i].thread == thread)
			return &waits[i];
	return NULL;
}

static void check_thread(u64 userdata, int cycles_late)
{
	const SceUID thread = (SceUID)userdata;
	waiting_t *w        = find(thread);
	int result          = 0;
	u32 error           = 0;
	u64 now;
	bool over;

	free_left_jobs(false);
	if (__KernelGetWaitID(thread, WAITTYPE_NET, &error) != 1 || error != 0)
	{
		if (w)
			drop(w);
		return;
	}
	if (!w)
	{
		/* Loaded from a state, which doesn't keep these: report a timeout and let the game ask again. */
		__KernelResumeThreadFromWait(thread, 0);
		__KernelReSchedule("inet wait lost");
		return;
	}
	if (w->job)
	{
		over = job_done(w->job);
		if (over)
		{
			net_job_t *job = w->job;

			result = job->finish(job, thread);
			free_job(job);
		}
	}
	else
		over = w->check(w->data, thread, &result);
	now = coretiming_us();
	if (!over && now >= w->deadline_us)
	{
		over   = true;
		result = w->late_result;
	}
	if (over)
	{
		memset(w, 0, sizeof(*w));
		__KernelResumeThreadFromWait(thread, result);
		__KernelReSchedule("inet wait done");
		return;
	}
	now = w->deadline_us - now;
	coretiming_schedule(US_TO_CYCLES(now < CHECK_US ? now : CHECK_US) - cycles_late, check_event, userdata);
}

static waiting_t *begin(u64 wait_us, const char *reason)
{
	const SceUID thread = __KernelGetCurThread();
	waiting_t *w        = find(thread);

	if (w)
		drop(w);
	else
		w = find(0);
	if (!w)
		return NULL;
	w->thread      = thread;
	w->deadline_us = wait_us == NO_LIMIT ? NO_LIMIT : coretiming_us() + wait_us;
	/* What is left of an earlier wait */
	coretiming_unschedule(check_event, (u64)thread);
	coretiming_schedule(US_TO_CYCLES(wait_us < CHECK_US ? wait_us : CHECK_US), check_event, (u64)thread);
	__KernelWaitCurThread(WAITTYPE_NET, 1, 0, 0, false, reason);
	return w;
}

int net_check_wait(net_check_t check, const void *data, size_t size, u64 wait_us, int late_result, const char *reason)
{
	waiting_t *w = size <= NET_CHECK_BYTES ? begin(wait_us, reason) : NULL;

	if (!w)
		return late_result;
	w->check       = check;
	w->late_result = late_result;
	memcpy(w->data, data, size);
	return 0;
}

static void run_job(void *arg)
{
	net_job_t *job = (net_job_t *)arg;

	job->run(job);
	retro_atomic_store_release_int(&job->done, 1);
}

int net_job_wait(net_job_t *job, const char *reason)
{
	waiting_t *w = NULL;

	cancel_token_init(&job->cancel);
	retro_atomic_int_init(&job->done, 0);
	job->next   = NULL;
	job->thread = sthread_create(run_job, job);
	if (job->thread)
		w = begin(NO_LIMIT, reason);
	if (!w)
	{
		int result;

		/* No thread, or no place to wait: here and now. */
		if (!job->thread)
			run_job(job);
		else
		{
			sthread_join(job->thread);
			job->thread = NULL;
		}
		result = job->finish(job, __KernelGetCurThread());
		free_job(job);
		return result;
	}
	w->job = job;
	return 0;
}

static void drop_all(void)
{
	int i;

	for (i = 0; i < MOST; i++)
		if (waits[i].thread)
			drop(&waits[i]);
}

void __NetWaitsInit(void)
{
	drop_all();
	check_event = coretiming_register("__InetWaitCheck", check_thread);
}

void __NetWaitsShutdown(void)
{
	drop_all();
	free_left_jobs(true);
}

void __NetWaitsDoState(PointerWrap *p, bool present)
{
	if (present)
		STATE_DO(p, check_event);
	else
		check_event = -1;
	check_event = coretiming_restore(check_event, "__InetWaitCheck", check_thread);
	if (state_loading(p))
		drop_all();
}
