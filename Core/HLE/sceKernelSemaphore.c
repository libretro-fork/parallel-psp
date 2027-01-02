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
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/sceKernelSemaphore.h"

#define PSP_SEMA_ATTR_FIFO     0
#define PSP_SEMA_ATTR_PRIORITY 0x100

/* Current state of a semaphore, see sceKernelReferSemaStatus. */
typedef struct
{
	/* Size of the SceKernelSemaInfo structure. */
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	/* The initial count the semaphore was created with. */
	s32 initCount;
	s32 currentCount;
	s32 maxCount;
	/* The number of threads waiting on the semaphore. */
	s32 numWaitThreads;
} NativeSemaphore;

typedef struct
{
	KernelObject base;
	NativeSemaphore ns;
	wait_list_t waits;
} PSPSemaphore;

static const wait_kind_t sema_waits = {
	WAITTYPE_SEMA, &kernel_semaphore_type, offsetof(PSPSemaphore, waits), sizeof(SceUID), -1, false
};

static KernelObject *sema_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(PSPSemaphore));
}

static void sema_destroy(KernelObject *o)
{
	wait_list_free(&((PSPSemaphore *)o)->waits);
	pool_free(o);
}

static void sema_do_state(PointerWrap *p, KernelObject *o)
{
	PSPSemaphore *s = (PSPSemaphore *)o;

	if (!state_section(p, "Semaphore", 1, 1))
		return;
	STATE_DO(p, s->ns);
	wait_list_do_state(p, &sema_waits, &s->waits);
	state_section_end(p, "Semaphore");
}

const kernel_type_t kernel_semaphore_type = {
	SCE_KERNEL_TMID_Semaphore, "Semaphore", SCE_KERNEL_ERROR_UNKNOWN_SEMID, sema_create, sema_destroy, sema_do_state
};

static PSPSemaphore *get_sema(SceUID id, u32 *error)
{
	return (PSPSemaphore *)kernel_object_get(id, &kernel_semaphore_type, error);
}

static bool unlock_sema(KernelObject *o, void *waiter, int result, bool *woke)
{
	PSPSemaphore *s       = (PSPSemaphore *)o;
	const SceUID threadID = *(const SceUID *)waiter;

	if (!wait_verify(threadID, WAITTYPE_SEMA, o->uid))
		return true;

	/* If result is an error code, we're just letting it go. */
	if (result == 0)
	{
		u32 error;
		const int wanted = (int)__KernelGetWaitValue(threadID, &error);

		if (wanted > s->ns.currentCount)
			return false;
		s->ns.currentCount -= wanted;
	}
	wait_resume(threadID, result);
	*woke = true;
	return true;
}

static void sema_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_begin_callback(&sema_waits, threadID, prevCallbackId) == WAIT_CB_SUCCESS)
		DEBUG_LOG(LOG_sceKernel, "sceKernelWaitSemaCB: Suspending sema wait for callback");
	else
		WARN_LOG(LOG_sceKernel, "sceKernelWaitSemaCB: beginning callback with bad wait id?");
}

static void sema_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_end_callback(&sema_waits, threadID, prevCallbackId, unlock_sema) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceKernel, "sceKernelWaitSemaCB: Resuming sema wait for callback");
}

static void sema_timeout(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	u32 error;
	const SceUID uid      = __KernelGetWaitID(threadID, WAITTYPE_SEMA, &error);
	PSPSemaphore *s;
	bool woke             = false;

	(void)cyclesLate;
	wait_timed_out(&sema_waits, threadID);

	/* If in FIFO mode, that may have cleared another thread to wake up: every waiting thread until
	 * the first that must still wait. */
	s = get_sema(uid, &error);
	if (s && (s->ns.attr & PSP_SEMA_ATTR_PRIORITY) == PSP_SEMA_ATTR_FIFO)
	{
		while (s->waits.count > 0 && unlock_sema(&s->base, wait_list_at(&sema_waits, &s->waits, 0), 0, &woke))
			wait_list_remove(&sema_waits, &s->waits, 0);
	}
}

void __KernelSemaInit(void)
{
	__KernelRegisterWaitTypeFuncs(WAITTYPE_SEMA, sema_begin_callback, sema_end_callback, sema_timeout);
}

void __KernelSemaDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceKernelSema", 1, 2);

	if (!ver)
		return;
	if (ver < 2)
	{
		int oldTimeoutEvent = -1;

		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "SemaphoreTimeout");
	}
	state_section_end(p, "sceKernelSema");
}

int sceKernelCancelSema(SceUID id, int newCount, u32 numWaitThreadsPtr)
{
	u32 error;
	PSPSemaphore *s = get_sema(id, &error);

	if (!s)
		return hleLogError(LOG_sceKernel, error, "bad sema id");
	if (newCount > s->ns.maxCount)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT);

	DEBUG_LOG(LOG_sceKernel, "sceKernelCancelSema(%i, %i, %08x)", id, newCount, numWaitThreadsPtr);

	s->ns.numWaitThreads = s->waits.count;
	if (IsValidAddress(numWaitThreadsPtr))
		WriteOrException_U32(s->ns.numWaitThreads, numWaitThreadsPtr);

	s->ns.currentCount = newCount < 0 ? s->ns.initCount : newCount;

	if (wait_list_clear(&sema_waits, &s->base, SCE_KERNEL_ERROR_WAIT_CANCEL, unlock_sema))
		hleReSchedule("semaphore canceled");

	return hleNoLog(0);
}

int sceKernelCreateSema(const char *name, u32 attr, int initVal, int maxVal, u32 optionPtr)
{
	PSPSemaphore *s;
	SceUID id;

	/* This is strangely quite common! Some shared library must be doing this. */
	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");
	if (attr >= 0x200)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr parameter %08x", attr);

	s = (PSPSemaphore *)sema_create();
	if (!s)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	id = kernel_object_add(&s->base, &kernel_semaphore_type);

	s->ns.size = sizeof(s->ns);
	strncpy(s->ns.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	s->ns.attr         = attr;
	s->ns.initCount    = initVal;
	s->ns.currentCount = initVal;
	s->ns.maxCount     = maxVal;

	if ((attr & ~PSP_SEMA_ATTR_PRIORITY) != 0)
		WARN_LOG(LOG_sceKernel, "sceKernelCreateSema(%s) unsupported attr parameter: %08x", name, attr);

	/* Many games pass garbage into optionPtr, it doesn't have any options.
	 * TODO: Presumably that means that this function simply doesn't have an option parameter? */
	if (optionPtr != 0)
	{
		if (!IsValidRange(optionPtr, 4))
			return hleLogWarning(LOG_sceKernel, id, "invalid options parameter");
		if (ReadUnchecked_U32(optionPtr) > 4)
			return hleLogDebug(LOG_sceKernel, id, "invalid options parameter size");
	}
	return hleLogDebug(LOG_sceKernel, id);
}

int sceKernelDeleteSema(SceUID id)
{
	u32 error;
	PSPSemaphore *s = get_sema(id, &error);

	if (!s)
		return hleLogError(LOG_sceKernel, error, "bad sema id");

	DEBUG_LOG(LOG_sceKernel, "sceKernelDeleteSema(%i)", id);

	if (wait_list_clear(&sema_waits, &s->base, SCE_KERNEL_ERROR_WAIT_DELETE, unlock_sema))
		hleReSchedule("semaphore deleted");

	return hleNoLog(kernel_object_destroy(id, &kernel_semaphore_type));
}

int sceKernelReferSemaStatus(SceUID id, u32 infoPtr)
{
	u32 error;
	PSPSemaphore *s = get_sema(id, &error);
	NativeSemaphore *info;

	if (!s)
		return hleLogError(LOG_sceKernel, error, "bad sema id");
	info = GUEST_PTR(NativeSemaphore, infoPtr);
	if (!info)
		return hleLogWarning(LOG_sceKernel, -1, "invalid pointer");

	wait_list_cleanup(&sema_waits, &s->waits, id);

	s->ns.numWaitThreads = s->waits.count;
	if (info->size != 0)
		*info = s->ns;
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelSignalSema(SceUID id, int signal)
{
	u32 error;
	PSPSemaphore *s = get_sema(id, &error);
	bool woke       = false;
	int oldval;
	int i           = 0;

	if (!s)
	{
		/* See #20111. Prevents logspam. */
		if (id == 0 && error == SCE_KERNEL_ERROR_UNKNOWN_SEMID)
			return hleLogDebug(LOG_sceKernel, error, "bad sema id");
		return hleLogError(LOG_sceKernel, error, "bad sema id");
	}
	/* Done in 64-bit so a huge signal value can't overflow its way past the check. */
	if ((s64)s->ns.currentCount + signal - (s64)s->waits.count > s->ns.maxCount)
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_SEMA_OVF, "overflow at %d", s->ns.currentCount);

	oldval              = s->ns.currentCount;
	s->ns.currentCount += signal;

	if ((s->ns.attr & PSP_SEMA_ATTR_PRIORITY) != 0)
		wait_list_sort(&sema_waits, &s->waits);

	/* From the first again after each that goes. */
	while (i < s->waits.count)
	{
		if (unlock_sema(&s->base, wait_list_at(&sema_waits, &s->waits, i), 0, &woke))
		{
			wait_list_remove(&sema_waits, &s->waits, i);
			i = 0;
		}
		else
			i++;
	}

	if (woke)
		hleReSchedule("semaphore signaled");

	hleEatCycles(900);
	return hleLogDebug(LOG_sceKernel, 0, "sceKernelSignalSema(%i, %i) (count: %i -> %i)", id, signal, oldval, s->ns.currentCount);
}

static u32 wait_sema(SceUID id, int wantedCount, u32 timeoutPtr, bool processCallbacks)
{
	u32 error;
	PSPSemaphore *s;
	bool hasCallbacks;

	hleEatCycles(900);

	if (wantedCount <= 0)
		return SCE_KERNEL_ERROR_ILLEGAL_COUNT;

	hleEatCycles(500);

	s = get_sema(id, &error);
	if (!s)
		return error;
	if (wantedCount > s->ns.maxCount)
		return SCE_KERNEL_ERROR_ILLEGAL_COUNT;

	/* If there are any callbacks, we always wait, and wake after the callbacks. */
	hasCallbacks = processCallbacks && __KernelCurHasReadyCallbacks();
	if (s->ns.currentCount >= wantedCount && s->waits.count == 0 && !hasCallbacks)
		s->ns.currentCount -= wantedCount;
	else
	{
		SceUID threadID;

		if (!hasCallbacks && WAIT_TIMES_OUT_AT_ONCE(timeoutPtr))
			return SCE_KERNEL_ERROR_WAIT_TIMEOUT;
		threadID = __KernelGetCurThread();
		/* May be in a tight loop timing out (where we don't remove from waitingThreads yet), don't want to add duplicates. */
		if (wait_list_find(&sema_waits, &s->waits, threadID) < 0)
			wait_list_insert(&sema_waits, &s->waits, s->waits.count, &threadID);
		__KernelWaitCurThreadWithTimeout(WAITTYPE_SEMA, id, wantedCount, timeoutPtr, processCallbacks, "sema waited");
	}
	return 0;
}

static int log_wait_sema(SceUID id, u32 result)
{
	/* See #20111. Prevents logspam. */
	if (id == 0 && result == SCE_KERNEL_ERROR_UNKNOWN_SEMID)
		return hleLogDebug(LOG_sceKernel, result, "bad sema id");
	return hleLogDebugOrError(LOG_sceKernel, result);
}

int sceKernelWaitSema(SceUID id, int wantedCount, u32 timeoutPtr)
{
	return log_wait_sema(id, wait_sema(id, wantedCount, timeoutPtr, false));
}

int sceKernelWaitSemaCB(SceUID id, int wantedCount, u32 timeoutPtr)
{
	return log_wait_sema(id, wait_sema(id, wantedCount, timeoutPtr, true));
}

/* Should be same as WaitSema but without the wait, instead returning SCE_KERNEL_ERROR_SEMA_ZERO */
int sceKernelPollSema(SceUID id, int wantedCount)
{
	u32 error;
	PSPSemaphore *s;

	if (wantedCount <= 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT);

	s = get_sema(id, &error);
	if (!s)
		return hleLogError(LOG_sceKernel, error, "invalid semaphore");

	if (s->ns.currentCount >= wantedCount && s->waits.count == 0)
	{
		s->ns.currentCount -= wantedCount;
		return hleLogDebug(LOG_sceKernel, 0);
	}
	/* this is OK. */
	return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_SEMA_ZERO);
}
