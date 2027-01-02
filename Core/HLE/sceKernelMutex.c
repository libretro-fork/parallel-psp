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

#include "Common/Data/Collections/Pool.h"
#include "Core/Core.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/sceKernelMutex.h"

#define PSP_MUTEX_ATTR_FIFO            0
#define PSP_MUTEX_ATTR_PRIORITY        0x100
#define PSP_MUTEX_ATTR_ALLOW_RECURSIVE 0x200
#define PSP_MUTEX_ATTR_KNOWN           (PSP_MUTEX_ATTR_PRIORITY | PSP_MUTEX_ATTR_ALLOW_RECURSIVE)

/* Tekken 6 hack: Let's avoid the unnecessary logspam. It does this on hardware too.
 * This ID is always invalid. */
#define TEKKEN_6_MUTEX                 ((SceUID)0x80020001)

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	s32 initialCount;
	s32 lockLevel;
	SceUID lockThread;
	/* Not kept up to date. */
	s32 numWaitThreads;
} NativeMutex;

typedef struct
{
	KernelObject base;
	NativeMutex nm;
	wait_list_t waits;
} PSPMutex;

/* Where a lwmutex is really kept: in the game's memory. */
typedef struct
{
	s32 lockLevel;
	SceUID lockThread;
	u32 attr;
	s32 numWaitThreads;
	SceUID uid;
	s32 pad[3];
} NativeLwMutexWorkarea;

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	u32 attr;
	SceUID uid;
	u32 workarea;
	s32 initialCount;
	/* These three are not kept up to date. */
	s32 currentCount;
	SceUID lockThread;
	s32 numWaitThreads;
} NativeLwMutex;

typedef struct
{
	KernelObject base;
	NativeLwMutex nm;
	wait_list_t waits;
} LwMutex;

/* What a thread has locked, for when it ends. */
typedef struct
{
	SceUID thread;
	SceUID mutex;
} held_lock_t;

static const wait_kind_t mutex_waits = {
	WAITTYPE_MUTEX, &kernel_mutex_type, offsetof(PSPMutex, waits), sizeof(SceUID), -1, false
};
static const wait_kind_t lwmutex_waits = {
	WAITTYPE_LWMUTEX, &kernel_lwmutex_type, offsetof(LwMutex, waits), sizeof(SceUID), -1, false
};

static held_lock_t *held_locks;
static int held_count;
static int held_capacity;

static KernelObject *mutex_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(PSPMutex));
}

static void mutex_destroy(KernelObject *o)
{
	wait_list_free(&((PSPMutex *)o)->waits);
	pool_free(o);
}

static void mutex_do_state(PointerWrap *p, KernelObject *o)
{
	PSPMutex *mutex = (PSPMutex *)o;

	if (!state_section(p, "Mutex", 1, 1))
		return;
	STATE_DO(p, mutex->nm);
	wait_list_do_state(p, &mutex_waits, &mutex->waits);
	state_section_end(p, "Mutex");
}

const kernel_type_t kernel_mutex_type = {
	SCE_KERNEL_TMID_Mutex, "Mutex", SCE_MUTEX_ERROR_NO_SUCH_MUTEX, mutex_create, mutex_destroy, mutex_do_state
};

static KernelObject *lwmutex_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(LwMutex));
}

static void lwmutex_destroy(KernelObject *o)
{
	wait_list_free(&((LwMutex *)o)->waits);
	pool_free(o);
}

static void lwmutex_do_state(PointerWrap *p, KernelObject *o)
{
	LwMutex *mutex = (LwMutex *)o;

	if (!state_section(p, "LwMutex", 1, 1))
		return;
	STATE_DO(p, mutex->nm);
	wait_list_do_state(p, &lwmutex_waits, &mutex->waits);
	state_section_end(p, "LwMutex");
}

const kernel_type_t kernel_lwmutex_type = {
	SCE_KERNEL_TMID_LwMutex, "LwMutex", SCE_LWMUTEX_ERROR_NO_SUCH_LWMUTEX, lwmutex_create, lwmutex_destroy, lwmutex_do_state
};

static PSPMutex *get_mutex(SceUID id, u32 *error)
{
	return (PSPMutex *)kernel_object_get(id, &kernel_mutex_type, error);
}

static LwMutex *get_lwmutex(SceUID id, u32 *error)
{
	return (LwMutex *)kernel_object_get(id, &kernel_lwmutex_type, error);
}

static NativeLwMutexWorkarea *get_workarea(u32 workareaPtr)
{
	return GUEST_PTR(NativeLwMutexWorkarea, workareaPtr);
}

static bool reserve_held(int count)
{
	int capacity = held_capacity ? held_capacity : 32;
	held_lock_t *locks;

	if (count <= held_capacity)
		return true;
	while (capacity < count)
		capacity *= 2;
	locks = (held_lock_t *)realloc(held_locks, capacity * sizeof(*locks));
	if (!locks)
		return false;
	held_locks    = locks;
	held_capacity = capacity;
	return true;
}

static void remove_held(int i)
{
	held_count--;
	memmove(&held_locks[i], &held_locks[i + 1], (held_count - i) * sizeof(*held_locks));
}

static void acquire_mutex(PSPMutex *mutex, int count, SceUID thread)
{
	if (reserve_held(held_count + 1))
	{
		held_locks[held_count].thread = thread;
		held_locks[held_count].mutex  = mutex->base.uid;
		held_count++;
	}
	mutex->nm.lockLevel  = count;
	mutex->nm.lockThread = thread;
}

static void erase_mutex_lock(PSPMutex *mutex)
{
	int i;

	if (mutex->nm.lockThread != -1)
	{
		for (i = 0; i < held_count; i++)
		{
			if (held_locks[i].thread == mutex->nm.lockThread && held_locks[i].mutex == mutex->base.uid)
			{
				remove_held(i);
				break;
			}
		}
	}
	mutex->nm.lockThread = -1;
}

/* False if it wasn't waiting for the mutex. */
static bool unlock_mutex_for(PSPMutex *mutex, SceUID threadID, int result)
{
	if (!wait_verify(threadID, WAITTYPE_MUTEX, mutex->base.uid))
		return false;

	/* If result is an error code, we're just letting it go. */
	if (result == 0)
	{
		u32 error;

		acquire_mutex(mutex, (int)__KernelGetWaitValue(threadID, &error), threadID);
	}
	wait_resume(threadID, result);
	return true;
}

static bool unlock_mutex(KernelObject *o, void *waiter, int result, bool *woke)
{
	if (unlock_mutex_for((PSPMutex *)o, *(const SceUID *)waiter, result))
		*woke = true;
	return true;
}

static bool unlock_mutex_if_free(KernelObject *o, void *waiter, int result, bool *woke)
{
	PSPMutex *mutex = (PSPMutex *)o;

	(void)result;
	(void)woke;
	return mutex->nm.lockThread == -1 && unlock_mutex_for(mutex, *(const SceUID *)waiter, 0);
}

static void mutex_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_begin_callback(&mutex_waits, threadID, prevCallbackId) == WAIT_CB_SUCCESS)
		DEBUG_LOG(LOG_sceKernel, "sceKernelLockMutexCB: Suspending lock wait for callback");
	else
		WARN_LOG(LOG_sceKernel, "sceKernelLockMutexCB: beginning callback with bad wait id?");
}

static void mutex_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_end_callback(&mutex_waits, threadID, prevCallbackId, unlock_mutex_if_free) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceKernel, "sceKernelLockMutexCB: Resuming lock wait for callback");
}

static void mutex_timeout(u64 userdata, int cyclesLate)
{
	(void)cyclesLate;
	wait_timed_out(&mutex_waits, (SceUID)userdata);
}

int sceKernelCreateMutex(const char *name, u32 attr, int initialCount, u32 optionsPtr)
{
	PSPMutex *mutex;
	SceUID id;

	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");
	if (attr & ~0xBFF)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr parameter %08x", attr);

	if (initialCount < 0)
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT, "illegal initial count");
	if ((attr & PSP_MUTEX_ATTR_ALLOW_RECURSIVE) == 0 && initialCount > 1)
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT, "illegal non-recursive count");

	mutex = (PSPMutex *)mutex_create();
	if (!mutex)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	id = kernel_object_add(&mutex->base, &kernel_mutex_type);

	mutex->nm.size = sizeof(mutex->nm);
	strncpy(mutex->nm.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	mutex->nm.attr         = attr;
	mutex->nm.initialCount = initialCount;
	mutex->nm.lockThread   = -1;
	if (initialCount != 0)
		acquire_mutex(mutex, initialCount, __KernelGetCurThread());

	if (optionsPtr != 0)
	{
		if (IsValid4AlignedAddress(optionsPtr))
		{
			const u32 size = ReadUnchecked_U32(optionsPtr);

			if (size > 4)
				WARN_LOG(LOG_sceKernel, "sceKernelCreateMutex(%s) unsupported options parameter, size = %d", name, size);
		}
		else
			Core_MemoryExceptionHLE(optionsPtr, 4, MEMORY_EXCEPTION_HLE_READ);
	}
	if ((attr & ~PSP_MUTEX_ATTR_KNOWN) != 0)
		WARN_LOG(LOG_sceKernel, "sceKernelCreateMutex(%s) unsupported attr parameter: %08x", name, attr);

	return hleLogDebug(LOG_sceKernel, id);
}

int sceKernelDeleteMutex(SceUID id)
{
	u32 error;
	PSPMutex *mutex = get_mutex(id, &error);

	if (!mutex)
		return hleLogError(LOG_sceKernel, error);

	DEBUG_LOG(LOG_sceKernel, "sceKernelDeleteMutex(%i)", id);
	if (wait_list_clear(&mutex_waits, &mutex->base, SCE_KERNEL_ERROR_WAIT_DELETE, unlock_mutex))
		hleReSchedule("mutex deleted");
	erase_mutex_lock(mutex);

	return hleLogDebug(LOG_sceKernel, kernel_object_destroy(id, &kernel_mutex_type));
}

/* Whether the current thread could lock it now. If not there is an error, or it would have to wait. */
static bool can_lock_mutex(const PSPMutex *mutex, int count, u32 *error)
{
	const bool recursive = (mutex->nm.attr & PSP_MUTEX_ATTR_ALLOW_RECURSIVE) != 0;

	if (count <= 0 || (count > 1 && !recursive))
		*error = SCE_KERNEL_ERROR_ILLEGAL_COUNT;
	/* Two positive ints will always overflow to negative, added as unsigned. */
	else if ((int)((u32)count + (u32)mutex->nm.lockLevel) < 0)
		*error = SCE_MUTEX_ERROR_LOCK_OVERFLOW;
	/* Only a recursive mutex can re-lock. */
	else if (mutex->nm.lockThread == __KernelGetCurThread())
	{
		if (recursive)
			return true;
		*error = SCE_MUTEX_ERROR_ALREADY_LOCKED;
	}
	/* Otherwise it would lock or wait. */
	else if (mutex->nm.lockLevel == 0)
		return true;
	return false;
}

static bool lock_mutex(PSPMutex *mutex, int count, u32 *error)
{
	if (!can_lock_mutex(mutex, count, error))
		return false;

	/* Nobody had it locked - no need to block */
	if (mutex->nm.lockLevel == 0)
	{
		acquire_mutex(mutex, count, __KernelGetCurThread());
		return true;
	}
	if (mutex->nm.lockThread == __KernelGetCurThread())
	{
		/* can_lock_mutex() would've returned an error, so this must be recursive. */
		mutex->nm.lockLevel += count;
		return true;
	}
	return false;
}

/* Hands it to the next thread in line. True if there was one. */
static bool pass_on_mutex(PSPMutex *mutex)
{
	bool woke = false;

	erase_mutex_lock(mutex);
	while (!woke && mutex->waits.count > 0)
	{
		const int i = (mutex->nm.attr & PSP_MUTEX_ATTR_PRIORITY) != 0 ? wait_list_best(&mutex_waits, &mutex->waits) : 0;

		woke = unlock_mutex_for(mutex, *(const SceUID *)wait_list_at(&mutex_waits, &mutex->waits, i), 0);
		wait_list_remove(&mutex_waits, &mutex->waits, i);
	}
	if (!woke)
		mutex->nm.lockThread = -1;
	return woke;
}

static void mutex_thread_end(SceUID threadID)
{
	u32 error;
	/* If it was waiting on the mutex, it should finish now. */
	const SceUID waitingMutexID = __KernelGetWaitID(threadID, WAITTYPE_MUTEX, &error);
	int i;

	if (waitingMutexID)
	{
		PSPMutex *mutex = get_mutex(waitingMutexID, &error);

		if (mutex)
			wait_list_remove_thread(&mutex_waits, &mutex->waits, threadID);
	}

	/* Unlock all mutexes the thread had locked, the last one first. Another thread that gets one
	 * is added to the end. */
	for (i = held_count - 1; i >= 0; i--)
	{
		PSPMutex *mutex;

		if (held_locks[i].thread != threadID)
			continue;
		mutex = get_mutex(held_locks[i].mutex, &error);
		remove_held(i);
		if (mutex)
		{
			mutex->nm.lockLevel  = 0;
			mutex->nm.lockThread = -1;
			pass_on_mutex(mutex);
		}
	}
}

int sceKernelCancelMutex(SceUID uid, int count, u32 numWaitThreadsPtr)
{
	u32 error;
	PSPMutex *mutex = get_mutex(uid, &error);
	bool woke;

	if (!mutex)
		return hleLogError(LOG_sceKernel, error);
	if (count > 0 && !can_lock_mutex(mutex, count, &error))
	{
		/* May still be okay.  As long as the count/etc. are valid. */
		if (error != 0 && error != SCE_MUTEX_ERROR_LOCK_OVERFLOW && error != SCE_MUTEX_ERROR_ALREADY_LOCKED)
			return hleLogWarning(LOG_sceKernel, error, "invalid count");
	}

	DEBUG_LOG(LOG_sceKernel, "sceKernelCancelMutex(%i, %d, %08x)", uid, count, numWaitThreadsPtr);

	/* Remove threads no longer waiting on this first (so the numWaitThreads value is correct.) */
	wait_list_cleanup(&mutex_waits, &mutex->waits, uid);

	if (IsValid4AlignedAddress(numWaitThreadsPtr))
		WriteUnchecked_U32(mutex->waits.count, numWaitThreadsPtr);

	woke = wait_list_clear(&mutex_waits, &mutex->base, SCE_KERNEL_ERROR_WAIT_CANCEL, unlock_mutex);
	erase_mutex_lock(mutex);

	if (count <= 0)
		mutex->nm.lockLevel = 0;
	else
		acquire_mutex(mutex, count, __KernelGetCurThread());

	if (woke)
		hleReSchedule("mutex canceled");

	return hleNoLog(0);
}

/* The wait's result replaces what this returns. */
static u32 wait_for_mutex(const wait_kind_t *kind, wait_list_t *waits, SceUID id, int count, u32 timeoutPtr, bool processCallbacks, const char *reason)
{
	SceUID threadID;

	if (WAIT_TIMES_OUT_AT_ONCE(timeoutPtr))
		return SCE_KERNEL_ERROR_WAIT_TIMEOUT;
	threadID = __KernelGetCurThread();
	/* May be in a tight loop timing out (where we don't remove from waitingThreads yet), don't want to add duplicates. */
	if (wait_list_find(kind, waits, threadID) < 0)
		wait_list_insert(kind, waits, waits->count, &threadID);
	__KernelWaitCurThreadWithTimeout(kind->type, id, count, timeoutPtr, processCallbacks, reason);
	return 0;
}

int sceKernelLockMutex(SceUID id, int count, u32 timeoutPtr)
{
	u32 error;
	PSPMutex *mutex;

	if (id == TEKKEN_6_MUTEX && timeoutPtr == 0)
		return hleNoLog(0);

	mutex = get_mutex(id, &error);
	if (mutex && lock_mutex(mutex, count, &error))
		return hleLogDebug(LOG_sceKernel, 0);
	/* Benign it seems. */
	if (error == SCE_MUTEX_ERROR_ALREADY_LOCKED)
		return hleLogDebug(LOG_sceKernel, error);
	if (error)
		return hleLogError(LOG_sceKernel, error);

	if (wait_for_mutex(&mutex_waits, &mutex->waits, id, count, timeoutPtr, false, "mutex waited"))
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelLockMutexCB(SceUID id, int count, u32 timeoutPtr)
{
	u32 error;
	PSPMutex *mutex = get_mutex(id, &error);

	if (mutex && can_lock_mutex(mutex, count, &error))
	{
		if (__KernelCurHasReadyCallbacks())
		{
			/* Might actually end up having to wait, so set the timeout. */
			__KernelScheduleWaitTimeout(__KernelGetCurThread(), timeoutPtr);
			__KernelWaitCallbacksCurThread(WAITTYPE_MUTEX, id, count, timeoutPtr);

			/* Return value will be written to callback's v0, but... that's probably fine? */
		}
		else
			lock_mutex(mutex, count, &error);
		return hleLogDebug(LOG_sceKernel, 0);
	}
	if (error)
		return hleLogError(LOG_sceKernel, error);

	if (wait_for_mutex(&mutex_waits, &mutex->waits, id, count, timeoutPtr, true, "mutex waited"))
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelTryLockMutex(SceUID id, int count)
{
	u32 error;
	PSPMutex *mutex = get_mutex(id, &error);

	if (mutex && lock_mutex(mutex, count, &error))
		return hleLogDebug(LOG_sceKernel, 0);
	if (error)
		return hleLogError(LOG_sceKernel, error);
	return hleLogDebug(LOG_sceKernel, SCE_MUTEX_ERROR_TRYLOCK_FAILED);
}

int sceKernelUnlockMutex(SceUID id, int count)
{
	u32 error;
	PSPMutex *mutex;

	if (id == TEKKEN_6_MUTEX)
		return hleNoLog(0);

	mutex = get_mutex(id, &error);
	if (!mutex)
		return hleLogError(LOG_sceKernel, error);
	if (count <= 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT);
	if ((mutex->nm.attr & PSP_MUTEX_ATTR_ALLOW_RECURSIVE) == 0 && count > 1)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT);
	if (mutex->nm.lockLevel == 0 || mutex->nm.lockThread != __KernelGetCurThread())
		return hleLogDebug(LOG_sceKernel, SCE_MUTEX_ERROR_NOT_LOCKED);
	if (mutex->nm.lockLevel < count)
		return hleLogWarning(LOG_sceKernel, SCE_MUTEX_ERROR_UNLOCK_UNDERFLOW);

	/* To log before the reschedule. */
	DEBUG_LOG(LOG_sceKernel, "0=sceKernelUnlockMutex(%i, %i)", id, count);

	mutex->nm.lockLevel -= count;
	if (mutex->nm.lockLevel == 0 && pass_on_mutex(mutex))
		hleReSchedule("mutex unlocked");

	return hleNoLog(0);
}

int sceKernelReferMutexStatus(SceUID id, u32 infoAddr)
{
	u32 error;
	PSPMutex *m = get_mutex(id, &error);
	NativeMutex *info;

	if (!m)
		return hleLogError(LOG_sceKernel, error, "invalid mutex id");

	/* Should we crash the thread somehow? */
	info = GUEST_PTR(NativeMutex, infoAddr);
	if (!info)
		return hleLogError(LOG_sceKernel, -1, "invalid pointer");

	/* Don't write if the size is 0.  Anything else is A-OK, though, apparently. */
	if (info->size != 0)
	{
		wait_list_cleanup(&mutex_waits, &m->waits, id);

		m->nm.numWaitThreads = m->waits.count;
		*info                = m->nm;
	}
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelCreateLwMutex(u32 workareaPtr, const char *name, u32 attr, int initialCount, u32 optionsPtr)
{
	NativeLwMutexWorkarea *workarea;
	LwMutex *mutex;
	SceUID id;

	if (!name)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");
	if (attr >= 0x400)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr parameter: %08x", attr);
	if (initialCount < 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT);
	if ((attr & PSP_MUTEX_ATTR_ALLOW_RECURSIVE) == 0 && initialCount > 1)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT);

	mutex = (LwMutex *)lwmutex_create();
	if (!mutex)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	id = kernel_object_add(&mutex->base, &kernel_lwmutex_type);

	mutex->nm.size = sizeof(mutex->nm);
	strncpy(mutex->nm.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	mutex->nm.attr         = attr;
	mutex->nm.uid          = id;
	mutex->nm.workarea     = workareaPtr;
	mutex->nm.initialCount = initialCount;

	workarea = get_workarea(workareaPtr);
	if (workarea)
	{
		memset(workarea, 0, sizeof(*workarea));
		workarea->lockLevel  = initialCount;
		workarea->lockThread = initialCount == 0 ? 0 : __KernelGetCurThread();
		workarea->attr       = attr;
		workarea->uid        = id;
	}
	else
		Core_MemoryExceptionHLE(workareaPtr, sizeof(*workarea), MEMORY_EXCEPTION_HLE_WRITE);

	if (optionsPtr != 0)
	{
		if (IsValid4AlignedAddress(optionsPtr))
		{
			const u32 size = ReadUnchecked_U32(optionsPtr);

			if (size > 4)
				WARN_LOG(LOG_sceKernel, "sceKernelCreateLwMutex(%s) unsupported options parameter, size = %d", name, size);
		}
		else
			Core_MemoryExceptionHLE(optionsPtr, 4, MEMORY_EXCEPTION_HLE_READ);
	}
	if ((attr & ~PSP_MUTEX_ATTR_KNOWN) != 0)
		WARN_LOG(LOG_sceKernel, "sceKernelCreateLwMutex(%s) unsupported attr parameter: %08x", name, attr);

	return hleLogDebug(LOG_sceKernel, 0);
}

/* False if it wasn't waiting for the mutex. */
static bool unlock_lwmutex_for(LwMutex *mutex, NativeLwMutexWorkarea *workarea, SceUID threadID, int result)
{
	if (!wait_verify(threadID, WAITTYPE_LWMUTEX, mutex->base.uid))
		return false;

	/* If result is an error code, we're just letting it go. */
	if (result == 0)
	{
		u32 error;

		workarea->lockLevel  = (int)__KernelGetWaitValue(threadID, &error);
		workarea->lockThread = threadID;
	}
	wait_resume(threadID, result);
	return true;
}

/* For cancel and delete only, which leave the workarea alone. */
static bool unlock_lwmutex(KernelObject *o, void *waiter, int result, bool *woke)
{
	if (unlock_lwmutex_for((LwMutex *)o, NULL, *(const SceUID *)waiter, result))
		*woke = true;
	return true;
}

static bool unlock_lwmutex_if_free(KernelObject *o, void *waiter, int result, bool *woke)
{
	LwMutex *mutex                  = (LwMutex *)o;
	NativeLwMutexWorkarea *workarea = get_workarea(mutex->nm.workarea);

	(void)result;
	(void)woke;
	/* The lock state lives in the workarea, nm.lockThread is only refreshed when referred. */
	return workarea && workarea->lockLevel == 0 && unlock_lwmutex_for(mutex, workarea, *(const SceUID *)waiter, 0);
}

static void lwmutex_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_begin_callback(&lwmutex_waits, threadID, prevCallbackId) == WAIT_CB_SUCCESS)
		DEBUG_LOG(LOG_sceKernel, "sceKernelLockLwMutexCB: Suspending lock wait for callback");
	else
		WARN_LOG(LOG_sceKernel, "sceKernelLockLwMutexCB: beginning callback with bad wait id?");
}

static void lwmutex_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_end_callback(&lwmutex_waits, threadID, prevCallbackId, unlock_lwmutex_if_free) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceKernel, "sceKernelLockLwMutexCB: Resuming lock wait for callback");
}

static void lwmutex_timeout(u64 userdata, int cyclesLate)
{
	(void)cyclesLate;
	wait_timed_out(&lwmutex_waits, (SceUID)userdata);
}

int sceKernelDeleteLwMutex(u32 workareaPtr)
{
	NativeLwMutexWorkarea *workarea;
	LwMutex *mutex;
	u32 error;

	DEBUG_LOG(LOG_sceKernel, "sceKernelDeleteLwMutex(%08x)", workareaPtr);

	workarea = get_workarea(workareaPtr);
	if (!workarea)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR);

	mutex = get_lwmutex(workarea->uid, &error);
	if (!mutex)
		return hleLogError(LOG_sceKernel, error);

	if (wait_list_clear(&lwmutex_waits, &mutex->base, SCE_KERNEL_ERROR_WAIT_DELETE, unlock_lwmutex))
		hleReSchedule("lwmutex deleted");

	workarea->lockLevel  = 0;
	workarea->lockThread = -1;
	workarea->uid        = -1;

	return hleLogDebugOrError(LOG_sceKernel, kernel_object_destroy(mutex->base.uid, &kernel_lwmutex_type));
}

static bool lock_lwmutex(NativeLwMutexWorkarea *workarea, int count, u32 *error)
{
	*error = 0;
	if (count <= 0)
		*error = SCE_KERNEL_ERROR_ILLEGAL_COUNT;
	else if (count > 1 && !(workarea->attr & PSP_MUTEX_ATTR_ALLOW_RECURSIVE))
		*error = SCE_KERNEL_ERROR_ILLEGAL_COUNT;
	/* Two positive ints will always overflow to negative, added as unsigned. */
	else if ((int)((u32)count + (u32)workarea->lockLevel) < 0)
		*error = SCE_LWMUTEX_ERROR_LOCK_OVERFLOW;
	else if (workarea->uid == -1)
		*error = SCE_LWMUTEX_ERROR_NO_SUCH_LWMUTEX;
	if (*error)
		return false;

	if (workarea->lockLevel == 0)
	{
		/* Validate that it actually exists so we can return an error if not. */
		if (workarea->lockThread != 0 && !get_lwmutex(workarea->uid, error))
			return false;

		workarea->lockLevel  = count;
		workarea->lockThread = __KernelGetCurThread();
		return true;
	}

	if (workarea->lockThread == __KernelGetCurThread())
	{
		/* Recursive mutex, let's just increase the lock count and keep going */
		if (workarea->attr & PSP_MUTEX_ATTR_ALLOW_RECURSIVE)
		{
			workarea->lockLevel += count;
			return true;
		}
		*error = SCE_LWMUTEX_ERROR_ALREADY_LOCKED;
	}
	return false;
}

/* Hands it to the next thread in line. True if there was one. */
static bool pass_on_lwmutex(NativeLwMutexWorkarea *workarea)
{
	u32 error;
	LwMutex *mutex = get_lwmutex(workarea->uid, &error);
	bool woke      = false;

	while (mutex && !woke && mutex->waits.count > 0)
	{
		const int i = (mutex->nm.attr & PSP_MUTEX_ATTR_PRIORITY) != 0 ? wait_list_best(&lwmutex_waits, &mutex->waits) : 0;

		woke = unlock_lwmutex_for(mutex, workarea, *(const SceUID *)wait_list_at(&lwmutex_waits, &mutex->waits, i), 0);
		wait_list_remove(&lwmutex_waits, &mutex->waits, i);
	}
	if (!woke)
		workarea->lockThread = 0;
	return woke;
}

int sceKernelTryLockLwMutex(u32 workareaPtr, int count)
{
	NativeLwMutexWorkarea *workarea = get_workarea(workareaPtr);
	u32 error;

	if (!workarea)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ACCESS_ERROR, "Bad workarea pointer for LwMutex");
	hleEatCycles(24);

	if (lock_lwmutex(workarea, count, &error))
		return hleLogDebug(LOG_sceKernel, 0);
	/* Unlike sceKernelTryLockLwMutex_600, this always returns the same error. */
	return hleLogDebug(LOG_sceKernel, SCE_MUTEX_ERROR_TRYLOCK_FAILED);
}

int sceKernelTryLockLwMutex_600(u32 workareaPtr, int count)
{
	NativeLwMutexWorkarea *workarea = get_workarea(workareaPtr);
	u32 error;

	if (!workarea)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ACCESS_ERROR, "Bad workarea pointer for LwMutex");
	hleEatCycles(24);

	if (lock_lwmutex(workarea, count, &error))
		return hleLogDebug(LOG_sceKernel, 0);
	return hleLogDebug(LOG_sceKernel, error ? error : SCE_LWMUTEX_ERROR_TRYLOCK_FAILED);
}

static int lock_or_wait_lwmutex(u32 workareaPtr, int count, u32 timeoutPtr, bool processCallbacks, const char *reason)
{
	NativeLwMutexWorkarea *workarea = get_workarea(workareaPtr);
	LwMutex *mutex;
	u32 error;

	if (!workarea)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ACCESS_ERROR, "Bad workarea pointer for LwMutex");
	hleEatCycles(48);

	if (lock_lwmutex(workarea, count, &error))
		return hleLogVerbose(LOG_sceKernel, 0);
	if (error)
		return hleLogVerbose(LOG_sceKernel, error);

	mutex = get_lwmutex(workarea->uid, &error);
	if (!mutex)
		return hleLogError(LOG_sceKernel, error);
	if (wait_for_mutex(&lwmutex_waits, &mutex->waits, workarea->uid, count, timeoutPtr, processCallbacks, reason))
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");
	return hleLogVerbose(LOG_sceKernel, 0);
}

int sceKernelLockLwMutex(u32 workareaPtr, int count, u32 timeoutPtr)
{
	return lock_or_wait_lwmutex(workareaPtr, count, timeoutPtr, false, "lwmutex waited");
}

int sceKernelLockLwMutexCB(u32 workareaPtr, int count, u32 timeoutPtr)
{
	return lock_or_wait_lwmutex(workareaPtr, count, timeoutPtr, true, "lwmutex cb waited");
}

int sceKernelUnlockLwMutex(u32 workareaPtr, int count)
{
	NativeLwMutexWorkarea *workarea = get_workarea(workareaPtr);

	if (!workarea)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ACCESS_ERROR, "Bad workarea pointer for LwMutex");
	hleEatCycles(28);

	if (workarea->uid == -1)
		return hleLogError(LOG_sceKernel, SCE_LWMUTEX_ERROR_NO_SUCH_LWMUTEX);
	if (count <= 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT);
	if ((workarea->attr & PSP_MUTEX_ATTR_ALLOW_RECURSIVE) == 0 && count > 1)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_COUNT);
	if (workarea->lockLevel == 0 || workarea->lockThread != __KernelGetCurThread())
		return hleLogDebug(LOG_sceKernel, SCE_LWMUTEX_ERROR_NOT_LOCKED);
	if (workarea->lockLevel < count)
		return hleLogDebug(LOG_sceKernel, SCE_LWMUTEX_ERROR_UNLOCK_UNDERFLOW);

	VERBOSE_LOG(LOG_sceKernel, "sceKernelUnlockLwMutex(%08x, %i)", workareaPtr, count);

	workarea->lockLevel -= count;
	if (workarea->lockLevel == 0 && pass_on_lwmutex(workarea))
		hleReSchedule("lwmutex unlocked");

	return hleNoLog(0);
}

int sceKernelReferLwMutexStatusByID(SceUID uid, u32 infoPtr)
{
	u32 error;
	LwMutex *m = get_lwmutex(uid, &error);
	NativeLwMutex *info;

	if (!m)
		return hleLogError(LOG_sceKernel, error, "invalid id");

	/* Should we crash the thread somehow? */
	info = GUEST_PTR(NativeLwMutex, infoPtr);
	if (!info)
		return hleLogError(LOG_sceKernel, -1, "invalid pointer");

	if (info->size != 0)
	{
		const NativeLwMutexWorkarea *workarea = get_workarea(m->nm.workarea);

		wait_list_cleanup(&lwmutex_waits, &m->waits, uid);

		/* Refresh and write */
		if (workarea)
		{
			m->nm.currentCount = workarea->lockLevel;
			m->nm.lockThread   = workarea->lockThread == 0 ? -1 : workarea->lockThread;
		}
		m->nm.numWaitThreads = m->waits.count;
		*info                = m->nm;
	}
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelReferLwMutexStatus(u32 workareaPtr, u32 infoPtr)
{
	const NativeLwMutexWorkarea *workarea = get_workarea(workareaPtr);

	if (!workarea)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ACCESS_ERROR, "Bad workarea pointer for LwMutex");

	return sceKernelReferLwMutexStatusByID(workarea->uid, infoPtr);
}

void __KernelMutexInit(void)
{
	__KernelListenThreadEnd(mutex_thread_end);
	__KernelRegisterWaitTypeFuncs(WAITTYPE_MUTEX, mutex_begin_callback, mutex_end_callback, mutex_timeout);
	__KernelRegisterWaitTypeFuncs(WAITTYPE_LWMUTEX, lwmutex_begin_callback, lwmutex_end_callback, lwmutex_timeout);
}

void __KernelMutexDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceKernelMutex", 1, 2);

	if (!ver)
		return;
	if (ver < 2)
	{
		int oldTimeoutEvent = -1;

		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "MutexTimeout");
		STATE_DO(p, oldTimeoutEvent);
		__KernelRestoreOldWaitTimeoutEvent(oldTimeoutEvent, "LwMutexTimeout");
	}

	held_count = state_count(p, held_count, sizeof(*held_locks));
	if (!reserve_held(held_count))
	{
		held_count = 0;
		state_fail(p);
	}
	if (held_count > 0)
		state_do(p, held_locks, held_count * sizeof(*held_locks));
	state_section_end(p, "sceKernelMutex");
}

void __KernelMutexShutdown(void)
{
	free(held_locks);
	held_locks    = NULL;
	held_count    = 0;
	held_capacity = 0;
}
