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

/* Threads and their waits, for the C modules. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/HLE/KernelObject.h"
#include "Core/HLE/PSPThreadContext.h"

/* TODO: Map these to PSP wait types.  Most of these are wrong. */
typedef enum WaitType {
	WAITTYPE_NONE         = 0,
	WAITTYPE_SLEEP        = 1,
	WAITTYPE_DELAY        = 2,
	WAITTYPE_SEMA         = 3,
	WAITTYPE_EVENTFLAG    = 4,
	WAITTYPE_MBX          = 5,
	WAITTYPE_VPL          = 6,
	WAITTYPE_FPL          = 7,
	WAITTYPE_MSGPIPE      = 8, /* fake */
	WAITTYPE_THREADEND    = 9,
	WAITTYPE_AUDIOCHANNEL = 10, /* this is fake, should be replaced with 8 eventflags   ( ?? ) */
	WAITTYPE_UMD          = 11, /* this is fake, should be replaced with 1 eventflag    ( ?? ) */
	WAITTYPE_VBLANK       = 12, /* fake */
	WAITTYPE_MUTEX        = 13,
	WAITTYPE_LWMUTEX      = 14,
	WAITTYPE_CTRL         = 15,
	WAITTYPE_IO           = 16,
	WAITTYPE_GEDRAWSYNC   = 17,
	WAITTYPE_GELISTSYNC   = 18,
	WAITTYPE_MODULE       = 19,
	WAITTYPE_HLEDELAY     = 20,
	WAITTYPE_TLSPL        = 21,
	WAITTYPE_VMEM         = 22,
	WAITTYPE_ASYNCIO      = 23,
	WAITTYPE_MICINPUT     = 24, /* fake */
	WAITTYPE_NET          = 25, /* fake */
	WAITTYPE_USB          = 26, /* fake */
	WAITTYPE_PLUGIN       = 27, /* this is fake, for when LoadExec thread is waiting for plugins to finish loading */

	NUM_WAITTYPES
} WaitType;

/* Suspend wait and timeout while a thread enters a callback. */
typedef void (*WaitBeginCallbackFunc)(SceUID threadID, SceUID prevCallbackId);
/* Resume wait and timeout as a thread exits a callback. */
typedef void (*WaitEndCallbackFunc)(SceUID threadID, SceUID prevCallbackId);
typedef void (*WaitTimeoutFunc)(u64 threadID, int cyclesLate);
typedef void (*ThreadCallback)(SceUID threadID);

/* How long after its deadline a wait's timeout goes off. Not part of the time left written back. */
#define WAIT_TIMEOUT_LATENCY_US  18
/* The deadline is taken this far into the call, after what we already charge before scheduling.
 * threads/semaphores/wait and threads/fpl/cancel pin it between about 10 and 15us. */
#define WAIT_TIMEOUT_DEADLINE_US 12

#ifdef __cplusplus
extern "C" {
#endif

/* timeoutFunc runs when a wait of this type, started with __KernelWaitCurThreadWithTimeout(), times
 * out. Any of them can be NULL. */
void __KernelRegisterWaitTypeFuncs(WaitType type, WaitBeginCallbackFunc beginFunc, WaitEndCallbackFunc endFunc, WaitTimeoutFunc timeoutFunc);
void __KernelListenThreadEnd(ThreadCallback callback);

SceUID __KernelGetCurThread(void);
u32 __KernelGetThreadPrio(SceUID id);
bool __KernelThreadSortPriority(SceUID thread1, SceUID thread2);
bool __KernelIsDispatchEnabled(void);
bool __KernelCurHasReadyCallbacks(void);
/* Whether the running thread belongs to a kernel module. Privilege on the PSP is a property of
 * the caller, not of the syscall - hleIsKernelMode() only says the entry point itself is a
 * kernel-only export, which is a different question. */
bool __KernelCurThreadIsKernelMode(void);

void __KernelSaveContext(PSPThreadContext *ctx, bool vfpuEnabled);
void __KernelLoadContext(const PSPThreadContext *ctx, bool vfpuEnabled);
void __KernelResetContext(PSPThreadContext *ctx);
/* Switch to an idle / non-user thread, if not already on one. Whether a switch occurred. */
bool __KernelSwitchOffThread(const char *reason);
bool __KernelSwitchToThread(SceUID threadID, const char *reason);
u32 __KernelInterruptReturnAddress(void);

/* System calls that are in other modules' tables too. */
SceUID sceKernelGetThreadId(void);
int sceKernelCheckThreadStack(void);
int sceKernelRegisterExitCallback(SceUID cbId);

u32 __KernelGetWaitValue(SceUID threadID, u32 *error);
u32 __KernelGetWaitTimeoutPtr(SceUID threadID, u32 *error);
SceUID __KernelGetWaitID(SceUID threadID, WaitType type, u32 *error);

void __KernelWaitCurThread(WaitType type, SceUID waitId, u32 waitValue, u32 timeoutPtr, bool processCallbacks, const char *reason);
/* Starts a wait on a kernel object, with the timeout the hardware would use. */
void __KernelWaitCurThreadWithTimeout(WaitType type, SceUID waitID, u32 waitValue, u32 timeoutPtr, bool processCallbacks, const char *reason);
void __KernelWaitCallbacksCurThread(WaitType type, SceUID waitID, u32 waitValue, u32 timeoutPtr);
/* Can return an error value. */
u32 __KernelResumeThreadFromWait(SceUID threadID, u32 retval);
/* For a result in v0 and v1. */
u32 __KernelResumeThreadFromWait64(SceUID threadID, u64 retval);

/* See the definition for how hardware times waits out. For most calls it's 85 and 35. */
bool __KernelWaitTimesOutAtOnce(u32 timeoutPtr, int basePercent, int stepPercent);
#define WAIT_TIMES_OUT_AT_ONCE(timeoutPtr) __KernelWaitTimesOutAtOnce(timeoutPtr, 85, 35)
/* Schedules the timeout for a wait about to start, if timeoutPtr (0 or valid) gives one. */
void __KernelScheduleWaitTimeout(SceUID threadID, u32 timeoutPtr);
/* The one event every kernel object wait's timeout runs on, keyed by thread. */
int __KernelWaitTimeoutEvent(void);
/* Old savestates had an event per kind of object. Points one at the shared handler. */
void __KernelRestoreOldWaitTimeoutEvent(int eventType, const char *name);

void __KernelReSchedule(const char *reason);
/* The same, and the running thread takes its callbacks. */
void __KernelReScheduleCallbacks(const char *reason);
/* Where a call into the game returns to. */
u32 HLEMipsCallReturnAddress(void);

/* The callback runs when its thread next waits for callbacks. */
void __KernelNotifyCallback(SceUID cbId, int notifyArg);

#ifdef __cplusplus
}
#endif
