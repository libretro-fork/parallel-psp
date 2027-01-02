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
#include "Core/HLE/sceKernelEventFlag.h"

/* Event flag creation attributes */
enum
{
	/* Allow the event flag to be waited upon by multiple threads */
	PSP_EVENT_WAITMULTIPLE = 0x200
};

/* Event flag wait types */
enum
{
	/* Wait for all bits in the pattern to be set */
	PSP_EVENT_WAITAND      = 0x00,
	/* Wait for one or more bits in the pattern to be set */
	PSP_EVENT_WAITOR       = 0x01,
	/* Clear the entire pattern when it matches. */
	PSP_EVENT_WAITCLEARALL = 0x10,
	/* Clear the wait pattern when it matches */
	PSP_EVENT_WAITCLEAR    = 0x20,

	PSP_EVENT_WAITKNOWN    = PSP_EVENT_WAITCLEAR | PSP_EVENT_WAITCLEARALL | PSP_EVENT_WAITOR
};

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	u32 initPattern;
	u32 currentPattern;
	s32 numWaitThreads;
} NativeEventFlag;

typedef struct
{
	SceUID threadID;
	u32 bits;
	u32 wait;
	u32 outAddr;
	u64 pausedTimeout;
} EventFlagTh;

typedef struct
{
	KernelObject base;
	NativeEventFlag nef;
	wait_list_t waits;
} EventFlag;

static const wait_kind_t flag_waits = {
	WAITTYPE_EVENTFLAG, &kernel_event_flag_type, offsetof(EventFlag, waits), sizeof(EventFlagTh), offsetof(EventFlagTh, pausedTimeout), false
};

static KernelObject *flag_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(EventFlag));
}

static void flag_destroy(KernelObject *o)
{
	wait_list_free(&((EventFlag *)o)->waits);
	pool_free(o);
}

static void flag_do_state(PointerWrap *p, KernelObject *o)
{
	EventFlag *e = (EventFlag *)o;

	if (!state_section(p, "EventFlag", 1, 1))
		return;
	STATE_DO(p, e->nef);
	wait_list_do_state(p, &flag_waits, &e->waits);
	state_section_end(p, "EventFlag");
}

const kernel_type_t kernel_event_flag_type = {
	SCE_KERNEL_TMID_EventFlag, "EventFlag", SCE_KERNEL_ERROR_UNKNOWN_EVFID, flag_create, flag_destroy, flag_do_state
};

static EventFlag *get_flag(SceUID id, u32 *error)
{
	return (EventFlag *)kernel_object_get(id, &kernel_event_flag_type, error);
}

static bool flag_matches(u32 pattern, u32 bits, u32 wait)
{
	/* Is this in OR (any bit can match) or AND (all bits must match) mode? */
	if (wait & PSP_EVENT_WAITOR)
		return (bits & pattern) != 0;
	return (bits & pattern) == bits;
}

static bool flag_apply_match(u32 *pattern, u32 bits, u32 wait, u32 outAddr)
{
	if (!flag_matches(*pattern, bits, wait))
		return false;

	if (IsValid4AlignedAddress(outAddr))
		WriteUnchecked_U32(*pattern, outAddr);

	if (wait & PSP_EVENT_WAITCLEAR)
		*pattern &= ~bits;
	if (wait & PSP_EVENT_WAITCLEARALL)
		*pattern = 0;
	return true;
}

static bool unlock_flag(KernelObject *o, void *waiter, int result, bool *woke)
{
	EventFlag *e          = (EventFlag *)o;
	const EventFlagTh *th = (const EventFlagTh *)waiter;

	if (!wait_verify(th->threadID, WAITTYPE_EVENTFLAG, o->uid))
		return true;

	/* If result is an error code, we're just letting it go. */
	if (result == 0)
	{
		if (!flag_apply_match(&e->nef.currentPattern, th->bits, th->wait, th->outAddr))
			return false;
	}
	else
	{
		/* Otherwise, we set the current result since we're bailing. */
		if (IsValidAddress(th->outAddr))
			WriteOrException_U32(e->nef.currentPattern, th->outAddr);
	}

	wait_resume(th->threadID, result);
	*woke = true;
	return true;
}

static void flag_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	const wait_result_t result = wait_begin_callback(&flag_waits, threadID, prevCallbackId);

	if (result == WAIT_CB_SUCCESS)
		DEBUG_LOG(LOG_sceKernel, "sceKernelWaitEventFlagCB: Suspending lock wait for callback");
	else if (result == WAIT_CB_BAD_WAIT_DATA)
		ERROR_LOG(LOG_sceKernel, "sceKernelWaitEventFlagCB: wait not found to pause for callback");
	else
		WARN_LOG(LOG_sceKernel, "sceKernelWaitEventFlagCB: beginning callback with bad wait id?");
}

static void flag_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_end_callback(&flag_waits, threadID, prevCallbackId, unlock_flag) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceKernel, "sceKernelWaitEventFlagCB: Resuming lock wait from callback");
}

static void flag_timeout(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	u32 error;
	const SceUID flagID   = __KernelGetWaitID(threadID, WAITTYPE_EVENTFLAG, &error);
	const u32 timeoutPtr  = __KernelGetWaitTimeoutPtr(threadID, &error);
	EventFlag *e          = get_flag(flagID, &error);
	bool woke             = false;
	int i;

	(void)cyclesLate;
	if (!e)
		return;
	if (timeoutPtr != 0)
		WriteOrException_U32(0, timeoutPtr);

	/* This still needs to set the result pointer from the wait. The thread is removed from the list
	 * later, see wait_timed_out. */
	i = wait_list_find(&flag_waits, &e->waits, threadID);
	if (i >= 0)
		unlock_flag(&e->base, wait_list_at(&flag_waits, &e->waits, i), SCE_KERNEL_ERROR_WAIT_TIMEOUT, &woke);
}

void __KernelEventFlagInit(void)
{
	__KernelRegisterWaitTypeFuncs(WAITTYPE_EVENTFLAG, flag_begin_callback, flag_end_callback, flag_timeout);
}

void __KernelEventFlagDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceKernelEventFlag", 1, 2);

	if (!ver)
		return;
	if (ver < 2)
	{
		int oldTimeoutEvent = -1;

		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "EventFlagTimeout");
	}
	state_section_end(p, "sceKernelEventFlag");
}

int sceKernelCreateEventFlag(const char *name, u32 flag_attr, u32 flag_initPattern, u32 optPtr)
{
	EventFlag *e;
	SceUID id;

	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");

	/* These attributes aren't valid. */
	if ((flag_attr & 0x100) != 0 || flag_attr >= 0x300)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr parameter: %08x", flag_attr);

	e = (EventFlag *)flag_create();
	if (!e)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	id = kernel_object_add(&e->base, &kernel_event_flag_type);

	e->nef.size = sizeof(e->nef);
	strncpy(e->nef.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	e->nef.attr           = flag_attr;
	e->nef.initPattern    = flag_initPattern;
	e->nef.currentPattern = flag_initPattern;

	if (optPtr != 0 && IsValid4AlignedAddress(optPtr))
	{
		const u32 size = ReadUnchecked_U32(optPtr);

		if (size > 4)
			WARN_LOG(LOG_sceKernel, "sceKernelCreateEventFlag(%s) unsupported options parameter, size = %d", name, size);
	}
	if ((flag_attr & ~PSP_EVENT_WAITMULTIPLE) != 0)
		WARN_LOG(LOG_sceKernel, "sceKernelCreateEventFlag(%s) unsupported attr parameter: %08x", name, flag_attr);

	return hleLogDebug(LOG_sceKernel, id);
}

u32 sceKernelCancelEventFlag(SceUID uid, u32 pattern, u32 numWaitThreadsPtr)
{
	u32 error;
	EventFlag *e = get_flag(uid, &error);

	if (!e)
		return hleLogDebug(LOG_sceKernel, error, "invalid event flag");

	e->nef.numWaitThreads = e->waits.count;
	if (IsValid4AlignedAddress(numWaitThreadsPtr))
		WriteUnchecked_U32(e->nef.numWaitThreads, numWaitThreadsPtr);

	e->nef.currentPattern = pattern;

	if (wait_list_clear(&flag_waits, &e->base, SCE_KERNEL_ERROR_WAIT_CANCEL, unlock_flag))
		hleReSchedule("event flag canceled");

	hleEatCycles(580);
	return hleLogDebug(LOG_sceKernel, 0);
}

u32 sceKernelClearEventFlag(SceUID id, u32 bits)
{
	u32 error;
	EventFlag *e = get_flag(id, &error);

	if (!e)
		return hleLogDebug(LOG_sceKernel, error, "invalid event flag");

	e->nef.currentPattern &= bits;
	/* Note that it's not possible for threads to get woken up by this action. */
	hleEatCycles(430);
	return hleLogDebug(LOG_sceKernel, 0);
}

u32 sceKernelDeleteEventFlag(SceUID uid)
{
	u32 error;
	EventFlag *e = get_flag(uid, &error);

	if (!e)
		return hleLogDebug(LOG_sceKernel, error, "invalid event flag");

	if (wait_list_clear(&flag_waits, &e->base, SCE_KERNEL_ERROR_WAIT_DELETE, unlock_flag))
		hleReSchedule("event flag deleted");

	return hleLogDebug(LOG_sceKernel, kernel_object_destroy(uid, &kernel_event_flag_type));
}

u32 sceKernelSetEventFlag(SceUID id, u32 bitsToSet)
{
	u32 error;
	EventFlag *e = get_flag(id, &error);
	bool woke    = false;
	int i        = 0;

	if (!e)
		return hleLogDebug(LOG_sceKernel, error, "invalid event flag");

	e->nef.currentPattern |= bitsToSet;

	while (i < e->waits.count)
	{
		if (unlock_flag(&e->base, wait_list_at(&flag_waits, &e->waits, i), 0, &woke))
			wait_list_remove(&flag_waits, &e->waits, i);
		else
			i++;
	}

	if (woke)
		hleReSchedule("event flag set");

	hleEatCycles(430);
	return hleLogDebug(LOG_sceKernel, 0);
}

static int wait_flag(SceUID id, u32 bits, u32 wait, u32 outBitsPtr, u32 timeoutPtr, bool processCallbacks)
{
	u32 error;
	EventFlag *e;
	bool doWait;
	bool doCallbackWait = false;

	if ((wait & ~PSP_EVENT_WAITKNOWN) != 0)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MODE, "invalid mode parameter: %08x", wait);
	/* Can't wait on 0, that's guaranteed to wait forever. */
	if (bits == 0)
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_EVF_ILPAT, "bad pattern");
	if (!__KernelIsDispatchEnabled())
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_CAN_NOT_WAIT, "dispatch disabled");

	e = get_flag(id, &error);
	if (!e)
		return hleLogDebug(LOG_sceKernel, error, "invalid event flag");

	/* We only check, not apply here.  This way the CLEAR/etc. options don't apply yet.
	 * If we run callbacks, we will check again after the callbacks complete. */
	doWait = !flag_matches(e->nef.currentPattern, bits, wait);
	if (processCallbacks && __KernelCurHasReadyCallbacks())
	{
		doWait         = true;
		doCallbackWait = true;
	}

	if (doWait)
	{
		const SceUID threadID = __KernelGetCurThread();
		u32 timeout           = 0xFFFFFFFF;
		EventFlagTh th;

		/* If this thread was left in waitingThreads after a timeout, remove it.
		 * Otherwise we might write the outBitsPtr in the wrong place. */
		wait_list_remove_thread(&flag_waits, &e->waits, threadID);

		if (IsValidAddress(timeoutPtr))
			timeout = ReadOrException_U32(timeoutPtr);

		/* Do we allow more than one thread to wait? */
		if (e->waits.count > 0 && (e->nef.attr & PSP_EVENT_WAITMULTIPLE) == 0)
			return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_EVF_MULTI);

		if (!doCallbackWait && WAIT_TIMES_OUT_AT_ONCE(timeoutPtr))
			return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");
		(void)hleLogDebug(LOG_sceKernel, 0, "waiting");

		/* No match - must wait. */
		th.threadID      = threadID;
		th.bits          = bits;
		th.wait          = wait;
		/* If < 5ms, sometimes hardware doesn't write this, but it's unpredictable. */
		th.outAddr       = timeout == 0 ? 0 : outBitsPtr;
		th.pausedTimeout = 0;
		wait_list_insert(&flag_waits, &e->waits, e->waits.count, &th);

		__KernelScheduleWaitTimeout(threadID, timeoutPtr);
		if (doCallbackWait)
			__KernelWaitCallbacksCurThread(WAITTYPE_EVENTFLAG, id, 0, timeoutPtr);
		else
			__KernelWaitCurThread(WAITTYPE_EVENTFLAG, id, 0, timeoutPtr, processCallbacks, "event flag waited");
	}
	else
	{
		(void)hleLogDebug(LOG_sceKernel, 0);
		flag_apply_match(&e->nef.currentPattern, bits, wait, outBitsPtr);
		if (processCallbacks)
			hleCheckCurrentCallbacks();
	}

	hleEatCycles(500);
	return 0;
}

int sceKernelWaitEventFlag(SceUID id, u32 bits, u32 wait, u32 outBitsPtr, u32 timeoutPtr)
{
	return wait_flag(id, bits, wait, outBitsPtr, timeoutPtr, false);
}

int sceKernelWaitEventFlagCB(SceUID id, u32 bits, u32 wait, u32 outBitsPtr, u32 timeoutPtr)
{
	return wait_flag(id, bits, wait, outBitsPtr, timeoutPtr, true);
}

int sceKernelPollEventFlag(SceUID id, u32 bits, u32 wait, u32 outBitsPtr)
{
	u32 error;
	EventFlag *e;

	/* Poll seems to also fail when CLEAR and CLEARALL are used together, but not wait. */
	if ((wait & ~PSP_EVENT_WAITKNOWN) != 0 || ((wait & PSP_EVENT_WAITCLEAR) != 0 && (wait & PSP_EVENT_WAITCLEARALL) != 0))
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MODE, "invalid mode parameter: %08x", wait);
	/* Can't wait on 0, it never matches. */
	if (bits == 0)
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_EVF_ILPAT, "bad pattern");

	hleEatCycles(360);

	e = get_flag(id, &error);
	if (!e)
		return hleLogDebug(LOG_sceKernel, error, "invalid event flag");
	if (flag_apply_match(&e->nef.currentPattern, bits, wait, outBitsPtr))
		return hleLogDebug(LOG_sceKernel, 0);

	if (IsValid4AlignedAddress(outBitsPtr))
		WriteUnchecked_U32(e->nef.currentPattern, outBitsPtr);
	if (e->waits.count > 0 && (e->nef.attr & PSP_EVENT_WAITMULTIPLE) == 0)
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_EVF_MULTI);

	/* No match - return that, this is polling, not waiting. */
	return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_EVF_COND);
}

u32 sceKernelReferEventFlagStatus(SceUID id, u32 statusPtr)
{
	u32 error;
	EventFlag *e = get_flag(id, &error);
	NativeEventFlag *status;

	if (!e)
		return hleLogDebug(LOG_sceKernel, error, "invalid event flag");
	status = GUEST_PTR(NativeEventFlag, statusPtr);
	if (!status)
		return hleLogWarning(LOG_sceKernel, -1, "invalid ptr");

	wait_list_cleanup(&flag_waits, &e->waits, id);

	e->nef.numWaitThreads = e->waits.count;
	if (status->size != 0)
		*status = e->nef;
	return hleLogDebug(LOG_sceKernel, 0);
}
