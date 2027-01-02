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

#include <retro_posix_source.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/Data/Collections/Pool.h"
#include "Core/Core.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLETables.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/ThreadQueue.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/HLE/sceKernelThread.h"

/* TODO: Support more, not even sure what all of these mean. */
#define PSP_THREAD_ATTR_USER_MASK  0xf8f060ffu
#define PSP_THREAD_ATTR_USER_ERASE 0x78800000u
#define PSP_THREAD_ATTR_SUPPORTED  (PSP_THREAD_ATTR_KERNEL | PSP_THREAD_ATTR_VFPU | PSP_THREAD_ATTR_NO_FILLSTACK | PSP_THREAD_ATTR_CLEAR_STACK | PSP_THREAD_ATTR_LOW_STACK | PSP_THREAD_ATTR_USER)

#define THREADSTATUS_RUNNING 1
#define THREADSTATUS_READY   2
#define THREADSTATUS_WAIT    4
#define THREADSTATUS_SUSPEND 8
#define THREADSTATUS_DORMANT 16
#define THREADSTATUS_DEAD    32

#define THREADEVENT_CREATE 1
#define THREADEVENT_START  2
#define THREADEVENT_EXIT   4
#define THREADEVENT_DELETE 8
#define THREADEVENT_SUPPORTED (THREADEVENT_CREATE | THREADEVENT_START | THREADEVENT_EXIT | THREADEVENT_DELETE)

#define SCE_TE_THREADID_ALL_USER ((SceUID)0xFFFFFFF0)

/* What a thread ending costs, besides the switch away from it. */
#define THREAD_EXIT_CYCLES 3300

/* hleDelayResult waits with id 1. */
#define BUSY_SYSCALL_WAIT_ID 2

/* Of no call. The other one is 0. */
#define NO_MIPS_CALL ((u32)-1)

/* Real PSP struct, don't change the fields. */
typedef struct
{
	u32 size;
	u32 status;
	s32 currentPriority;
	s32 waitType;
	SceUID waitID;
	s32 wakeupCount;
	u32 runForClocks[2];
	s32 numInterruptPreempts;
	s32 numThreadPreempts;
	s32 numReleases;
} SceKernelThreadRunStatus;

/* Real PSP struct, don't change the fields. */
typedef struct
{
	u32 nativeSize;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];

	/* Threading stuff */
	u32 attr;
	u32 status;
	u32 entrypoint;
	u32 initialStack;
	u32 stackSize;
	u32 gpreg;

	s32 initialPriority;
	s32 currentPriority;
	s32 waitType;
	SceUID waitID;
	s32 wakeupCount;
	s32 exitStatus;
	u32 runForClocks[2];    /* low half first */
	s32 numInterruptPreempts;
	s32 numThreadPreempts;
	s32 numReleases;
} NativeThread;

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	SceUID threadId;
	u32 entrypoint;
	u32 commonArgument;

	s32 notifyCount;
	s32 notifyArg;
} NativeCallback;

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	SceUID threadID;
	u32 mask;
	u32 handlerPtr;
	u32 commonArg;
} NativeThreadEventHandler;

typedef struct
{
	KernelObject base;
	NativeCallback nc;
} PSPCallback;

typedef struct
{
	KernelObject base;
	NativeThreadEventHandler nteh;
} ThreadEventHandler;

typedef struct
{
	u32 waitValue;
	u32 timeoutPtr;
} ThreadWaitInfo;

typedef struct
{
	u32 start;
	u32 end;
} StackInfo;

typedef struct
{
	KernelObject base;
	NativeThread nt;

	ThreadWaitInfo waitInfo;
	SceUID moduleId;

	bool isProcessingCallbacks;
	/* False until the thread first waits after being started (see delay_returns_at_once). */
	bool hasWaited;
	/* A callback was notified while this thread was in a CB wait, which pauses the wait right away
	 * (see __KernelNotifyCallback). The thread is still waiting until its callbacks run. */
	bool waitPausedForCallback;
	u32 currentMipscallId;
	SceUID currentCallbackId;

	PSPThreadContext context;

	uid_list_t callbacks;
	/* The ids of mips_call_t. */
	uid_list_t pendingMipsCalls;

	/* This is a stack of... stacks, since sceKernelExtendThreadStack() can recurse.
	 * These are stacks that aren't "active" right now, but will pop off once the func returns. */
	StackInfo *pushedStacks;
	int pushedCount;
	StackInfo currentStack;

	/* For thread end. */
	wait_list_t waits;
} PSPThread;

/* What a call into the game does once it has returned. */
enum {
	AFTER_NOTHING,
	AFTER_CALLBACK,
	AFTER_EXIT_CALLBACK
};

/* A call into game code. These can be pending on a thread.
 * Similar to Callback-s (NOT CallbackInfos) in JPCSP. */
typedef struct
{
	u32 id;
	u32 entryPoint;
	u32 cbId;
	u32 args[6];
	int numArgs;
	u32 savedPc;
	u32 savedV0;
	u32 savedV1;
	u32 savedId;
	bool reschedAfter;

	/* The state of the thread, if the call was made on one, which it gets back first. */
	bool has_thread;
	SceUID threadID;
	int status;
	int waitType;
	int waitID;
	ThreadWaitInfo waitInfo;
	bool isProcessingCallbacks;
	SceUID currentCallbackId;

	int after;
	SceUID after_cb;
} mips_call_t;

/* Syscalls keeping the CPU busy, see __KernelBusyDelayResult(). */
typedef struct
{
	SceUID threadID;
	s64 remainingCycles;
	bool counting;
} busy_syscall_t;

typedef struct
{
	WaitBeginCallbackFunc beginFunc;
	WaitEndCallbackFunc endFunc;
	WaitTimeoutFunc timeoutFunc;
} wait_type_funcs_t;

static const wait_kind_t thread_end_waits = {
	WAITTYPE_THREADEND, &kernel_thread_type, offsetof(PSPThread, waits), sizeof(SceUID), -1, false
};

/* Delays don't need to keep track of waiting threads, only the paused ones are in the list. */
static const wait_kind_t delay_waits = { WAITTYPE_DELAY, NULL, 0, sizeof(SceUID), -1, false };

/* STATE BEGIN */
static int readyCallbacksCount;
static busy_syscall_t *busySyscalls;
static int busyCount;
static int busyCapacity;
/* See chance(). */
static int chanceAccumulator = 50;
static int eventBusySyscallDone = -1;
static SceUID currentThread;
static PSPThread *currentThreadPtr;
/* When the running thread last changed, so each thread can be billed for the time it actually ran
 * (nt.runForClocks). */
static u64 lastContextSwitchUs;
static u32 idleThreadHackAddr;
static u32 threadReturnHackAddr;
static u32 hleReturnHackAddr;
static u32 cbReturnHackAddr;
static u32 intReturnHackAddr;
static u32 extendReturnHackAddr;
static u32 moduleReturnHackAddr;

/* Pairs of a thread, or SCE_TE_THREADID_ALL_USER, and a handler. */
static uid_list_t threadEventHandlers;
static uid_list_t pendingDeleteThreads;

/* Lists all thread ids that aren't deleted/etc. */
static uid_list_t threadqueue;
static thread_queue_t readyQueue;
static SceUID threadIdleID[2];

static int eventScheduledWakeup;
static int eventWaitTimeout;

static bool dispatchEnabled = true;

/* By id. */
static mips_call_t *mipsCalls;
static int mipsCallCount;
static int mipsCallCapacity;
static u32 lastMipsCallId;

/* The numbers that states have for what is done after a call. */
static int actionAfterCallback;
static int actionAfterMipsCall;
static int actionAfterExitCallback;

/* When inside a callback, delays are "paused", and rechecked after the callback returns. */
static wait_list_t pausedDelays;
/* STATE END */

/* These don't need state saving. */
static wait_type_funcs_t waitTypeFuncs[NUM_WAITTYPES];
static ThreadCallback threadEndListeners[16];
static int threadEndListenerCount;

/* Set while a returning mipscall's after-action runs, which may queue the next callback. */
static bool inMipsCallReturn;

/* Set by sceKernelStartThread when the new thread outranks the caller, for the reschedule right
 * after it. The firmware hands the CPU straight to the new thread, even when a thread of better
 * priority is ready but hasn't been dispatched (say, one that a sceKernelTerminateThread woke.)
 * See tests/threads/threads/termsuspended. */
static SceUID startThreadHandoff;

static bool check_thread_callbacks(PSPThread *thread, bool force);
static bool trigger_event(SceUID threadID, u32 type);
static bool execute_pending_calls(PSPThread *thread, bool reschedAfter);
static void switch_context(PSPThread *target, const char *reason);

/* Objects */

static KernelObject *callback_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(PSPCallback));
}

static void plain_destroy(KernelObject *o)
{
	pool_free(o);
}

static void callback_do_state(PointerWrap *p, KernelObject *o)
{
	/* Saved values were moved to mips call, ignoring here. */
	u32 legacySaved[5];

	if (!state_section(p, "Callback", 1, 1))
		return;
	STATE_DO(p, ((PSPCallback *)o)->nc);
	memset(legacySaved, 0, sizeof(legacySaved));
	STATE_DO(p, legacySaved);
	state_section_end(p, "Callback");
}

const kernel_type_t kernel_callback_type = {
	SCE_KERNEL_TMID_Callback, "CallBack", SCE_KERNEL_ERROR_UNKNOWN_CBID, callback_create, plain_destroy, callback_do_state
};

static KernelObject *event_handler_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(ThreadEventHandler));
}

static void event_handler_do_state(PointerWrap *p, KernelObject *o)
{
	if (!state_section(p, "ThreadEventHandler", 1, 1))
		return;
	STATE_DO(p, ((ThreadEventHandler *)o)->nteh);
	state_section_end(p, "ThreadEventHandler");
}

const kernel_type_t kernel_thread_event_handler_type = {
	SCE_KERNEL_TMID_ThreadEventHandler, "ThreadEventHandler", SCE_KERNEL_ERROR_UNKNOWN_TEID, event_handler_create, plain_destroy, event_handler_do_state
};

static KernelObject *thread_create(void)
{
	PSPThread *t = (PSPThread *)pool_alloc(sizeof(PSPThread));

	if (t)
	{
		t->moduleId          = -1;
		t->hasWaited         = true;
		t->currentMipscallId = NO_MIPS_CALL;
		t->currentCallbackId = -1;
	}
	return (KernelObject *)t;
}

/* The stack is not freed here, since loading a state gets rid of the objects like this. */
static void thread_destroy(KernelObject *o)
{
	PSPThread *t = (PSPThread *)o;

	uid_list_free(&t->callbacks);
	uid_list_free(&t->pendingMipsCalls);
	wait_list_free(&t->waits);
	pool_free(t->pushedStacks);
	pool_free(t);
}

static void thread_do_state(PointerWrap *p, KernelObject *o)
{
	PSPThread *t  = (PSPThread *)o;
	const int ver = state_section(p, "Thread", 1, 7);
	int count;

	if (!ver)
		return;

	STATE_DO(p, t->nt);
	STATE_DO(p, t->waitInfo);
	STATE_DO(p, t->moduleId);
	STATE_DO(p, t->isProcessingCallbacks);
	STATE_DO(p, t->currentMipscallId);
	STATE_DO(p, t->currentCallbackId);
	STATE_DO(p, t->context);
	if ((u32)t->nt.waitType >= NUM_WAITTYPES)
	{
		t->nt.waitType = WAITTYPE_NONE;
		state_fail(p);
	}

	if (ver <= 3)
	{
		/* We must have been loading an old state if we're here.
		 * Reorder VFPU data to new order. */
		u32 temp[128];
		int i;

		memcpy(temp, t->context.v, sizeof(temp));
		for (i = 0; i < 128; i++)
			t->context.v[voffset[i]] = temp[i];
	}
	if (ver <= 2)
	{
		t->context.fpcond = t->context.pad;
		t->context.fcr31  = t->context.fpcond;
	}
	if (ver <= 4)
	{
		const u32 hi = t->context.hi;

		t->context.hi = t->context.lo;
		t->context.lo = hi;
	}

	uid_list_do_state(p, &t->callbacks);
	uid_list_do_state(p, &t->pendingMipsCalls);
	count = state_count(p, t->pushedCount, sizeof(StackInfo));
	if (state_loading(p) && count > 0)
	{
		t->pushedStacks = (StackInfo *)pool_alloc(count * sizeof(StackInfo));
		if (!t->pushedStacks)
		{
			state_fail(p);
			return;
		}
	}
	t->pushedCount = count;
	if (count > 0)
		state_do(p, t->pushedStacks, count * sizeof(StackInfo));
	STATE_DO(p, t->currentStack);

	if (ver >= 2)
		wait_list_do_state(p, &thread_end_waits, &t->waits);
	if (ver >= 6)
		STATE_DO(p, t->hasWaited);
	else
		t->hasWaited = true;
	if (ver >= 7)
		STATE_DO(p, t->waitPausedForCallback);
	else
		t->waitPausedForCallback = false;
	state_section_end(p, "Thread");
}

const kernel_type_t kernel_thread_type = {
	SCE_KERNEL_TMID_Thread, "Thread", SCE_KERNEL_ERROR_UNKNOWN_THID, thread_create, thread_destroy, thread_do_state
};

static PSPThread *get_thread(SceUID id, u32 *error)
{
	return (PSPThread *)kernel_object_get(id, &kernel_thread_type, error);
}

/* The same where the error is of no interest. */
static PSPThread *find_thread(SceUID id)
{
	u32 error;

	return get_thread(id, &error);
}

static PSPCallback *get_callback(SceUID id, u32 *error)
{
	return (PSPCallback *)kernel_object_get(id, &kernel_callback_type, error);
}

static bool is_kernel(const PSPThread *t)
{
	return (t->nt.attr & PSP_THREAD_ATTR_KERNEL) != 0;
}

static bool is_running(const PSPThread *t)
{
	return (t->nt.status & THREADSTATUS_RUNNING) != 0;
}

static bool is_ready(const PSPThread *t)
{
	return (t->nt.status & THREADSTATUS_READY) != 0;
}

static bool is_waiting(const PSPThread *t)
{
	return (t->nt.status & THREADSTATUS_WAIT) != 0;
}

static bool is_suspended(const PSPThread *t)
{
	return (t->nt.status & THREADSTATUS_SUSPEND) != 0;
}

static bool is_stopped(const PSPThread *t)
{
	return (t->nt.status & THREADSTATUS_DORMANT) != 0;
}

static bool is_waiting_for(const PSPThread *t, WaitType type, int id)
{
	return is_waiting(t) && t->nt.waitType == (s32)type && t->nt.waitID == id;
}

static bool is_idle_thread(SceUID threadID)
{
	return threadID == threadIdleID[0] || threadID == threadIdleID[1];
}

static void set_current_thread(PSPThread *thread)
{
	currentThread    = thread ? thread->base.uid : 0;
	currentThreadPtr = thread;
}

static void validate_target(u32 pc)
{
	if (!IsValidAddress(pc) || (pc & 3) != 0)
		Core_ExecException(pc, mips_pc(), EXEC_EXCEPTION_THREAD);
}

/* Where the thread has its registers now. */
static u32 *regs_of(PSPThread *t)
{
	return t->base.uid == currentThread ? currentMIPS->r : t->context.r;
}

/* Stacks */

static BlockAllocator *stack_allocator(const PSPThread *t)
{
	return is_kernel(t) ? &kernelMemory : &userMemory;
}

static u32 alloc_stack(BlockAllocator *allocator, u32 *size, bool from_top, const char *kind, const char *name)
{
	char tag[48];

	snprintf(tag, sizeof(tag), "%s/%s", kind, name);
	return block_alloc(allocator, size, from_top, tag);
}

static void free_stack(PSPThread *t)
{
	BlockAllocator *allocator;

	if (t->currentStack.start == 0)
		return;
	DEBUG_LOG(LOG_sceKernel, "Freeing thread stack %s", t->nt.name);

	if ((t->nt.attr & PSP_THREAD_ATTR_CLEAR_STACK) != 0 && t->nt.initialStack != 0)
		MemsetGuest(t->nt.initialStack, 0, t->nt.stackSize);

	/* The stack may be in a partition other than the one the attr implies. */
	allocator = BlockAllocatorFromAddr(t->currentStack.start);
	block_free(allocator ? allocator : stack_allocator(t), t->currentStack.start);
	t->currentStack.start = 0;
}

static void fill_stack(PSPThread *t)
{
	u32 k0;

	if ((t->nt.attr & PSP_THREAD_ATTR_NO_FILLSTACK) == 0)
		MemsetGuest(t->currentStack.start, 0xFF, t->nt.stackSize);
	t->currentStack.end = t->currentStack.start + t->nt.stackSize;
	/* The k0 section is 256 bytes at the top of the stack. */
	k0 = t->currentStack.end - 256;
	t->context.r[MIPS_REG_SP] = k0;
	t->context.r[MIPS_REG_K0] = k0;
	MemsetGuest(k0, 0, 0x100);
	WriteOrException_U32(t->base.uid, k0 + 0xc0);
	WriteOrException_U32(t->nt.initialStack, k0 + 0xc8);
	WriteOrException_U32(0xffffffff, k0 + 0xf8);
	WriteOrException_U32(0xffffffff, k0 + 0xfc);
	/* After k0 comes the arguments, which is done by sceKernelStartThread(). */

	WriteOrException_U32(t->base.uid, t->nt.initialStack);
}

static void use_stack(PSPThread *t, StackInfo stack)
{
	t->currentStack    = stack;
	t->nt.initialStack = stack.start;
	t->nt.stackSize    = stack.end - stack.start;
}

static bool push_extended_stack(PSPThread *t, u32 size)
{
	StackInfo stack;
	StackInfo *more;

	stack.start = alloc_stack(&userMemory, &size, true, "extended", t->nt.name);
	if (stack.start == (u32)-1)
		return false;
	more = (StackInfo *)pool_resize(t->pushedStacks, (t->pushedCount + 1) * sizeof(StackInfo));
	if (!more)
	{
		block_free(&userMemory, stack.start);
		return false;
	}
	t->pushedStacks = more;
	t->pushedStacks[t->pushedCount++] = t->currentStack;

	stack.end = stack.start + size;
	use_stack(t, stack);

	/* We still drop the threadID at the bottom and fill it, but there's no k0. */
	MemsetGuest(stack.start, 0xFF, size);
	WriteOrException_U32(t->base.uid, stack.start);
	return true;
}

static bool pop_extended_stack(PSPThread *t)
{
	if (t->pushedCount == 0)
		return false;
	block_free(&userMemory, t->currentStack.start);
	use_stack(t, t->pushedStacks[--t->pushedCount]);
	return true;
}

/* States and the ready queue */

/* TODO: Use change_thread_state instead?  It has other affects... */
static void change_ready_state(PSPThread *thread, bool ready)
{
	const u32 prio = thread->nt.currentPriority;

	if (is_ready(thread))
	{
		if (!ready)
			thread_queue_remove(&readyQueue, prio, thread->base.uid);
	}
	else if (ready)
	{
		if (is_running(thread))
			thread_queue_push_front(&readyQueue, prio, thread->base.uid);
		else
			thread_queue_push_back(&readyQueue, prio, thread->base.uid);
		thread->nt.status = THREADSTATUS_READY;
	}
}

/* The running thread isn't in the queue. Before another one runs, it goes back in. */
static void requeue_current(void)
{
	if (currentThreadPtr && is_running(currentThreadPtr))
		change_ready_state(currentThreadPtr, true);
}

static void change_thread_state(PSPThread *thread, u32 status)
{
	if (!thread || thread->nt.status == status)
		return;

	if (!dispatchEnabled && thread == currentThreadPtr && status != THREADSTATUS_RUNNING)
	{
		ERROR_LOG(LOG_sceKernel, "Dispatching suspended, not changing thread state");
		return;
	}

	/* TODO: JPSCP has many conditions here, like removing wait timeout actions etc. */

	change_ready_state(thread, (status & THREADSTATUS_READY) != 0);
	thread->nt.status = status;

	if (status == THREADSTATUS_WAIT && thread->nt.waitType == WAITTYPE_NONE)
		ERROR_LOG(LOG_sceKernel, "Waittype none not allowed here");
}

static void resume_from_wait(PSPThread *t)
{
	t->nt.status &= ~THREADSTATUS_WAIT;
	t->waitPausedForCallback = false;
	if ((t->nt.status & (THREADSTATUS_SUSPEND | THREADSTATUS_DORMANT | THREADSTATUS_DEAD)) == 0)
		change_ready_state(t, true);

	/* Non-waiting threads do not process callbacks. */
	t->isProcessingCallbacks = false;
}

/* Calls into the game */

static mips_call_t *get_mips_call(u32 id)
{
	int i;

	/* The one that is looked for is one of the last. */
	for (i = mipsCallCount - 1; i >= 0; i--)
	{
		if (mipsCalls[i].id == id)
			return &mipsCalls[i];
	}
	return NULL;
}

static mips_call_t *add_mips_call(void)
{
	mips_call_t *call;

	if (mipsCallCount == mipsCallCapacity)
	{
		const int capacity = mipsCallCapacity ? mipsCallCapacity * 2 : 16;
		mips_call_t *more  = (mips_call_t *)realloc(mipsCalls, capacity * sizeof(*more));

		if (!more)
			return NULL;
		mipsCalls        = more;
		mipsCallCapacity = capacity;
	}
	call = &mipsCalls[mipsCallCount++];
	memset(call, 0, sizeof(*call));
	return call;
}

static void remove_mips_call(mips_call_t *call)
{
	const int i = (int)(call - mipsCalls);

	mipsCallCount--;
	memmove(call, call + 1, (mipsCallCount - i) * sizeof(*call));
}

static void after_do_state(PointerWrap *p, mips_call_t *call, int type)
{
	if (type == actionAfterCallback)
	{
		call->after = AFTER_CALLBACK;
		if (!state_section(p, "ActionAfterCallback", 1, 1))
			return;
		STATE_DO(p, call->after_cb);
		state_section_end(p, "ActionAfterCallback");
	}
	else if (type == actionAfterExitCallback)
	{
		call->after = AFTER_EXIT_CALLBACK;
		if (state_section(p, "ActionAfterExitCallback", 1, 1))
			state_section_end(p, "ActionAfterExitCallback");
	}
	else if (type != 0)
		state_fail(p);
}

static int after_type(const mips_call_t *call)
{
	switch (call->after)
	{
	case AFTER_CALLBACK:      return actionAfterCallback;
	case AFTER_EXIT_CALLBACK: return actionAfterExitCallback;
	default:                  return 0;
	}
}

static void mips_call_do_state(PointerWrap *p, mips_call_t *call)
{
	/* No longer used. */
	u32 legacy[2];
	char tag[16];
	int type;

	STATE_DO(p, call->id);
	if (!state_section(p, "MipsCall", 1, 1))
		return;
	STATE_DO(p, call->entryPoint);
	STATE_DO(p, call->cbId);
	STATE_DO(p, call->args);
	STATE_DO(p, call->numArgs);
	if (call->numArgs < 0 || call->numArgs > (int)ARRAY_SIZE(call->args))
	{
		call->numArgs = 0;
		state_fail(p);
	}
	memset(legacy, 0, sizeof(legacy));
	STATE_DO(p, legacy);
	STATE_DO(p, call->savedPc);
	STATE_DO(p, call->savedV0);
	STATE_DO(p, call->savedV1);
	strcpy(tag, "callAddress");
	state_string(p, tag, sizeof(tag));
	STATE_DO(p, call->savedId);
	STATE_DO(p, call->reschedAfter);

	type = call->has_thread ? actionAfterMipsCall : after_type(call);
	STATE_DO(p, type);
	if (type != 0 && type == actionAfterMipsCall)
	{
		call->has_thread = true;
		if (!state_section(p, "ActionAfterMipsCall", 1, 1))
			return;
		STATE_DO(p, call->threadID);
		STATE_DO(p, call->status);
		STATE_DO(p, call->waitType);
		STATE_DO(p, call->waitID);
		STATE_DO(p, call->waitInfo);
		STATE_DO(p, call->isProcessingCallbacks);
		STATE_DO(p, call->currentCallbackId);
		if ((u32)call->waitType >= NUM_WAITTYPES)
		{
			call->waitType = WAITTYPE_NONE;
			state_fail(p);
		}
		type = after_type(call);
		STATE_DO(p, type);
		after_do_state(p, call, type);
		state_section_end(p, "ActionAfterMipsCall");
	}
	else
		after_do_state(p, call, type);
	state_section_end(p, "MipsCall");
}

static void mips_calls_do_state(PointerWrap *p)
{
	int count;
	int i;

	if (!state_section(p, "MipsCallManager", 1, 1))
		return;
	count = state_count(p, mipsCallCount, sizeof(u32));
	if (state_loading(p))
		mipsCallCount = 0;
	for (i = 0; i < count && !state_failed(p); i++)
	{
		mips_call_t *call = state_loading(p) ? add_mips_call() : &mipsCalls[i];

		if (!call)
		{
			state_fail(p);
			return;
		}
		mips_call_do_state(p, call);
	}
	STATE_DO(p, lastMipsCallId);
	state_section_end(p, "MipsCallManager");
}

/* How many callbacks the thread is running, nested in each other (on hardware, at most two.) */
static int callback_depth(const PSPThread *thread)
{
	int depth = 0;
	u32 id    = thread ? thread->currentMipscallId : 0;
	int i;

	for (i = 0; i <= mipsCallCount && id != 0 && id != NO_MIPS_CALL; i++)
	{
		const mips_call_t *call = get_mips_call(id);

		if (!call)
			break;
		if (call->cbId > 0)
			depth++;
		id = call->savedId;
	}
	return depth;
}

static bool can_execute_callback_now(const PSPThread *thread)
{
	int depth;

	if (inMipsCallReturn)
		return false;
	if (!thread)
		return true;
	depth = callback_depth(thread);
	/* Not in the middle of some other mipscall. */
	if (depth == 0)
		return thread->currentMipscallId == 0 || thread->currentMipscallId == NO_MIPS_CALL;
	/* A thread inside a callback runs its own pending callbacks nested, from a CB wait, but only
	 * one level deep: going deeper hangs the thread on hardware. */
	return depth == 1;
}

static bool execute_mips_call(u32 callId, bool reschedAfter)
{
	PSPThread *cur    = currentThreadPtr;
	mips_call_t *call = get_mips_call(callId);
	u32 *r            = currentMIPS->r;
	u32 sp            = r[MIPS_REG_SP] - 32 * 4;
	int i;

	hleSkipDeadbeef();

	if (!cur || !call)
	{
		ERROR_LOG(LOG_sceKernel, "execute_mips_call(): Bad current thread or call");
		return false;
	}

	if (callback_depth(cur) > 1)
		WARN_LOG(LOG_sceKernel, "execute_mips_call(): Already two callbacks deep!");
	DEBUG_LOG(LOG_sceKernel, "Executing mipscall %i", callId);

	/* Grab some MIPS stack space. */
	if (!IsValidAddress(sp))
	{
		ERROR_LOG(LOG_sceKernel, "execute_mips_call(): Not enough free stack");
		return false;
	}

	/* Let's just save regs generously.  Better to be safe. */
	r[MIPS_REG_SP] = sp;
	for (i = MIPS_REG_A0; i <= MIPS_REG_T7; i++)
		WriteOrException_U32(r[i], sp + i * 4);
	WriteOrException_U32(r[MIPS_REG_T8], sp + MIPS_REG_T8 * 4);
	WriteOrException_U32(r[MIPS_REG_T9], sp + MIPS_REG_T9 * 4);
	WriteOrException_U32(r[MIPS_REG_RA], sp + MIPS_REG_RA * 4);

	/* Save the few regs that need saving */
	call->savedPc      = mips_pc();
	call->savedV0      = r[MIPS_REG_V0];
	call->savedV1      = r[MIPS_REG_V1];
	call->savedId      = cur->currentMipscallId;
	call->reschedAfter = reschedAfter;

	validate_target(call->entryPoint);

	/* Set up the new state */
	mips_set_pc(call->entryPoint);
	r[MIPS_REG_RA]         = cbReturnHackAddr;
	cur->currentMipscallId = callId;
	for (i = 0; i < call->numArgs; i++)
		r[MIPS_REG_A0 + i] = call->args[i];
	return true;
}

static void begin_callback(PSPThread *thread)
{
	const wait_type_funcs_t *funcs = &waitTypeFuncs[thread->nt.waitType];

	if (funcs->beginFunc)
		funcs->beginFunc(thread->base.uid, thread->currentCallbackId);
	else
		ERROR_LOG(LOG_HLE, "Missing begin/restore funcs for wait type %d", thread->nt.waitType);
}

/* Without a thread, it is the current one's. cbId is 0 if it isn't a callback. */
static void call_address(PSPThread *thread, u32 entryPoint, const u32 *args, int numArgs, bool reschedAfter, SceUID cbId)
{
	mips_call_t *call;
	u32 callId;

	if (!thread || is_stopped(thread))
		WARN_LOG(LOG_sceKernel, "Running mipscall on dormant thread");

	call = add_mips_call();
	if (!call)
		return;
	call->entryPoint = entryPoint;
	call->numArgs    = numArgs;
	call->cbId       = cbId;
	memcpy(call->args, args, numArgs * sizeof(*args));
	if (cbId > 0)
	{
		call->after    = AFTER_CALLBACK;
		call->after_cb = cbId;
	}
	callId   = ++lastMipsCallId;
	call->id = callId;

	if (thread)
	{
		call->has_thread            = true;
		call->threadID              = thread->base.uid;
		call->status                = thread->nt.status;
		call->waitType              = thread->nt.waitType;
		call->waitID                = thread->nt.waitID;
		call->waitInfo              = thread->waitInfo;
		call->isProcessingCallbacks = thread->isProcessingCallbacks;
		call->currentCallbackId     = thread->currentCallbackId;

		if (thread->nt.waitType != WAITTYPE_NONE)
		{
			/* If it's a callback, tell the wait to stop.  A thread that already returned from its
			 * wait keeps a stale waitType until it's switched out, so check that it's waiting. */
			if (cbId > 0 && is_waiting(thread))
			{
				/* It can be paused already since the callback was notified. */
				if (thread->waitPausedForCallback)
					thread->waitPausedForCallback = false;
				else
					begin_callback(thread);
			}

			/* Release thread from waiting */
			thread->nt.waitType = WAITTYPE_NONE;
		}

		if (cbId > 0)
		{
			/* A wait paused by a callback nested in this one is keyed by this callback's id. */
			thread->currentCallbackId = cbId;
			/* Only a CB wait inside the callback processes callbacks, not the one it interrupted. */
			thread->isProcessingCallbacks = false;
		}

		change_thread_state(thread, THREADSTATUS_READY);
	}

	if ((!thread || thread == currentThreadPtr) && can_execute_callback_now(currentThreadPtr))
	{
		thread = currentThreadPtr;
		change_thread_state(thread, THREADSTATUS_RUNNING);
		if (execute_mips_call(callId, reschedAfter))
			return;
	}

	if (thread)
	{
		DEBUG_LOG(LOG_sceKernel, "Making mipscall pending on thread");
		uid_list_add(&thread->pendingMipsCalls, callId);
	}
	else
		WARN_LOG(LOG_sceKernel, "Ignoring mispcall on NULL/deleted thread");
}

static void run_after_call(const mips_call_t *call)
{
	PSPThread *thread = call->has_thread ? find_thread(call->threadID) : NULL;
	PSPCallback *cb;
	u32 error;

	if (thread)
	{
		/* Resume waiting after a callback, but not from terminate/delete. */
		if ((thread->nt.status & (THREADSTATUS_DEAD | THREADSTATUS_DORMANT)) == 0)
		{
			change_ready_state(thread, (call->status & THREADSTATUS_READY) != 0);
			thread->nt.status = call->status;
		}
		thread->nt.waitType           = call->waitType;
		thread->nt.waitID             = call->waitID;
		thread->waitInfo              = call->waitInfo;
		thread->isProcessingCallbacks = call->isProcessingCallbacks;
		thread->currentCallbackId     = call->currentCallbackId;
	}

	if (call->after == AFTER_EXIT_CALLBACK)
	{
		INFO_LOG(LOG_sceKernel, "Exit callback returned (v0 = %08x). Powering down.", currentMIPS->r[MIPS_REG_V0]);
		/* The callback may have already powered down by calling sceKernelExitGame - that's fine. */
		Core_Stop();
	}
	if (call->after != AFTER_CALLBACK)
		return;

	cb = get_callback(call->after_cb, &error);
	if (!cb)
		return;
	/* Check for other callbacks to run (including ones this callback scheduled.) */
	thread = find_thread(cb->nc.threadId);
	if (thread)
		check_thread_callbacks(thread, true);

	DEBUG_LOG(LOG_sceKernel, "Left callback %i - %s", call->after_cb, cb->nc.name);
	/* Callbacks that don't return 0 are deleted. But should this be done here? */
	if (currentMIPS->r[MIPS_REG_V0] != 0)
	{
		DEBUG_LOG(LOG_sceKernel, "Callback returned non-zero, gets deleted!");
		kernel_object_destroy(call->after_cb, &kernel_callback_type);
	}
}

void __KernelReturnFromMipsCall(void)
{
	PSPThread *cur = currentThreadPtr;
	u32 *r         = currentMIPS->r;
	const u32 sp   = r[MIPS_REG_SP];
	mips_call_t *found;
	mips_call_t call;
	int i;

	hleSkipDeadbeef();

	found = cur ? get_mips_call(cur->currentMipscallId) : NULL;
	if (!found)
	{
		ERROR_LOG(LOG_sceKernel, "__KernelReturnFromMipsCall(): Bad current thread or call");
		hleNoLogVoid();
		return;
	}
	call = *found;
	remove_mips_call(found);

	DEBUG_LOG(LOG_sceKernel, "__KernelReturnFromMipsCall(), returned %08x", r[MIPS_REG_V0]);

	/* TODO: Should also save/restore wait state here? */
	inMipsCallReturn = true;
	run_after_call(&call);
	inMipsCallReturn = false;

	if (!IsValid4AlignedRange(sp, 32 * 4))
	{
		/* We're really screwed. */
		Core_MemoryExceptionHLE(sp, 4, MEMORY_EXCEPTION_HLE_READ);
		hleNoLogVoid();
		return;
	}

	for (i = MIPS_REG_A0; i <= MIPS_REG_T7; i++)
		r[i] = ReadUnchecked_U32(sp + i * 4);
	r[MIPS_REG_T8] = ReadUnchecked_U32(sp + MIPS_REG_T8 * 4);
	r[MIPS_REG_T9] = ReadUnchecked_U32(sp + MIPS_REG_T9 * 4);
	r[MIPS_REG_RA] = ReadUnchecked_U32(sp + MIPS_REG_RA * 4);
	r[MIPS_REG_SP] = sp + 32 * 4;

	validate_target(call.savedPc);

	mips_set_pc(call.savedPc);
	/* This is how we set the return value. */
	r[MIPS_REG_V0]         = call.savedV0;
	r[MIPS_REG_V1]         = call.savedV1;
	cur->currentMipscallId = call.savedId;

	if (cur->nt.waitType != WAITTYPE_NONE && is_waiting(cur) && call.cbId > 0)
	{
		if (waitTypeFuncs[cur->nt.waitType].endFunc)
			waitTypeFuncs[cur->nt.waitType].endFunc(cur->base.uid, cur->currentCallbackId);
		else
			ERROR_LOG(LOG_HLE, "Missing begin/restore funcs for wait type %d", cur->nt.waitType);
	}

	/* If the wait ended (or there was none), the thread never gave up the CPU, so it shouldn't
	 * queue behind threads of the same priority. */
	if (is_ready(cur))
		change_thread_state(cur, THREADSTATUS_RUNNING);

	/* yeah! back in the real world, let's keep going. Should we process more callbacks? */
	if (!execute_pending_calls(cur, call.reschedAfter))
	{
		/* Sometimes, we want to stay on the thread. */
		if (call.reschedAfter || (cur->nt.status & (THREADSTATUS_READY | THREADSTATUS_RUNNING)) == 0)
			__KernelReSchedule("return from callback");

		/* Now seems like a good time to clear out any pending deletes. */
		for (i = 0; i < pendingDeleteThreads.count; i++)
			kernel_object_destroy(pendingDeleteThreads.ids[i], &kernel_thread_type);
		pendingDeleteThreads.count = 0;
	}
	hleNoLogVoid();
}

/* The thread must be the current one, passed to avoid perf cost of a lookup. */
static bool execute_pending_calls(PSPThread *thread, bool reschedAfter)
{
	u32 callId;

	if (thread->pendingMipsCalls.count == 0 || !can_execute_callback_now(thread))
		return false;

	callId = thread->pendingMipsCalls.ids[0];
	uid_list_remove_at(&thread->pendingMipsCalls, 0);
	return execute_mips_call(callId, reschedAfter);
}

/* The rest of the scheduler */

static PSPThread *best_busy_thread(void)
{
	PSPThread *best = NULL;
	int i           = 0;

	/* Also drops entries for threads that stopped waiting (terminated, say.) */
	while (i < busyCount)
	{
		PSPThread *t = find_thread(busySyscalls[i].threadID);

		if (!t || !is_waiting_for(t, WAITTYPE_HLEDELAY, BUSY_SYSCALL_WAIT_ID))
		{
			if (busySyscalls[i].counting)
				coretiming_unschedule(eventBusySyscallDone, busySyscalls[i].threadID);
			busyCount--;
			memmove(&busySyscalls[i], &busySyscalls[i + 1], (busyCount - i) * sizeof(*busySyscalls));
			continue;
		}
		if (!best || t->nt.currentPriority < best->nt.currentPriority)
			best = t;
		i++;
	}
	return best;
}

/* A syscall that keeps the CPU busy for a long time, like sceKernelCreateThread filling a big
 * stack. The kernel runs it with interrupts on, so a better thread that wakes meanwhile preempts
 * it, and the time that thread takes doesn't count towards the syscall. Worse threads don't get a
 * look in. (tests/threads/scheduling/preemptsyscall.) Modelled as a wait that only an idle thread
 * may stand in for, whose countdown only runs while one does. */
static void update_busy_syscalls(const PSPThread *target)
{
	const PSPThread *best;
	bool idle_stands_in;
	int i;

	if (busyCount == 0)
		return;
	best           = best_busy_thread();
	idle_stands_in = target && is_idle_thread(target->base.uid);
	for (i = 0; i < busyCount; i++)
	{
		busy_syscall_t *busy = &busySyscalls[i];
		const bool counts    = idle_stands_in && best && busy->threadID == best->base.uid;

		if (counts && !busy->counting)
			coretiming_schedule(busy->remainingCycles, eventBusySyscallDone, busy->threadID);
		else if (!counts && busy->counting)
		{
			const s64 left = coretiming_unschedule(eventBusySyscallDone, busy->threadID);

			busy->remainingCycles = left > 0 ? left : 0;
		}
		busy->counting = counts;
	}
}

static void busy_syscall_done(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	PSPThread *t          = find_thread(threadID);
	int i;

	(void)cyclesLate;
	for (i = 0; i < busyCount; i++)
	{
		if (busySyscalls[i].threadID == threadID)
		{
			busyCount--;
			memmove(&busySyscalls[i], &busySyscalls[i + 1], (busyCount - i) * sizeof(*busySyscalls));
			break;
		}
	}
	if (t && is_waiting_for(t, WAITTYPE_HLEDELAY, BUSY_SYSCALL_WAIT_ID))
	{
		__KernelResumeThreadFromWait(threadID, t->waitInfo.waitValue);
		/* It never gave up the CPU, so it goes back ahead of threads of the same priority. */
		if (t->nt.status == THREADSTATUS_READY)
		{
			thread_queue_remove(&readyQueue, t->nt.currentPriority, threadID);
			thread_queue_push_front(&readyQueue, t->nt.currentPriority, threadID);
		}
		__KernelReSchedule("busy syscall done");
	}
}

static bool reserve_busy(int count)
{
	busy_syscall_t *more;

	if (count <= busyCapacity)
		return true;
	more = (busy_syscall_t *)realloc(busySyscalls, count * 2 * sizeof(*more));
	if (!more)
		return false;
	busySyscalls = more;
	busyCapacity = count * 2;
	return true;
}

u32 __KernelBusyDelayResult(u32 result, int cycles, const char *reason)
{
	if (cycles <= 0 || !__KernelIsDispatchEnabled() || __IsInInterrupt() || !reserve_busy(busyCount + 1))
	{
		hleEatCycles(cycles);
		return result;
	}
	busySyscalls[busyCount].threadID        = currentThread;
	busySyscalls[busyCount].remainingCycles = cycles;
	busySyscalls[busyCount].counting        = false;
	busyCount++;
	__KernelWaitCurThread(WAITTYPE_HLEDELAY, BUSY_SYSCALL_WAIT_ID, result, 0, false, reason);
	return result;
}

/* An idle thread that is ready, for a busy syscall. */
static PSPThread *take_idle_thread(void)
{
	int i;

	for (i = 0; i < 2; i++)
	{
		PSPThread *idle = find_thread(threadIdleID[i]);

		if (idle && idle->nt.status == THREADSTATUS_READY)
		{
			thread_queue_remove(&readyQueue, idle->nt.currentPriority, threadIdleID[i]);
			return idle;
		}
	}
	return NULL;
}

/* Returns NULL if the current thread is fine. */
static PSPThread *next_thread(void)
{
	/* If the current thread is running, it's a valid candidate. */
	PSPThread *cur        = currentThreadPtr && is_running(currentThreadPtr) ? currentThreadPtr : NULL;
	/* A busy syscall keeps the CPU unless something better wants it. An idle thread stands in. */
	const PSPThread *busy = busyCount > 0 ? best_busy_thread() : NULL;
	SceUID best;

	if (busy)
	{
		const PSPThread *ready = find_thread(thread_queue_peek(&readyQueue));
		const bool cur_is_idle = cur && is_idle_thread(currentThread);

		if (!(ready && ready->nt.currentPriority < busy->nt.currentPriority) &&
			!(cur && !cur_is_idle && cur->nt.currentPriority < busy->nt.currentPriority))
		{
			PSPThread *idle;

			if (cur_is_idle)
				return NULL;
			idle = take_idle_thread();
			if (idle)
			{
				requeue_current();
				return idle;
			}
		}
	}

	if (cur)
	{
		best = thread_queue_pop_better(&readyQueue, cur->nt.currentPriority);
		if (best != 0)
			requeue_current();
	}
	else
	{
		best = thread_queue_pop(&readyQueue);
		if (best == 0)
		{
			const PSPThread *idle0 = find_thread(threadIdleID[0]);
			const PSPThread *idle1 = find_thread(threadIdleID[1]);

			/* Something horrible happened to the idle threads.
			 * Let's try to get back on track, if possible. */
			ERROR_LOG(LOG_sceKernel, "Failed to reschedule: out of threads on queue (%d, %d)", idle0 ? (int)idle0->nt.status : -1, idle1 ? (int)idle1->nt.status : -1);
			best = threadIdleID[1];
		}
	}
	return best != 0 ? find_thread(best) : NULL;
}

static void switch_context(PSPThread *target, const char *reason)
{
	PSPThread *cur       = currentThreadPtr;
	const SceUID old     = currentThread;
	const u32 oldPC      = mips_pc();
	const bool from_idle = is_idle_thread(old);
	const bool to_idle   = is_idle_thread(target->base.uid);
	/* Everything since the previous switch was spent running the outgoing thread, so bill it to
	 * that thread's runForClocks before we change over. This is the only field that tells a game
	 * how much time a thread has actually had, and it used to always read back as zero: Crazy
	 * Taxi: Fare Wars samples its mp3 thread's run time once a second through
	 * sceKernelReferThreadStatus, and when it never advanced the game decided playback was wedged
	 * and restarted the track, roughly once a second, forever. */
	const u64 now        = coretiming_us();

	/* It might just have been deleted. */
	if (cur)
	{
		if (now > lastContextSwitchUs)
		{
			const u64 total = (((u64)cur->nt.runForClocks[1] << 32) | cur->nt.runForClocks[0]) + (now - lastContextSwitchUs);

			cur->nt.runForClocks[0] = (u32)total;
			cur->nt.runForClocks[1] = (u32)(total >> 32);
		}
		__KernelSaveContext(&cur->context, (cur->nt.attr & PSP_THREAD_ATTR_VFPU) != 0);
		/* Normally this is taken care of in next_thread(). */
		requeue_current();
	}
	lastContextSwitchUs = now;

	set_current_thread(target);
	change_ready_state(target, false);
	target->nt.status = (target->nt.status | THREADSTATUS_RUNNING) & ~THREADSTATUS_READY;
	__KernelLoadContext(&target->context, (target->nt.attr & PSP_THREAD_ATTR_VFPU) != 0);

	if (!(from_idle && to_idle))
	{
		DEBUG_LOG(LOG_sceKernel, "Context switch: %i -> %i %s (pc: %08x->%08x, %s)", old, currentThread, target->nt.name, oldPC, mips_pc(), reason);

		/* Switching threads eats some cycles. Between two threads it's about 5us: rotating the ready
		 * queue to an equal thread, or waking a better one and having it block again, each take
		 * 7-10us on hardware including the calls themselves (pspautotests threads/scheduling/handoff). */
		mips_eat_cycles(from_idle || to_idle ? 1200 : 1150);
	}

	update_busy_syscalls(target);

	/* No longer waiting. */
	target->nt.waitType = WAITTYPE_NONE;
	target->nt.waitID   = 0;

	execute_pending_calls(target, true);
}

/* Checks for callbacks on all threads */
static void check_callbacks(void)
{
	bool processed    = false;
	u32 best_priority = 0xFFFFFFFF;
	const PSPThread *ready;
	int i;

	/* Let's not check every thread all the time, callbacks are fairly uncommon. */
	if (readyCallbacksCount == 0)
		return;
	if (readyCallbacksCount < 0)
		ERROR_LOG(LOG_sceKernel, "readyCallbacksCount became negative: %i", readyCallbacksCount);
	if (__IsInInterrupt() || !__KernelIsDispatchEnabled())
		return;

	/* A waiting thread takes its callbacks when it would get to run: only if its priority beats
	 * the running thread and every ready one. The rest stay pending (and can still be counted or
	 * canceled.) */
	if (currentThreadPtr && is_running(currentThreadPtr))
		best_priority = currentThreadPtr->nt.currentPriority;
	ready = find_thread(thread_queue_peek(&readyQueue));
	if (ready && (u32)ready->nt.currentPriority < best_priority)
		best_priority = ready->nt.currentPriority;

	for (i = 0; i < threadqueue.count; i++)
	{
		PSPThread *thread = find_thread(threadqueue.ids[i]);

		if (!thread || !is_waiting(thread))
			continue;
		if (thread != currentThreadPtr && (u32)thread->nt.currentPriority >= best_priority)
			continue;
		if (!can_execute_callback_now(thread))
			continue;
		if (check_thread_callbacks(thread, false))
			processed = true;
		else if (thread->waitPausedForCallback)
		{
			/* Its turn came, but the callbacks were canceled meanwhile: back to the wait, which
			 * may well be satisfied by now. */
			thread->waitPausedForCallback = false;
			if (waitTypeFuncs[thread->nt.waitType].endFunc)
				waitTypeFuncs[thread->nt.waitType].endFunc(thread->base.uid, thread->currentCallbackId);
		}
	}

	if (processed)
	{
		if (currentThreadPtr)
			execute_pending_calls(currentThreadPtr, true);
		else
			ERROR_LOG(LOG_sceKernel, "No current thread in check_callbacks!");
	}
}

void __KernelReSchedule(const char *reason)
{
	const SceUID handoff = startThreadHandoff;
	PSPThread *next;

	startThreadHandoff = 0;

	/* First, let's check if there are any pending callbacks to trigger.
	 * TODO: Could probably take this out of __KernelReSchedule() which is a bit hot. */
	check_callbacks();

	/* Execute any pending events while we're doing scheduling. */
	coretiming_advance();
	/* Threads don't get changed within interrupts or while dispatch is disabled. */
	if (__IsInInterrupt() || !__KernelIsDispatchEnabled())
		return;

	next = handoff != 0 ? find_thread(handoff) : NULL;
	if (next && next->nt.status == THREADSTATUS_READY)
		thread_queue_remove(&readyQueue, next->nt.currentPriority, handoff);
	else
		next = next_thread();
	if (next)
		switch_context(next, reason);
}

void __KernelReScheduleCallbacks(const char *reason)
{
	PSPThread *thread = currentThreadPtr;
	const SceUID uid  = currentThread;

	if (thread)
		thread->isProcessingCallbacks = true;
	__KernelReSchedule(reason);
	if (thread && thread == currentThreadPtr && uid == currentThread && is_running(thread))
		thread->isProcessingCallbacks = false;
}

bool __KernelSwitchOffThread(const char *reason)
{
	PSPThread *idle;

	if (is_idle_thread(currentThread))
		return false;

	requeue_current();

	/* Idle 0 chosen entirely arbitrarily. */
	idle = find_thread(threadIdleID[0]);
	if (!idle)
	{
		ERROR_LOG(LOG_sceKernel, "Unable to switch to idle thread.");
		return false;
	}
	hleSkipDeadbeef();
	switch_context(idle, reason ? reason : "switch off thread");
	return true;
}

bool __KernelSwitchToThread(SceUID threadID, const char *reason)
{
	PSPThread *t;

	if (!is_idle_thread(currentThread))
	{
		ERROR_LOG(LOG_sceKernel, "__KernelSwitchToThread used when already on a thread.");
		return false;
	}
	if (currentThread == threadID)
		return false;

	t = find_thread(threadID);
	if (!t)
	{
		ERROR_LOG(LOG_sceKernel, "__KernelSwitchToThread: %x doesn't exist", threadID);
		hleReSchedule("switch to deleted thread");
		return false;
	}
	if (!is_ready(t) && !is_running(t))
	{
		hleReSchedule("switch to waiting thread");
		return false;
	}

	requeue_current();
	validate_target(t->context.pc);
	switch_context(t, reason ? reason : "switch to thread");
	return true;
}

void __KernelIdle(void)
{
	/* Don't skip 0xDEADBEEF here, this is called directly bypassing CallSyscall().
	 * That means the hle flag would stick around until the next call. */

	coretiming_idle();
	/* We Advance within __KernelReSchedule(), so anything that has now happened after idle
	 * will be triggered properly upon reschedule. */
	__KernelReSchedule("idle");
}

void __KernelSaveContext(PSPThreadContext *ctx, bool vfpuEnabled)
{
	mips_save_context(ctx, vfpuEnabled);
}

void __KernelLoadContext(const PSPThreadContext *ctx, bool vfpuEnabled)
{
	validate_target(ctx->pc);
	mips_load_context(ctx, vfpuEnabled);
}

void __KernelResetContext(PSPThreadContext *ctx)
{
	int i;

	memset(ctx, 0, sizeof(*ctx));
	for (i = 1; i < 32; i++)
		ctx->r[i] = 0xDEADBEEF;
	for (i = 0; i < 32; i++)
		ctx->f[i] = 0x7f800001;
	for (i = 0; i < 128; i++)
		ctx->v[i] = 0x7f800001;
	ctx->vfpuCtrl[VFPU_CTRL_SPREFIX] = 0xe4; /* neutral */
	ctx->vfpuCtrl[VFPU_CTRL_TPREFIX] = 0xe4; /* neutral */
	ctx->vfpuCtrl[VFPU_CTRL_DPREFIX] = 0x0;  /* neutral */
	ctx->vfpuCtrl[VFPU_CTRL_CC]      = 0x3f;
	ctx->vfpuCtrl[VFPU_CTRL_REV]     = 0x7772ceab;
	ctx->vfpuCtrl[VFPU_CTRL_RCX0]    = 0x3f800001;
	ctx->vfpuCtrl[VFPU_CTRL_RCX1]    = 0x3f800002;
	ctx->vfpuCtrl[VFPU_CTRL_RCX2]    = 0x3f800004;
	ctx->vfpuCtrl[VFPU_CTRL_RCX3]    = 0x3f800008;
	ctx->vfpuCtrl[VFPU_CTRL_RCX4]    = 0x3f800000;
	ctx->vfpuCtrl[VFPU_CTRL_RCX5]    = 0x3f800000;
	ctx->vfpuCtrl[VFPU_CTRL_RCX6]    = 0x3f800000;
	ctx->vfpuCtrl[VFPU_CTRL_RCX7]    = 0x3f800000;
	ctx->fcr31 = 0x00000e00;
	ctx->hi    = 0xDEADBEEF;
	ctx->lo    = 0xDEADBEEF;
}

/* Waits */

static void delay_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	const SceUID key = prevCallbackId == 0 ? threadID : prevCallbackId;
	u32 error;

	if (__KernelGetWaitID(threadID, WAITTYPE_DELAY, &error) != threadID)
	{
		WARN_LOG(LOG_sceKernel, "sceKernelDelayThreadCB: beginning callback with bad wait?");
		return;
	}
	if (!wait_list_is_paused(&delay_waits, &pausedDelays, key))
	{
		const s64 left = coretiming_unschedule(eventScheduledWakeup, threadID);

		wait_list_pause(&delay_waits, &pausedDelays, key, threadID, coretiming_ticks() + left);
	}
	DEBUG_LOG(LOG_sceKernel, "sceKernelDelayThreadCB: Suspending delay for callback");
}

static void delay_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	const SceUID key = prevCallbackId == 0 ? threadID : prevCallbackId;
	SceUID waiter;
	u64 deadline;
	s64 left;

	if (!wait_list_unpause(&delay_waits, &pausedDelays, key, threadID, &waiter, &deadline))
	{
		/* This probably should not happen. */
		WARN_LOG(LOG_sceKernel, "sceKernelDelayThreadCB: cannot find delay deadline");
		__KernelResumeThreadFromWait(threadID, 0);
		return;
	}

	/* TODO: Don't wake up if __KernelCurHasReadyCallbacks()? */

	left = deadline - coretiming_ticks();
	if (left < 0)
		__KernelResumeThreadFromWait(threadID, 0);
	else
	{
		coretiming_schedule(left, eventScheduledWakeup, threadID);
		DEBUG_LOG(LOG_sceKernel, "sceKernelDelayThreadCB: Resuming delay after callback");
	}
}

static void sleep_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	(void)threadID;
	(void)prevCallbackId;
	DEBUG_LOG(LOG_sceKernel, "sceKernelSleepThreadCB: Suspending sleep for callback");
}

static void sleep_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	PSPThread *thread = find_thread(threadID);

	(void)prevCallbackId;
	if (!thread)
	{
		/* This probably should not happen. */
		WARN_LOG(LOG_sceKernel, "sceKernelSleepThreadCB: thread deleted?");
		return;
	}

	/* TODO: Don't wake up if __KernelCurHasReadyCallbacks()? */

	if (thread->nt.wakeupCount > 0)
	{
		thread->nt.wakeupCount--;
		DEBUG_LOG(LOG_sceKernel, "sceKernelSleepThreadCB: resume from callback, wakeupCount decremented to %i", thread->nt.wakeupCount);
		__KernelResumeThreadFromWait(threadID, 0);
	}
	else
		DEBUG_LOG(LOG_sceKernel, "sceKernelSleepThreadCB: Resuming sleep after callback");
}

static bool unlock_thread_end(KernelObject *o, void *waiter, int result, bool *woke)
{
	const PSPThread *t    = (const PSPThread *)o;
	const SceUID threadID = *(const SceUID *)waiter;

	(void)result;
	if (!wait_verify(threadID, WAITTYPE_THREADEND, o->uid))
		return true;
	if (t->nt.status != THREADSTATUS_DORMANT)
		return false;
	wait_resume(threadID, t->nt.exitStatus);
	*woke = true;
	return true;
}

static void thread_end_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_begin_callback(&thread_end_waits, threadID, prevCallbackId) == WAIT_CB_SUCCESS)
		DEBUG_LOG(LOG_sceKernel, "sceKernelWaitThreadEndCB: Suspending wait for callback");
	else
		WARN_LOG(LOG_sceKernel, "sceKernelWaitThreadEndCB: beginning callback with bad wait id?");
}

static void thread_end_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	if (wait_end_callback(&thread_end_waits, threadID, prevCallbackId, unlock_thread_end) == WAIT_CB_RESUMED_WAIT)
		DEBUG_LOG(LOG_sceKernel, "sceKernelWaitThreadEndCB: Resuming wait from callback");
}

static void thread_end_timeout(u64 userdata, int cyclesLate)
{
	(void)cyclesLate;
	wait_timed_out(&thread_end_waits, (SceUID)userdata);
}

static void scheduled_wakeup(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	u32 error;

	(void)cyclesLate;
	if (__KernelGetWaitID(threadID, WAITTYPE_DELAY, &error) == threadID)
	{
		__KernelResumeThreadFromWait(threadID, 0);
		__KernelReSchedule("thread delay finished");
	}
}

/* One event times out every kernel object wait (the thread only has one wait at a time), and hands
 * over to the timeout function registered for the thread's wait type. */
static void wait_timeout_fired(u64 userdata, int cyclesLate)
{
	const PSPThread *thread = find_thread((SceUID)userdata);

	if (thread && waitTypeFuncs[thread->nt.waitType].timeoutFunc)
		waitTypeFuncs[thread->nt.waitType].timeoutFunc(userdata, cyclesLate);
}

static void cancel_wakeup(SceUID threadID)
{
	coretiming_unschedule(eventScheduledWakeup, threadID);
}

static void cancel_wait_timeout(SceUID threadID)
{
	coretiming_unschedule(eventWaitTimeout, threadID);
}

void __KernelRegisterWaitTypeFuncs(WaitType type, WaitBeginCallbackFunc beginFunc, WaitEndCallbackFunc endFunc, WaitTimeoutFunc timeoutFunc)
{
	waitTypeFuncs[type].beginFunc   = beginFunc;
	waitTypeFuncs[type].endFunc     = endFunc;
	waitTypeFuncs[type].timeoutFunc = timeoutFunc;
}

void __KernelListenThreadEnd(ThreadCallback callback)
{
	if (threadEndListenerCount < (int)ARRAY_SIZE(threadEndListeners))
		threadEndListeners[threadEndListenerCount++] = callback;
	else
		ERROR_LOG(LOG_sceKernel, "Too many want to know when threads end");
}

int __KernelWaitTimeoutEvent(void)
{
	return eventWaitTimeout;
}

void __KernelRestoreOldWaitTimeoutEvent(int eventType, const char *name)
{
	coretiming_restore(eventType, name, wait_timeout_fired);
}

u32 __KernelGetWaitValue(SceUID threadID, u32 *error)
{
	const PSPThread *t = get_thread(threadID, error);

	if (t)
		return t->waitInfo.waitValue;
	ERROR_LOG(LOG_sceKernel, "__KernelGetWaitValue ERROR: thread %i", threadID);
	return 0;
}

u32 __KernelGetWaitTimeoutPtr(SceUID threadID, u32 *error)
{
	const PSPThread *t = get_thread(threadID, error);

	if (t)
		return t->waitInfo.timeoutPtr;
	ERROR_LOG(LOG_sceKernel, "__KernelGetWaitTimeoutPtr ERROR: thread %i", threadID);
	return 0;
}

SceUID __KernelGetWaitID(SceUID threadID, WaitType type, u32 *error)
{
	const PSPThread *t = get_thread(threadID, error);

	if (t)
		return t->nt.waitType == (s32)type ? t->nt.waitID : 0;
	ERROR_LOG(LOG_sceKernel, "__KernelGetWaitID ERROR: thread %i", threadID);
	return -1;
}

/* The thread, for its result to be set. */
static PSPThread *resume_thread(SceUID threadID, u32 *error)
{
	PSPThread *t = get_thread(threadID, error);

	if (t)
		resume_from_wait(t);
	else
		ERROR_LOG(LOG_sceKernel, "__KernelResumeThreadFromWait(%d): bad thread: %08x", threadID, *error);
	return t;
}

u32 __KernelResumeThreadFromWait(SceUID threadID, u32 retval)
{
	u32 error    = 0;
	PSPThread *t = resume_thread(threadID, &error);

	if (t)
		regs_of(t)[MIPS_REG_V0] = retval;
	return error;
}

u32 __KernelResumeThreadFromWait64(SceUID threadID, u64 retval)
{
	u32 error    = 0;
	PSPThread *t = resume_thread(threadID, &error);

	if (t)
	{
		regs_of(t)[MIPS_REG_V0] = (u32)retval;
		regs_of(t)[MIPS_REG_V1] = (u32)(retval >> 32);
	}
	return error;
}

/* False if the thread can't wait. */
static bool start_wait(WaitType type, SceUID waitID, u32 waitValue, u32 timeoutPtr)
{
	PSPThread *thread = currentThreadPtr;

	if (!dispatchEnabled)
	{
		WARN_LOG(LOG_sceKernel, "Ignoring wait, dispatching disabled... right thing to do?");
		return false;
	}
	if (!thread)
	{
		ERROR_LOG(LOG_sceKernel, "Ignoring wait, there is no thread");
		return false;
	}

	if (is_waiting(thread))
		WARN_LOG(LOG_sceKernel, "Waiting thread for %d that was already waiting for %d", type, thread->nt.waitType);
	thread->nt.waitID   = waitID;
	thread->nt.waitType = type;
	change_thread_state(thread, THREADSTATUS_WAIT | (thread->nt.status & THREADSTATUS_SUSPEND));
	thread->nt.numReleases++;
	thread->waitInfo.waitValue  = waitValue;
	thread->waitInfo.timeoutPtr = timeoutPtr;
	return true;
}

/* makes the current thread wait for an event */
void __KernelWaitCurThread(WaitType type, SceUID waitID, u32 waitValue, u32 timeoutPtr, bool processCallbacks, const char *reason)
{
	if (!start_wait(type, waitID, waitValue, timeoutPtr))
		return;
	currentThreadPtr->hasWaited = true;
	if (!reason)
		reason = "started wait";
	if (processCallbacks)
		hle_reschedule_callbacks(reason);
	else
		hleReSchedule(reason);
}

void __KernelWaitCallbacksCurThread(WaitType type, SceUID waitID, u32 waitValue, u32 timeoutPtr)
{
	if (start_wait(type, waitID, waitValue, timeoutPtr))
		__KernelForceCallbacks();
}

/* On hardware these outcomes depend on the phase of the clock. We go with the likelier one, except
 * that always taking a likely-but-not-certain one could lock a polling loop into never yielding.
 * Those are true for the given share of calls, spread evenly: 60 is true three times in five. */
static bool chance(int percent)
{
	if (percent < 50)
		return false;
	if (percent >= 100)
		return true;
	chanceAccumulator += percent;
	if (chanceAccumulator < 100)
		return false;
	chanceAccumulator -= 100;
	return true;
}

/* How a wait's timeout plays out on hardware (pspautotests threads/scheduling/waittimeouts). The
 * deadline is taken, and the alarm set up a moment later. If the deadline has passed by then, the
 * wait fails with SCE_KERNEL_ERROR_WAIT_TIMEOUT at once, without giving up the CPU or writing the
 * timeout back. For most calls that happens about 85% of the time for 0us, half the time for 1us,
 * 15% for 2us and never from 3us on. sceKernelAllocateVpl does more first: always up to 1us, then
 * about 17% less per us. Longer ones end max(timeout, 205us) plus about 35us after the call. The
 * deadline is taken late in the call, so the time left written back when something else ends the
 * wait counts from there. */
bool __KernelWaitTimesOutAtOnce(u32 timeoutPtr, int basePercent, int stepPercent)
{
	u32 micro;

	if (!IsValid4AlignedAddress(timeoutPtr))
		return false;
	micro = ReadUnchecked_U32(timeoutPtr);
	return chance(basePercent - (micro < 100 ? (int)micro : 100) * stepPercent);
}

void __KernelScheduleWaitTimeout(SceUID threadID, u32 timeoutPtr)
{
	u32 micro;

	if (timeoutPtr == 0)
		return;
	micro = ReadOrException_U32(timeoutPtr);
	coretiming_schedule(US_TO_CYCLES((s64)(micro > 205 ? micro : 205) + WAIT_TIMEOUT_DEADLINE_US + WAIT_TIMEOUT_LATENCY_US), eventWaitTimeout, threadID);
}

void __KernelWaitCurThreadWithTimeout(WaitType type, SceUID waitID, u32 waitValue, u32 timeoutPtr, bool processCallbacks, const char *reason)
{
	__KernelScheduleWaitTimeout(currentThread, timeoutPtr);
	__KernelWaitCurThread(type, waitID, waitValue, timeoutPtr, processCallbacks, reason);
}

/* What is asked about threads */

SceUID __KernelGetCurThread(void)
{
	return currentThread;
}

bool __KernelIsDispatchEnabled(void)
{
	/* Dispatch can never be enabled when interrupts are disabled. */
	return dispatchEnabled && __InterruptsEnabled();
}

u32 __KernelInterruptReturnAddress(void)
{
	return intReturnHackAddr;
}

int KernelCurThreadPriority(void)
{
	return currentThreadPtr ? currentThreadPtr->nt.currentPriority : 0;
}

SceUID __KernelGetCurThreadModuleId(void)
{
	return currentThreadPtr ? currentThreadPtr->moduleId : 0;
}

bool __KernelGetThreadModuleId(SceUID threadID, SceUID *moduleID)
{
	const PSPThread *t = find_thread(threadID);

	if (t)
		*moduleID = t->moduleId;
	return t != NULL;
}

u32 __KernelGetThreadReg(SceUID threadID, int reg)
{
	const PSPThread *t = find_thread(threadID);

	return t ? t->context.r[reg] : 0;
}

void __KernelSetThreadEntry(SceUID threadID, u32 entry)
{
	PSPThread *t = find_thread(threadID);

	if (!t)
		return;
	t->context.pc    = entry;
	t->nt.entrypoint = entry;
}

bool __KernelCurThreadIsKernelMode(void)
{
	/* A kernel module's own main thread isn't necessarily flagged kernel - the attribute comes
	 * from PSP_MAIN_THREAD_ATTR in the module info, which needn't set it - so fall back to what
	 * module the thread belongs to, the same way sceKernelCreateThread decides allowKernel. */
	return (currentThreadPtr && is_kernel(currentThreadPtr)) || KernelModuleIsKernelMode(__KernelGetCurThreadModuleId());
}

u32 __KernelGetCurThreadStackStart(void)
{
	return currentThreadPtr ? currentThreadPtr->currentStack.start : 0;
}

const char *__KernelGetThreadName(SceUID threadID)
{
	const PSPThread *t = find_thread(threadID);

	return t ? t->nt.name : "ERROR";
}

bool KernelIsThreadDormant(SceUID threadID)
{
	const PSPThread *t = find_thread(threadID);

	return t && (t->nt.status & (THREADSTATUS_DEAD | THREADSTATUS_DORMANT)) != 0;
}

bool KernelIsThreadWaiting(SceUID threadID)
{
	const PSPThread *t = find_thread(threadID);

	return t && (is_waiting(t) || is_suspended(t));
}

u32 __KernelGetThreadPrio(SceUID id)
{
	const PSPThread *t = find_thread(id);

	return t ? t->nt.currentPriority : 0;
}

bool __KernelThreadSortPriority(SceUID thread1, SceUID thread2)
{
	return __KernelGetThreadPrio(thread1) < __KernelGetThreadPrio(thread2);
}

int __KernelGetThreadExitStatus(SceUID threadID)
{
	u32 error;
	const PSPThread *t = get_thread(threadID, &error);

	if (!t)
		return error;
	/* reset_thread and create_thread set exitStatus in case it's DORMANT. */
	return t->nt.status == THREADSTATUS_DORMANT ? t->nt.exitStatus : (int)SCE_KERNEL_ERROR_NOT_DORMANT;
}

int sceKernelGetThreadExitStatus(SceUID threadID)
{
	const int status = __KernelGetThreadExitStatus(threadID);

	/* Seems this is called in a tight-ish loop, maybe awaiting an interrupt - issue #13698 */
	hleEatCycles(330);

	/* Some return values don't deserve to be considered errors for logging. */
	if ((u32)status == SCE_KERNEL_ERROR_NOT_DORMANT || (u32)status == SCE_KERNEL_ERROR_DORMANT)
		return hleLogDebug(LOG_sceKernel, status);
	return hleLogDebugOrError(LOG_sceKernel, status);
}

SceUID sceKernelGetThreadId(void)
{
	hleEatCycles(180);
	return hleLogVerbose(LOG_sceKernel, currentThread);
}

int sceKernelGetThreadCurrentPriority(void)
{
	return hleLogDebug(LOG_sceKernel, KernelCurThreadPriority());
}

/* PPSSPP doesn't track a real per-module "user level" (set via the owning module's
 * PSP_MODULE_INFO attribute on real firmware, e.g. 0 for kernel-mode modules like the VSH's
 * bridge driver, 4 for a regular user-mode game). Approximate it from the calling thread's
 * kernel/user attr instead - the two levels VSH code actually seems to check for are "kernel"
 * vs "not kernel", so this is enough to avoid it treating itself as an ordinary user thread. */
int sceKernelGetUserLevel(void)
{
	return hleLogDebug(LOG_sceKernel, currentThreadPtr && is_kernel(currentThreadPtr) ? 0 : 4);
}

int sceKernelIsUserModeThread(void)
{
	return hleLogDebug(LOG_sceKernel, currentThreadPtr && is_kernel(currentThreadPtr) ? 0 : 1);
}

int sceKernelCheckThreadStack(void)
{
	s64 left;

	if (!currentThreadPtr)
	{
		ERROR_LOG(LOG_sceKernel, "sceKernelCheckThreadStack() - not on thread");
		return -1;
	}
	left = (s64)currentMIPS->r[MIPS_REG_SP] - (s64)currentThreadPtr->currentStack.start;
	if (left < 0)
		left = -left;
	DEBUG_LOG(LOG_sceKernel, "%i=sceKernelCheckThreadStack()", (int)left);
	return (int)left;
}

int sceKernelGetThreadStackFreeSize(SceUID threadID)
{
	u32 error;
	const PSPThread *thread = get_thread(threadID == 0 ? currentThread : threadID, &error);
	int size                = 0;

	if (!thread)
		return hleLogError(LOG_sceKernel, error, "invalid thread id");

	/* Scan the stack for 0xFF, starting after 0x10 (the thread id is written there.)
	 * Obviously this doesn't work great if PSP_THREAD_ATTR_NO_FILLSTACK is used. */
	if (IsValidRange(thread->currentStack.start + 0x10, thread->nt.stackSize - 0x10))
	{
		const u8 *stack = GetPointerUnchecked(thread->currentStack.start + 0x10);

		while (size < (int)thread->nt.stackSize - 0x10 && stack[size] == 0xFF)
			size++;
	}
	return hleLogDebug(LOG_sceKernel, size & ~3);
}

u32 sceKernelReferThreadStatus(u32 threadID, u32 statusPtr)
{
	/* It has another field since 2.60. TODO: What is this value?  Basic tests show 0... */
	const bool after_260 = sceKernelGetCompiledSdkVersion() > 0x02060010;
	u32 error;
	PSPThread *t = get_thread(threadID == 0 ? currentThread : (SceUID)threadID, &error);
	u32 size;

	if (!t)
	{
		hleEatCycles(700);
		hleReSchedule("refer thread status");
		return hleLogError(LOG_sceKernel, error, "bad thread");
	}

	if (!IsValid4AlignedAddress(statusPtr))
	{
		Core_MemoryExceptionHLE(statusPtr, 0, MEMORY_EXCEPTION_HLE_READ);
		return hleNoLog(0);
	}

	size = ReadUnchecked_U32(statusPtr);
	if (after_260 && size > sizeof(t->nt) + 4)
	{
		hleEatCycles(1200);
		hleReSchedule("refer thread status");
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_SIZE, "bad size %d", size);
	}

	t->nt.nativeSize = after_260 ? sizeof(t->nt) + 4 : sizeof(t->nt);
	if (size != 0)
		MemcpyToGuest(statusPtr, &t->nt, size < sizeof(t->nt) ? size : (u32)sizeof(t->nt));
	if (after_260 && size > sizeof(t->nt))
		MemsetGuest(statusPtr + sizeof(t->nt), 0, size - sizeof(t->nt));

	hleEatCycles(1400);
	hleReSchedule("refer thread status");
	return hleLogVerbose(LOG_sceKernel, 0);
}

/* Thanks JPCSP */
u32 sceKernelReferThreadRunStatus(u32 threadID, u32 statusPtr)
{
	u32 error;
	const PSPThread *t = get_thread(threadID == 0 ? currentThread : (SceUID)threadID, &error);
	SceKernelThreadRunStatus *status;

	if (!t)
		return hleLogError(LOG_sceKernel, error, "bad thread");
	/* Raise exception? */
	status = GUEST_PTR(SceKernelThreadRunStatus, statusPtr);
	if (!status)
		return hleLogError(LOG_sceKernel, -1);

	/* TODO: Check size? */
	status->size                 = sizeof(*status);
	status->status               = t->nt.status;
	status->currentPriority      = t->nt.currentPriority;
	status->waitType             = t->nt.waitType;
	status->waitID               = t->nt.waitID;
	status->wakeupCount          = t->nt.wakeupCount;
	status->runForClocks[0]      = t->nt.runForClocks[0];
	status->runForClocks[1]      = t->nt.runForClocks[1];
	status->numInterruptPreempts = t->nt.numInterruptPreempts;
	status->numThreadPreempts    = t->nt.numThreadPreempts;
	status->numReleases          = t->nt.numReleases;
	return hleLogDebug(LOG_sceKernel, 0);
}

u32 sceKernelGetThreadmanIdType(u32 uid)
{
	const KernelObject *o = kernel_object_any(uid);

	if (!o)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT);
	/* This means a partition memory block or module, etc. */
	if (o->type->id >= 0x1000)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid object type %i", o->type->id);
	return hleLogDebug(LOG_sceKernel, o->type->id);
}

/* For the types that are states of a thread. */
static bool is_in_state(const PSPThread *t, u32 type)
{
	switch (type)
	{
	case SCE_KERNEL_TMID_SleepThread:   return is_waiting_for(t, WAITTYPE_SLEEP, 0);
	case SCE_KERNEL_TMID_DelayThread:   return is_waiting_for(t, WAITTYPE_DELAY, t->base.uid);
	case SCE_KERNEL_TMID_SuspendThread: return is_suspended(t);
	default:                            return is_stopped(t);
	}
}

u32 sceKernelGetThreadmanIdList(u32 type, u32 readBufPtr, u32 readBufSize, u32 idCountPtr)
{
	SceUID *uids;
	u32 total = 0;
	int i;

	/* Not exact, it's probably if the sum ends up negative or something. */
	if (readBufSize >= 0x8000000)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid size");
	/* Crashes on a PSP. */
	if (readBufSize > 0 && !IsValidAddress(readBufPtr))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid pointer");

	uids = readBufSize > 0 ? (SceUID *)GetPointerWriteUnchecked(readBufPtr) : NULL;
	/* No more than there is memory for. */
	if (readBufSize > ClampValidSizeAt(readBufPtr, readBufSize * 4) / 4)
		readBufSize = ClampValidSizeAt(readBufPtr, readBufSize * 4) / 4;
	if (type > 0 && type <= SCE_KERNEL_TMID_Tlspl)
		total = kernel_object_list(type, uids, readBufSize);
	else if (type >= SCE_KERNEL_TMID_SleepThread && type <= SCE_KERNEL_TMID_DormantThread)
	{
		for (i = 0; i < threadqueue.count; i++)
		{
			const PSPThread *t = find_thread(threadqueue.ids[i]);

			if (!t || !is_in_state(t, type))
				continue;
			if (total < readBufSize)
				uids[total] = threadqueue.ids[i];
			total++;
		}
	}
	else
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_TYPE, "invalid type");

	if (IsValidAddress(idCountPtr))
		WriteOrException_U32(total, idCountPtr);
	return hleLogDebug(LOG_sceKernel, total > readBufSize ? readBufSize : total);
}

/* Creating, starting and ending threads */

static PSPThread *create_thread(SceUID moduleId, const char *name, u32 entryPoint, u32 priority, int stacksize, u32 attr, BlockAllocator *allocator)
{
	PSPThread *t  = (PSPThread *)thread_create();
	u32 stackSize = stacksize;
	u32 stack;

	if (!t)
		return NULL;
	uid_list_add(&threadqueue, kernel_object_add(&t->base, &kernel_thread_type));
	thread_queue_prepare(&readyQueue, priority);

	t->nt.nativeSize      = sizeof(t->nt);
	strncpy(t->nt.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	/* TODO: I have no idea what this value is but the PSP firmware seems to add it on create. */
	t->nt.attr            = attr | 0xFF;
	t->nt.status          = THREADSTATUS_DORMANT;
	t->nt.entrypoint      = entryPoint;
	/* Without a module, sceKernelStartThread will take care of this. */
	t->nt.gpreg           = moduleId ? __KernelGetModuleGP(moduleId) : 0;
	t->nt.initialPriority = priority;
	t->nt.currentPriority = priority;
	t->nt.waitType        = WAITTYPE_NONE;
	t->nt.exitStatus      = SCE_KERNEL_ERROR_DORMANT;
	t->moduleId           = moduleId;

	/* This can change the size. */
	stack = alloc_stack(allocator ? allocator : stack_allocator(t), &stackSize, (t->nt.attr & PSP_THREAD_ATTR_LOW_STACK) == 0, "stack", t->nt.name);
	if (stack == (u32)-1)
		ERROR_LOG(LOG_sceKernel, "Failed to allocate stack for thread");
	else
	{
		t->currentStack.start = stack;
		t->nt.initialStack    = stack;
	}
	t->nt.stackSize = stackSize;
	return t;
}

static void reset_thread(PSPThread *t, int lowestPriority)
{
	__KernelResetContext(&t->context);
	t->context.pc = t->nt.entrypoint;

	/* If the thread would be better than lowestPriority, reset to its initial.  Yes, kinda odd... */
	if (t->nt.currentPriority < lowestPriority)
		t->nt.currentPriority = t->nt.initialPriority;

	t->nt.waitType = WAITTYPE_NONE;
	t->nt.waitID   = 0;
	memset(&t->waitInfo, 0, sizeof(t->waitInfo));

	t->nt.exitStatus          = SCE_KERNEL_ERROR_NOT_DORMANT;
	t->isProcessingCallbacks  = false;
	t->hasWaited              = false;
	t->currentCallbackId      = 0;
	t->currentMipscallId      = 0;
	t->pendingMipsCalls.count = 0;

	/* This will be overwritten when starting the thread, but let's point it somewhere useful. */
	t->context.r[MIPS_REG_RA] = threadReturnHackAddr;
	/* TODO: Not sure if it's reset here, but this makes sense. */
	t->context.r[MIPS_REG_GP] = t->nt.gpreg;
	fill_stack(t);

	if (t->waits.count > 0)
		ERROR_LOG(LOG_sceKernel, "Resetting thread with threads waiting on end?");
}

SceUID __KernelSetupRootThread(SceUID moduleID, int args, const char *argp, int prio, int stacksize, int attr)
{
	PSPThread *thread = create_thread(moduleID, "root", mips_pc(), prio, stacksize, attr, NULL);
	u32 *r            = currentMIPS->r;

	if (!thread)
		return SCE_KERNEL_ERROR_NO_MEMORY;
	if (thread->currentStack.start == 0)
		ERROR_LOG(LOG_sceKernel, "Unable to allocate stack for root thread.");
	reset_thread(thread, 0);

	requeue_current();
	set_current_thread(thread);
	thread->nt.status = THREADSTATUS_RUNNING; /* do not schedule */
	validate_target(thread->context.pc);

	__KernelLoadContext(&thread->context, (attr & PSP_THREAD_ATTR_VFPU) != 0);
	r[MIPS_REG_A0]  = args;
	r[MIPS_REG_SP] -= (args + 0xf) & ~0xf;
	r[MIPS_REG_A1]  = r[MIPS_REG_SP];
	if (argp)
		MemcpyToGuest(r[MIPS_REG_SP], argp, args);
	/* Let's assume same as starting a new thread, 64 bytes for safety/kernel. */
	r[MIPS_REG_SP] -= 64;
	return thread->base.uid;
}

void __KernelStartIdleThreads(SceUID moduleId)
{
	int i;

	for (i = 0; i < 2; i++)
	{
		PSPThread *t = find_thread(threadIdleID[i]);

		if (!t)
			continue;
		t->nt.gpreg               = __KernelGetModuleGP(moduleId);
		t->context.r[MIPS_REG_GP] = t->nt.gpreg;
		thread_queue_prepare(&readyQueue, t->nt.currentPriority);
		change_ready_state(t, true);
	}
}

u32 __KernelSetThreadRA(SceUID threadID, u32 nid)
{
	u32 error;
	PSPThread *thread = get_thread(threadID, &error);

	if (nid != NID_MODULERETURN)
	{
		ERROR_LOG(LOG_sceKernel, "__KernelSetThreadRA(): invalid RA address");
		return -1;
	}
	if (!thread)
		return error;
	regs_of(thread)[MIPS_REG_RA] = moduleReturnHackAddr;
	return 0;
}

SceUID __KernelCreateThreadInternal(const char *threadName, SceUID moduleID, u32 entry, u32 prio, int stacksize, u32 attr, BlockAllocator *stackAllocator)
{
	const PSPThread *t = create_thread(moduleID, threadName, entry, prio, stacksize, attr, stackAllocator);

	return t && t->currentStack.start != 0 ? t->base.uid : (int)SCE_KERNEL_ERROR_NO_MEMORY;
}

SceUID __KernelCreateThread(const char *threadName, SceUID moduleID, u32 entry, u32 prio, int stacksize, u32 attr, u32 optionAddr, bool allowKernel, int *busyCyclesOut, BlockAllocator *stackAllocator)
{
	int fillCycles = 0;
	bool handled;
	SceUID id;
	int i;

	if (!threadName)
	{
		ERROR_LOG(LOG_sceKernel, "__KernelCreateThread: NULL thread name");
		return SCE_KERNEL_ERROR_ERROR;
	}
	for (i = 0; i < 4 && threadName[i] != '\0'; i++)
	{
		if ((u8)threadName[i] >= 0xf0)
		{
			WARN_LOG(LOG_sceKernel, "Overriding bad thread name to badThreadName. Byte %d: %02x", i, (u8)threadName[i]);
			/* Smash Court Tennis gives us an unprintable thread name, messing up logs. */
			threadName = "badThreadName";
			break;
		}
	}

	if ((u32)stacksize < 0x200)
	{
		WARN_LOG(LOG_sceKernel, "bogus thread stack size %08x", stacksize);
		return SCE_KERNEL_ERROR_ILLEGAL_STACK_SIZE;
	}
	if (prio < 0x08 || prio > 0x77)
	{
		WARN_LOG(LOG_sceKernel, "bogus thread priority %08x", prio);
		return SCE_KERNEL_ERROR_ILLEGAL_PRIORITY;
	}
	/* The PSP firmware seems to allow NULL...? */
	if (entry != 0 && !IsValidAddress(entry))
	{
		ERROR_LOG(LOG_sceKernel, "invalid thread entry %08x", entry);
		return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
	}

	if ((attr & ~PSP_THREAD_ATTR_USER_MASK) != 0 && !allowKernel)
	{
		WARN_LOG(LOG_sceKernel, "illegal thread attributes %08x", attr);
		return SCE_KERNEL_ERROR_ILLEGAL_ATTR;
	}

	if ((attr & ~PSP_THREAD_ATTR_SUPPORTED) != 0)
		WARN_LOG(LOG_sceKernel, "sceKernelCreateThread(name=%s): unsupported attributes %08x, ignoring", threadName, attr & ~PSP_THREAD_ATTR_SUPPORTED);

	/* TODO: Not sure what these values are, but they are removed from the attr silently.
	 * Some are USB/VSH specific, probably removes when they are from the wrong module? */
	attr &= ~PSP_THREAD_ATTR_USER_ERASE;

	if ((attr & PSP_THREAD_ATTR_KERNEL) == 0)
	{
		if (allowKernel && (attr & PSP_THREAD_ATTR_USER) == 0)
			attr |= PSP_THREAD_ATTR_KERNEL;
		else
			attr |= PSP_THREAD_ATTR_USER;
	}

	id = __KernelCreateThreadInternal(threadName, moduleID, entry, prio, stacksize, attr, stackAllocator);
	if ((u32)id == SCE_KERNEL_ERROR_NO_MEMORY)
	{
		ERROR_LOG(LOG_sceKernel, "out of memory, %08x stack requested", stacksize);
		return SCE_KERNEL_ERROR_NO_MEMORY;
	}

	if (optionAddr != 0)
	{
		if (IsValid4AlignedAddress(optionAddr))
			WARN_LOG(LOG_sceKernel, "sceKernelCreateThread(name=%s): unsupported options parameter %08x", threadName, optionAddr);
		else
			ERROR_LOG(LOG_sceKernel, "sceKernelCreateThread(name=%s): bad options parameter %08x", threadName, optionAddr);
	}

	/* Creating a thread resumes dispatch automatically.  Probably can't create without it. */
	dispatchEnabled = true;

	/* Measured by tests/threads/scheduling/costs: about 150us, plus filling the stack with 0xFF at
	 * around a cycle per byte - 1.3ms for a 256KB stack. */
	if ((attr & PSP_THREAD_ATTR_NO_FILLSTACK) == 0 && stacksize > 0)
		fillCycles = stacksize - stacksize / 64;
	hleEatCycles(32000);
	/* This won't schedule to the new thread, but it may to one woken from eating cycles. */
	hleReSchedule("thread created");

	/* Before triggering, set v0, since we restore on return. */
	RETURN(id);
	handled = trigger_event(id, THREADEVENT_CREATE);
	if (busyCyclesOut)
		*busyCyclesOut = handled ? 0 : fillCycles;
	/* A handler is about to run as a call on this thread, so no busy wait around it. */
	if (!busyCyclesOut || handled)
		hleEatCycles(fillCycles);
	return id;
}

SceUID sceKernelCreateThread(const char *threadName, u32 entry, u32 prio, int stacksize, u32 attr, u32 optionAddr)
{
	const bool allowKernel = __KernelCurThreadIsKernelMode() || hleIsKernelMode();
	int busyCycles         = 0;
	const SceUID id        = __KernelCreateThread(threadName, __KernelGetCurThreadModuleId(), entry, prio, stacksize, attr, optionAddr, allowKernel, &busyCycles, NULL);

	if (id < 0)
		return hleLogError(LOG_sceKernel, id);
	return __KernelBusyDelayResult(hleLogInfo(LOG_sceKernel, id), busyCycles, "thread stack filled");
}

int __KernelStartThread(SceUID threadID, int argSize, u32 argBlockPtr, bool forceArgs)
{
	u32 error;
	PSPThread *t         = get_thread(threadID, &error);
	const PSPThread *cur = currentThreadPtr;
	u32 *r;
	u32 sp;

	if (!t)
		return error;
	reset_thread(t, cur ? cur->nt.currentPriority : 0);

	r  = t->context.r;
	sp = r[MIPS_REG_SP];
	r[MIPS_REG_A0] = 0;
	r[MIPS_REG_A1] = 0;
	/* Force args means just use those as a0/a1 without any special treatment.
	 * This is a hack to avoid allocating memory for helper threads which take args. */
	if (forceArgs)
	{
		r[MIPS_REG_A0] = argSize;
		r[MIPS_REG_A1] = argBlockPtr;
	}
	else if (argBlockPtr && argSize > 0)
	{
		/* Make room for the arguments, always 0x10 aligned. */
		sp -= (argSize + 0xf) & ~0xf;
		r[MIPS_REG_A0] = argSize;
		r[MIPS_REG_A1] = sp;

		/* Now copy argument to stack. */
		if (IsValidAddress(argBlockPtr))
			MemcpyGuest(sp, argBlockPtr, argSize);
	}

	/* On the PSP, there's an extra 64 bytes of stack eaten after the args.
	 * This could be stack overflow safety, or just stack eaten by the kernel entry func. */
	sp -= 64;

	/* At the bottom of those 64 bytes, the return syscall and ra is written.
	 * Test Drive Unlimited actually depends on it being in the correct place. */
	hle_write_syscall("FakeSysCalls", NID_THREADRETURN, sp);
	WriteOrException_U32(MIPS_MAKE_B(-1), sp + 8);
	WriteOrException_U32(MIPS_MAKE_NOP(), sp + 12);

	/* Point ra at our return stub, and start fp off matching sp. */
	r[MIPS_REG_SP] = sp;
	r[MIPS_REG_RA] = sp;
	r[MIPS_REG_FP] = sp;

	/* Smaller is better for priority.  Only switch if the new thread is better. */
	if (cur && cur->nt.currentPriority > t->nt.currentPriority)
	{
		validate_target(t->context.pc);
		change_ready_state(currentThreadPtr, true);
		if (__InterruptsEnabled())
		{
			/* Handing over costs more: about 30us from the call to the new thread's entry on
			 * hardware, where starting a worse one takes 10-25us. */
			hleEatCycles(2000);
			startThreadHandoff = threadID;
			hleReSchedule("thread started");
		}
	}

	/* Starting a thread automatically resumes the dispatch thread if the new thread has worse priority.
	 * Seems strange but also seems reproducible. */
	if (cur && cur->nt.currentPriority <= t->nt.currentPriority)
		dispatchEnabled = true;

	change_ready_state(t, true);

	/* Need to write out v0 before triggering event.
	 * TODO: Technically the wrong place.  This should trigger when the thread actually starts (e.g. if suspended.) */
	RETURN(0);
	trigger_event(threadID, THREADEVENT_START);
	return 0;
}

/* This gets called from other places, so we don't use the hleLog* here. */
int __KernelStartThreadValidate(SceUID threadID, int argSize, u32 argBlockPtr)
{
	const PSPThread *t;
	u32 error;

	if (threadID == 0)
	{
		ERROR_LOG(LOG_sceKernel, "thread id is 0");
		return SCE_KERNEL_ERROR_ILLEGAL_THID;
	}
	if (argSize < 0 || (argBlockPtr & 0x80000000) != 0)
	{
		ERROR_LOG(LOG_sceKernel, "bad thread argument pointer/length %08x / %08x", argSize, argBlockPtr);
		return SCE_KERNEL_ERROR_ILLEGAL_ADDR;
	}

	t = get_thread(threadID, &error);
	if (!t)
	{
		ERROR_LOG(LOG_sceKernel, "thread does not exist: %08x", error);
		return error;
	}
	if (t->nt.status != THREADSTATUS_DORMANT)
	{
		WARN_LOG(LOG_sceKernel, "thread already running");
		return SCE_KERNEL_ERROR_NOT_DORMANT;
	}

	hleEatCycles(3400);
	return __KernelStartThread(threadID, argSize, argBlockPtr, false);
}

int sceKernelStartThread(SceUID threadID, int argSize, u32 argBlockPtr)
{
	return hleLogDebugOrError(LOG_sceKernel, __KernelStartThreadValidate(threadID, argSize, argBlockPtr));
}

void __KernelStopThread(SceUID threadID, int exitStatus, const char *reason)
{
	PSPThread *t = find_thread(threadID);
	int i;

	if (!t)
	{
		ERROR_LOG(LOG_sceKernel, "__KernelStopThread: thread %d does not exist (%s)", threadID, reason ? reason : "?");
		return;
	}

	change_ready_state(t, false);
	t->nt.exitStatus = exitStatus;
	t->nt.status     = THREADSTATUS_DORMANT;
	for (i = 0; i < threadEndListenerCount; i++)
		threadEndListeners[i](threadID);
	for (i = 0; i < t->waits.count; i++)
	{
		const SceUID waiting = *(const SceUID *)wait_list_at(&thread_end_waits, &t->waits, i);

		if (wait_verify(waiting, WAITTYPE_THREADEND, threadID))
			wait_resume(waiting, exitStatus);
	}
	t->waits.count = 0;

	/* Stopped threads are never waiting. */
	t->nt.waitType = WAITTYPE_NONE;
	t->nt.waitID   = 0;
}

u32 __KernelDeleteThread(SceUID threadID, int exitStatus, const char *reason)
{
	u32 error;
	PSPThread *t;
	int i;

	__KernelStopThread(threadID, exitStatus, reason);

	t = get_thread(threadID, &error);
	RETURN(error);
	if (!t)
		return error;

	thread_queue_remove(&readyQueue, t->nt.currentPriority, threadID);
	i = uid_list_find(&threadqueue, threadID);
	if (i >= 0)
		uid_list_remove_at(&threadqueue, i);
	if (currentThread == threadID)
		set_current_thread(NULL);

	/* Callbacks are automatically deleted when their owning thread is deleted. */
	for (i = 0; i < t->callbacks.count; i++)
	{
		const PSPCallback *callback = get_callback(t->callbacks.ids[i], &error);

		if (callback && callback->nc.notifyCount != 0)
			readyCallbacksCount--;
		kernel_object_destroy(t->callbacks.ids[i], &kernel_callback_type);
	}
	if (t->pushedCount != 0)
	{
		WARN_LOG(LOG_sceKernel, "Thread ended within an extended stack");
		for (i = 0; i < t->pushedCount; i++)
			block_free(&userMemory, t->pushedStacks[i].start);
	}
	free_stack(t);

	/* Before triggering, v0 was set.  It'll be restored if one is called. */
	t->nt.status = THREADSTATUS_DEAD;
	if (trigger_event(threadID, THREADEVENT_DELETE))
	{
		/* Don't delete it yet.  We'll delete later. */
		uid_list_add(&pendingDeleteThreads, threadID);
		return 0;
	}
	return kernel_object_destroy(threadID, &kernel_thread_type);
}

/* The current thread ends itself. The stack will be deallocated when the thread is deleted. */
static void exit_current_thread(int exitStatus, const char *reason)
{
	const SceUID threadID = currentThread;

	__KernelStopThread(threadID, exitStatus, reason);
	hleReSchedule(reason);
	/* TODO: This should trigger ON the thread when it exits. */
	trigger_event(threadID, THREADEVENT_EXIT);
}

void __KernelReturnFromThread(void)
{
	const int exitStatus = currentMIPS->r[MIPS_REG_V0];

	hleSkipDeadbeef();
	DEBUG_LOG(LOG_sceKernel, "__KernelReturnFromThread: %d", exitStatus);
	/* About 20us from a thread ending to a thread waiting on it running, on hardware. */
	hleEatCycles(THREAD_EXIT_CYCLES);
	exit_current_thread(exitStatus, "thread returned");
	hleNoLogVoid();
}

/* Since SDK 3.80, a thread can't end where it can't wait. */
static bool cannot_end(void)
{
	return !__KernelIsDispatchEnabled() && sceKernelGetCompiledSdkVersion() >= 0x03080000;
}

int sceKernelExitThread(int exitStatus)
{
	if (cannot_end())
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_CAN_NOT_WAIT);

	INFO_LOG(LOG_sceKernel, "sceKernelExitThread(%d)", exitStatus);
	hleEatCycles(THREAD_EXIT_CYCLES);
	exit_current_thread(exitStatus < 0 ? (int)SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT : exitStatus, "thread exited");
	return hleNoLog(0);
}

void _sceKernelExitThread(int exitStatus)
{
	ERROR_LOG(LOG_sceKernel, "_sceKernelExitThread(%d): should not be called directly", exitStatus);
	exit_current_thread(exitStatus, "thread _exited");
	hleNoLogVoid();
}

int sceKernelExitDeleteThread(int exitStatus)
{
	const SceUID threadID = currentThread;

	if (cannot_end())
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_CAN_NOT_WAIT);
	if (!currentThreadPtr)
	{
		ERROR_LOG(LOG_sceKernel, "sceKernelExitDeleteThread(%d) ERROR - could not find myself!", exitStatus);
		return hleNoLog(0);
	}

	INFO_LOG(LOG_sceKernel, "sceKernelExitDeleteThread(%d)", exitStatus);
	hleEatCycles(THREAD_EXIT_CYCLES);
	__KernelDeleteThread(threadID, exitStatus, "thread exited with delete");
	hleReSchedule("thread exited with delete");
	/* TODO: This should trigger ON the thread when it exits. */
	trigger_event(threadID, THREADEVENT_EXIT);
	return hleNoLog(0);
}

int sceKernelDeleteThread(SceUID threadID)
{
	const PSPThread *t;
	u32 error;

	if (threadID == 0 || threadID == currentThread)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NOT_DORMANT, "cannot delete current thread");
	t = get_thread(threadID, &error);
	if (!t)
		return hleLogError(LOG_sceKernel, error, "bad thread id");
	if (!is_stopped(t))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NOT_DORMANT);

	/* 50-100us whatever the stack size, per tests/threads/scheduling/costs. */
	hleEatCycles(15000);
	return hleLogDebug(LOG_sceKernel, __KernelDeleteThread(threadID, SCE_KERNEL_ERROR_THREAD_TERMINATED, "thread deleted"));
}

int sceKernelTerminateDeleteThread(SceUID threadID)
{
	const PSPThread *t;
	bool was_stopped;
	u32 error;

	if (threadID == 0 || threadID == currentThread)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_THID, "cannot terminate current thread");
	if (cannot_end())
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_CAN_NOT_WAIT);
	t = get_thread(threadID, &error);
	if (!t)
		return hleLogError(LOG_sceKernel, error, "bad thread id");
	was_stopped = is_stopped(t);

	INFO_LOG(LOG_sceKernel, "sceKernelTerminateDeleteThread(%i)", threadID);
	error = __KernelDeleteThread(threadID, SCE_KERNEL_ERROR_THREAD_TERMINATED, "thread terminated with delete");
	if (!was_stopped)
	{
		/* Set v0 before calling the handler, or it'll get lost. */
		RETURN(error);
		trigger_event(threadID, THREADEVENT_EXIT);
	}
	return hleNoLog(error);
}

int sceKernelTerminateThread(SceUID threadID)
{
	PSPThread *t;
	u32 error;

	if (__IsInInterrupt() && sceKernelGetCompiledSdkVersion() >= 0x03080000)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT, "in interrupt");
	if (cannot_end())
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_CAN_NOT_WAIT);
	if (threadID == 0 || threadID == currentThread)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_THID, "cannot terminate current thread");
	t = get_thread(threadID, &error);
	if (!t)
		return hleLogError(LOG_sceKernel, error, "thread doesn't exist");
	if (is_stopped(t))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_DORMANT, "already stopped");

	/* TODO: Should this reschedule?  Seems like not. */
	__KernelStopThread(threadID, SCE_KERNEL_ERROR_THREAD_TERMINATED, "thread terminated");

	/* On terminate, we reset the thread priority.  On exit, we don't always (see reset_thread.) */
	t->nt.currentPriority = t->nt.initialPriority;

	/* Need to set v0 since it'll be restored. */
	RETURN(0);
	trigger_event(threadID, THREADEVENT_EXIT);
	return hleLogInfo(LOG_sceKernel, 0);
}

u32 sceKernelExtendThreadStack(u32 size, u32 entryAddr, u32 entryParameter)
{
	PSPThread *thread = currentThreadPtr;
	u32 *r            = currentMIPS->r;
	u32 end;

	if (size < 512)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_STACK_SIZE, "stack size too small");
	if (!thread)
		return hleLogError(LOG_sceKernel, -1, "not on a thread?");
	if (!push_extended_stack(thread, size))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY, "could not allocate new stack");

	/* The stack has been changed now, so it's do or die time. */

	/* Push the old SP, RA, and PC onto the stack (so we can restore them later.) */
	end = thread->currentStack.end;
	WriteOrException_U32(r[MIPS_REG_RA], end - 4);
	WriteOrException_U32(r[MIPS_REG_SP], end - 8);
	WriteOrException_U32(mips_pc(), end - 12);

	validate_target(entryAddr);

	mips_set_pc(entryAddr);
	r[MIPS_REG_A0] = entryParameter;
	r[MIPS_REG_RA] = extendReturnHackAddr;
	/* Stack should stay aligned even though we saved only 3 regs. */
	r[MIPS_REG_SP] = end - 0x10;

	hleSkipDeadbeef();
	return hleLogDebug(LOG_sceKernel, 0);
}

void __KernelReturnFromExtendStack(void)
{
	PSPThread *thread = currentThreadPtr;
	const u32 end     = thread ? thread->currentStack.end : 0;
	u32 pc;
	u32 ra;
	u32 sp;

	hleSkipDeadbeef();
	if (!thread)
	{
		ERROR_LOG(LOG_sceKernel, "__KernelReturnFromExtendStack() - not on a thread?");
		hleNoLogVoid();
		return;
	}
	if (!IsValid4AlignedRange(end - 12, 12))
	{
		Core_MemoryExceptionHLE(end, 12, MEMORY_EXCEPTION_HLE_READ);
		hleNoLogVoid();
		return;
	}

	/* Grab the saved regs at the top of the stack. */
	ra = ReadUnchecked_U32(end - 4);
	sp = ReadUnchecked_U32(end - 8);
	pc = ReadUnchecked_U32(end - 12);

	if (!pop_extended_stack(thread))
	{
		ERROR_LOG(LOG_sceKernel, "__KernelReturnFromExtendStack() - no stack to restore?");
		hleNoLogVoid();
		return;
	}

	validate_target(pc);

	DEBUG_LOG(LOG_sceKernel, "__KernelReturnFromExtendStack()");
	currentMIPS->r[MIPS_REG_RA] = ra;
	currentMIPS->r[MIPS_REG_SP] = sp;
	mips_set_pc(pc);

	/* We retain whatever is in v0/v1, it gets passed on to the caller of sceKernelExtendThreadStack(). */
	hleNoLogVoid();
}

/* Dispatch, priorities and attributes */

u32 sceKernelSuspendDispatchThread(void)
{
	const u32 old = dispatchEnabled;

	if (!__InterruptsEnabled())
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_CPUDI, "interrupts disabled");
	dispatchEnabled = false;
	hleEatCycles(940);
	return hleLogDebug(LOG_sceKernel, old);
}

u32 sceKernelResumeDispatchThread(u32 enabled)
{
	if (!__InterruptsEnabled())
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_CPUDI, "interrupts disabled");
	DEBUG_LOG(LOG_sceKernel, "sceKernelResumeDispatchThread(%i) - from %i", enabled, dispatchEnabled);
	dispatchEnabled = enabled != 0;
	hleReSchedule("dispatch resumed");
	hleEatCycles(940);
	return hleNoLog(0);
}

int KernelRotateThreadReadyQueue(int priority)
{
	PSPThread *cur = currentThreadPtr;

	/* 0 is special, it means "my current priority." */
	if (priority == 0)
		priority = KernelCurThreadPriority();
	if (priority <= 0x07 || priority > 0x77)
		return SCE_KERNEL_ERROR_ILLEGAL_PRIORITY;

	if (thread_queue_is_empty(&readyQueue, priority))
		return 0;
	/* In other words, yield to everyone else. */
	if (cur && cur->nt.currentPriority == priority)
	{
		thread_queue_push_back(&readyQueue, priority, currentThread);
		cur->nt.status = (cur->nt.status & ~THREADSTATUS_RUNNING) | THREADSTATUS_READY;
	}
	/* Yield the next thread of this priority to all other threads of same priority. */
	else
		thread_queue_rotate(&readyQueue, priority);
	return 0;
}

int sceKernelRotateThreadReadyQueue(int priority)
{
	const int result = KernelRotateThreadReadyQueue(priority);

	if (result == 0)
	{
		hleReSchedule("rotatethreadreadyqueue");
		hleEatCycles(250);
	}
	return hleLogVerbose(LOG_sceKernel, result);
}

int sceKernelChangeCurrentThreadAttr(u32 clearAttr, u32 setAttr)
{
	/* Seems like this is the only allowed attribute? */
	if ((clearAttr & ~PSP_THREAD_ATTR_VFPU) != 0 || (setAttr & ~PSP_THREAD_ATTR_VFPU) != 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid attr");
	if (!currentThreadPtr)
		return hleLogError(LOG_sceKernel, -1, "no current thread");
	currentThreadPtr->nt.attr = (currentThreadPtr->nt.attr & ~clearAttr) | setAttr;
	return hleLogDebug(LOG_sceKernel, 0);
}

/* Assumes validated parameters. */
bool KernelChangeThreadPriority(SceUID threadID, int priority)
{
	PSPThread *thread = find_thread(threadID);

	if (!thread)
		return false;
	thread_queue_remove(&readyQueue, thread->nt.currentPriority, threadID);
	thread->nt.currentPriority = priority;
	thread_queue_prepare(&readyQueue, priority);
	if (is_running(thread))
		thread->nt.status = (thread->nt.status & ~THREADSTATUS_RUNNING) | THREADSTATUS_READY;
	if (is_ready(thread))
		thread_queue_push_back(&readyQueue, priority, threadID);
	return true;
}

int sceKernelChangeThreadPriority(SceUID threadID, int priority)
{
	const PSPThread *thread;
	u32 error;

	if (threadID == 0)
		threadID = currentThread;
	/* 0 means the current (running) thread's priority, not target's. */
	if (priority == 0)
		priority = KernelCurThreadPriority();

	thread = get_thread(threadID, &error);
	if (!thread)
		return hleLogError(LOG_sceKernel, error, "thread not found");
	if (is_stopped(thread))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_DORMANT, "thread is dormant");
	if (priority < 0x08 || priority > 0x77)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_PRIORITY, "bogus priority");

	KernelChangeThreadPriority(threadID, priority);
	hleEatCycles(450);
	hleReSchedule("change thread priority");
	return hleLogDebug(LOG_sceKernel, 0);
}

/* Delays and sleep */

static u64 delay_us(u64 usec)
{
	if (usec < 200)
		return 210;

	/* Wrap around (behavior seen on firmware) and potentially wake up soon. */
	if (usec > (u64)1 << 63)
		usec -= (u64)1 << 63;
	/* This will probably overflow when we convert to cycles.
	 * Note: converting millenia to hundreds of years.  Should be safe, basically perma-delay. */
	if (usec > (u64)1 << 52)
		usec >>= 12;

	/* It never wakes up right away.  It usually takes at least 15 extra us, but let's be nicer. */
	return usec + 10;
}

/* A delay's deadline is now + usec, and the clock is read again when the alarm is set. If the
 * deadline has passed by then, the call returns 0 at once without giving up the CPU. The two reads
 * are about 0.6us apart, so a delay of 0 returns at once about 60% of the time, and 1 almost never.
 * On a thread's first wait after it starts, when the code is presumably out of the cache, they're
 * about 1.65us apart: a delay of 1 returns at once about two times in three, and 2 never
 * (pspautotests threads/scheduling/delayzero). */
static bool delay_returns_at_once(u32 usec)
{
	const int gapPercent = currentThreadPtr && !currentThreadPtr->hasWaited ? 165 : 60;

	return chance(gapPercent - (usec < 2 ? (int)usec : 2) * 100);
}

static int delay_thread(u64 usec, bool callbacks)
{
	const u64 us = delay_us(usec);

	coretiming_schedule(US_TO_CYCLES(us), eventScheduledWakeup, currentThread);
	__KernelWaitCurThread(WAITTYPE_DELAY, currentThread, 0, 0, callbacks, "thread delayed");
	return hleLogDebug(LOG_sceKernel, 0, "delaying %u usecs", (u32)us);
}

int sceKernelDelayThreadCB(u32 usec)
{
	hleEatCycles(2000);
	if (delay_returns_at_once(usec) && !__KernelCurHasReadyCallbacks())
		return hleLogDebug(LOG_sceKernel, 0, "deadline already passed");
	return delay_thread(usec, true);
}

int sceKernelDelayThread(u32 usec)
{
	hleEatCycles(2000);
	if (delay_returns_at_once(usec))
		return hleLogDebug(LOG_sceKernel, 0, "deadline already passed");
	return delay_thread(usec, false);
}

static int delay_sysclock(u32 sysclockAddr, bool callbacks)
{
	/* Note: crashes on real firmware. */
	if (!IsValidRange(sysclockAddr, 8))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, "bad pointer");
	/* This is just a u64 of usecs.  All bits are respected, but overflow can happen for very large values. */
	return delay_thread(ReadUnchecked_U64(sysclockAddr), callbacks);
}

int sceKernelDelaySysClockThreadCB(u32 sysclockAddr)
{
	return delay_sysclock(sysclockAddr, true);
}

int sceKernelDelaySysClockThread(u32 sysclockAddr)
{
	return delay_sysclock(sysclockAddr, false);
}

int sceKernelWakeupThread(SceUID uid)
{
	PSPThread *t;
	u32 error;

	if (uid == currentThread)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_THID, "unable to wakeup current thread");
	t = get_thread(uid, &error);
	if (!t)
	{
		/* Common error (for example in Power Stone). Let's log at debug level. */
		if (uid == -1)
			return hleLogDebug(LOG_sceKernel, error, "bad thread id");
		return hleLogError(LOG_sceKernel, error, "bad thread id");
	}
	if (!is_waiting_for(t, WAITTYPE_SLEEP, 0))
	{
		t->nt.wakeupCount++;
		return hleLogDebug(LOG_sceKernel, 0, "wakeupCount incremented to %i", t->nt.wakeupCount);
	}
	__KernelResumeThreadFromWait(uid, 0);
	hleReSchedule("thread woken up");
	return hleLogVerbose(LOG_sceKernel, 0, "woke thread at %i", t->nt.wakeupCount);
}

int sceKernelCancelWakeupThread(SceUID uid)
{
	u32 error;
	PSPThread *t = get_thread(uid == 0 ? currentThread : uid, &error);
	int count;

	if (!t)
		return hleLogError(LOG_sceKernel, error, "bad thread id");
	count              = t->nt.wakeupCount;
	t->nt.wakeupCount = 0;
	return hleLogDebug(LOG_sceKernel, count, "wakeupCount reset to 0");
}

static int sleep_thread(bool callbacks)
{
	PSPThread *thread = currentThreadPtr;

	if (!thread)
		return hleLogError(LOG_sceKernel, -1, "bad current thread");

	if (thread->nt.wakeupCount > 0)
	{
		if (callbacks && __KernelCurHasReadyCallbacks())
		{
			/* Pending callbacks run first, then the sleep end callback consumes the wakeup.
			 * Log first, the callback starts running right away. */
			hleLogDebug(LOG_sceKernel, 0, "running callbacks before wakeup");
			__KernelWaitCallbacksCurThread(WAITTYPE_SLEEP, 0, 0, 0);
			return 0;
		}
		thread->nt.wakeupCount--;
		return hleLogDebug(LOG_sceKernel, 0, "wakeupCount decremented to %i", thread->nt.wakeupCount);
	}
	__KernelWaitCurThread(WAITTYPE_SLEEP, 0, 0, 0, callbacks, "thread slept");
	return hleLogVerbose(LOG_sceKernel, 0, "sleeping");
}

int sceKernelSleepThread(void)
{
	return sleep_thread(false);
}

/* the homebrew PollCallbacks */
int sceKernelSleepThreadCB(void)
{
	return sleep_thread(true);
}

static int wait_thread_end(SceUID threadID, u32 timeoutPtr, bool callbacks)
{
	PSPThread *t;
	u32 error;

	if (threadID == 0 || threadID == currentThread)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_THID);
	if (!__KernelIsDispatchEnabled())
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_CAN_NOT_WAIT);
	if (__IsInInterrupt())
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_CONTEXT);
	t = get_thread(threadID, &error);
	if (!t)
		return hleLogError(LOG_sceKernel, error, "bad thread ID");

	if (t->nt.status != THREADSTATUS_DORMANT)
	{
		if (WAIT_TIMES_OUT_AT_ONCE(timeoutPtr))
			return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_WAIT_TIMEOUT, "timed out at once");
		__KernelScheduleWaitTimeout(currentThread, IsValidAddress(timeoutPtr) ? timeoutPtr : 0);
		if (wait_list_find(&thread_end_waits, &t->waits, currentThread) < 0)
			wait_list_insert(&thread_end_waits, &t->waits, t->waits.count, &currentThread);
		__KernelWaitCurThread(WAITTYPE_THREADEND, threadID, 0, timeoutPtr, callbacks, "thread wait end");
	}
	else if (callbacks)
		hleCheckCurrentCallbacks();
	return hleLogDebug(LOG_sceKernel, t->nt.exitStatus);
}

int sceKernelWaitThreadEnd(SceUID threadID, u32 timeoutPtr)
{
	return wait_thread_end(threadID, timeoutPtr, false);
}

int sceKernelWaitThreadEndCB(SceUID threadID, u32 timeoutPtr)
{
	return wait_thread_end(threadID, timeoutPtr, true);
}

int sceKernelReleaseWaitThread(SceUID threadID)
{
	const PSPThread *t;
	u32 error;

	if (callback_depth(currentThreadPtr) > 0)
		WARN_LOG(LOG_sceKernel, "UNTESTED sceKernelReleaseWaitThread() might not do the right thing in a callback");
	if (threadID == 0 || threadID == currentThread)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_THID);
	t = get_thread(threadID, &error);
	if (!t)
		return hleLogError(LOG_sceKernel, error, "bad thread ID");
	if (!is_waiting(t))
		return hleLogDebug(LOG_sceKernel, SCE_KERNEL_ERROR_NOT_WAIT);
	/* Refusing to wake HLE-delayed and start_module threads, right thing to do? */
	if (t->nt.waitType == WAITTYPE_HLEDELAY || t->nt.waitType == WAITTYPE_MODULE)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_NOT_WAIT, "refusing to wake thread from wait type %d", t->nt.waitType);

	__KernelResumeThreadFromWait(threadID, SCE_KERNEL_ERROR_RELEASE_WAIT);
	hleReSchedule("thread released from wait");
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelSuspendThread(SceUID threadID)
{
	PSPThread *t;
	u32 error;

	/* TODO: What about interrupts/callbacks? */
	if (threadID == 0 || threadID == currentThread)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_THID, "cannot suspend current thread");
	t = get_thread(threadID, &error);
	if (!t)
		return hleLogError(LOG_sceKernel, error, "bad thread ID");
	if (is_stopped(t))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_DORMANT, "thread not running");
	if (is_suspended(t))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_SUSPEND, "thread already suspended");

	change_ready_state(t, false);
	t->nt.status = (t->nt.status & ~THREADSTATUS_READY) | THREADSTATUS_SUSPEND;
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelResumeThread(SceUID threadID)
{
	PSPThread *t;
	u32 error;

	/* TODO: What about interrupts/callbacks? */
	if (threadID == 0 || threadID == currentThread)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_THID, "cannot suspend current thread");
	t = get_thread(threadID, &error);
	if (!t)
		return hleLogError(LOG_sceKernel, error, "bad thread ID");
	if (!is_suspended(t))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NOT_SUSPEND, "sceKernelResumeThread(%d): thread not suspended", threadID);

	DEBUG_LOG(LOG_sceKernel, "sceKernelResumeThread(%d)", threadID);
	t->nt.status &= ~THREADSTATUS_SUSPEND;

	/* If it was dormant, waiting, etc. before we don't flip its ready state. */
	if (t->nt.status == 0)
		change_ready_state(t, true);
	hleReSchedule("resume thread from suspend");
	return hleNoLog(0);
}

/* Callbacks */

SceUID sceKernelCreateCallback(const char *name, u32 entrypoint, u32 signalArg)
{
	PSPCallback *cb;
	SceUID id;

	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");
	if (entrypoint & 0xF0000000)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid func");

	cb = (PSPCallback *)callback_create();
	if (!cb)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	id = kernel_object_add(&cb->base, &kernel_callback_type);

	strncpy(cb->nc.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	cb->nc.size           = sizeof(cb->nc);
	cb->nc.entrypoint     = entrypoint;
	cb->nc.threadId       = currentThread;
	cb->nc.commonArgument = signalArg;

	if (currentThreadPtr)
		uid_list_add(&currentThreadPtr->callbacks, id);
	return hleLogInfo(LOG_sceKernel, id);
}

int sceKernelDeleteCallback(SceUID cbId)
{
	u32 error;
	const PSPCallback *cb = get_callback(cbId, &error);
	PSPThread *thread;

	if (!cb)
		return hleLogError(LOG_sceKernel, error, "bad cbId");
	thread = find_thread(cb->nc.threadId);
	if (thread)
	{
		const int i = uid_list_find(&thread->callbacks, cbId);

		if (i >= 0)
			uid_list_remove_at(&thread->callbacks, i);
	}
	if (cb->nc.notifyCount != 0)
		readyCallbacksCount--;
	return hleLogDebug(LOG_sceKernel, kernel_object_destroy(cbId, &kernel_callback_type));
}

void __KernelNotifyCallback(SceUID cbId, int notifyArg)
{
	u32 error;
	PSPCallback *cb = get_callback(cbId, &error);
	PSPThread *t;

	if (!cb)
	{
		/* Yeah, we're screwed, this shouldn't happen. */
		ERROR_LOG(LOG_sceKernel, "__KernelNotifyCallback - invalid callback %08x", cbId);
		return;
	}
	if (cb->nc.notifyCount == 0)
		readyCallbacksCount++;
	cb->nc.notifyCount++;
	cb->nc.notifyArg = notifyArg;

	/* A thread in a CB wait is taken out of the wait as soon as one of its callbacks is notified,
	 * even though the callback only runs when the thread would get to run. Whatever happens to the
	 * object in between is seen when the wait resumes after the callbacks: releasing it doesn't
	 * end the wait, and doesn't stop the callbacks running (pspautotests threads/callbacks/combos). */
	t = find_thread(cb->nc.threadId);
	if (t && is_waiting(t) && t->isProcessingCallbacks && !t->waitPausedForCallback && t->nt.waitType != WAITTYPE_NONE && waitTypeFuncs[t->nt.waitType].beginFunc)
	{
		waitTypeFuncs[t->nt.waitType].beginFunc(t->base.uid, t->currentCallbackId);
		t->waitPausedForCallback = true;
	}
}

/* Generally very rarely used, but Numblast uses it like candy. */
int sceKernelNotifyCallback(SceUID cbId, int notifyArg)
{
	u32 error;
	const PSPCallback *cb = get_callback(cbId, &error);
	const PSPThread *t;

	if (!cb)
		return hleLogError(LOG_sceKernel, error, "bad cbId");
	__KernelNotifyCallback(cbId, notifyArg);
	/* A better priority thread in a CB wait runs the callback right away. */
	t = find_thread(cb->nc.threadId);
	if (t && t != currentThreadPtr && is_waiting(t) && t->isProcessingCallbacks)
		hleReSchedule("callback notified");
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelCancelCallback(SceUID cbId)
{
	u32 error;
	PSPCallback *cb = get_callback(cbId, &error);

	if (!cb)
		return hleLogError(LOG_sceKernel, error, "bad cbId");
	/* This just resets the notify count. */
	if (cb->nc.notifyCount != 0)
		readyCallbacksCount--;
	cb->nc.notifyCount = 0;
	cb->nc.notifyArg   = 0;
	return hleLogDebug(LOG_sceKernel, 0);
}

int sceKernelGetCallbackCount(SceUID cbId)
{
	u32 error;
	const PSPCallback *cb = get_callback(cbId, &error);

	if (!cb)
		return hleLogError(LOG_sceKernel, error, "bad cbId");
	return hleLogVerbose(LOG_sceKernel, cb->nc.notifyCount);
}

int sceKernelReferCallbackStatus(SceUID cbId, u32 statusAddr)
{
	u32 error;
	const PSPCallback *cb = get_callback(cbId, &error);
	NativeCallback *status;

	if (!cb)
		return hleLogError(LOG_sceKernel, error, "bad cbId");
	status = GUEST_PTR(NativeCallback, statusAddr);
	if (!status || status->size == 0)
		return hleLogDebug(LOG_sceKernel, 0, "struct size was 0");
	*status = cb->nc;
	return hleLogDebug(LOG_sceKernel, 0);
}

/* The first one that was notified, or NULL. */
static PSPCallback *notified_callback(const PSPThread *thread)
{
	int i;

	for (i = 0; i < thread->callbacks.count; i++)
	{
		u32 error;
		PSPCallback *callback = get_callback(thread->callbacks.ids[i], &error);

		if (callback && callback->nc.notifyCount != 0)
			return callback;
	}
	return NULL;
}

bool __KernelCurHasReadyCallbacks(void)
{
	return readyCallbacksCount != 0 && currentThreadPtr && notified_callback(currentThreadPtr);
}

/* Makes a call of the first callback of the thread that was notified: it runs when the thread is
 * next switched to, or at once if it's the current one. Returns true if there was any. */
static bool check_thread_callbacks(PSPThread *thread, bool force)
{
	PSPCallback *cb;
	u32 args[3];

	if (!thread || (!thread->isProcessingCallbacks && !force))
		return false;
	cb = notified_callback(thread);
	if (!cb)
		return false;

	DEBUG_LOG(LOG_sceKernel, "Turning callback %i into pending mipscall", cb->base.uid);
	args[0] = cb->nc.notifyCount;
	args[1] = cb->nc.notifyArg;
	args[2] = cb->nc.commonArgument;

	/* Clear the notify count / arg */
	cb->nc.notifyCount = 0;
	cb->nc.notifyArg   = 0;

	/* Setting up the call costs about 8us on top of the switch: 14us from a notify to a better
	 * thread's callback running on hardware (pspautotests threads/callbacks/combos). */
	mips_eat_cycles(1800);

	call_address(thread, cb->nc.entrypoint, args, 3, !force, cb->base.uid);
	readyCallbacksCount--;
	hleNoLogVoid();
	return true;
}

bool __KernelForceCallbacks(void)
{
	/* Let's not check every thread all the time, callbacks are fairly uncommon. */
	if (readyCallbacksCount == 0)
		return false;
	if (readyCallbacksCount < 0)
		ERROR_LOG(LOG_sceKernel, "readyCallbacksCount became negative: %i", readyCallbacksCount);

	if (!check_thread_callbacks(currentThreadPtr, true))
		return false;
	execute_pending_calls(currentThreadPtr, false);
	return true;
}

void sceKernelCheckCallback(void)
{
	/* Unlike CB waits, this refuses to run callbacks from inside one. */
	if (callback_depth(currentThreadPtr) > 0)
	{
		DEBUG_LOG(LOG_sceKernel, "sceKernelCheckCallback() - in a callback, refused.");
		RETURN(SCE_KERNEL_ERROR_ILLEGAL_CONTEXT);
	}
	else
	{
		/* Start with yes. */
		RETURN(1);
		/* It is still there unless this changed it. */
		if (!__KernelForceCallbacks())
			RETURN(0);
	}
	hleEatCycles(230);
	hleNoLogVoid();
}

int sceKernelRegisterExitCallback(SceUID cbId)
{
	if (!kernel_object_is(cbId, &kernel_callback_type))
	{
		WARN_LOG(LOG_sceKernel, "sceKernelRegisterExitCallback(%i): invalid callback id", cbId);
		if (sceKernelGetCompiledSdkVersion() >= 0x3090500)
			return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT);
		return hleNoLog(0);
	}
	registeredExitCbId = cbId;
	return hleLogDebug(LOG_sceKernel, 0);
}

/* Update the exit callback status? */
int LoadExecForUser_362A956B(void)
{
	u32 error;
	const PSPCallback *cb = get_callback(registeredExitCbId, &error);
	u32 arg;
	u32 value;
	u32 area;

	WARN_LOG(LOG_sceKernel, "LoadExecForUser_362A956B()");
	if (!cb)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_UNKNOWN_CBID, "registeredExitCbId not found 0x%x", registeredExitCbId);
	arg = cb->nc.commonArgument;
	if (!IsValidRange(arg - 8, 8))
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid address for cbArg (0x%08X)", arg);
	value = ReadUnchecked_U32(arg - 8);
	if (value >= 4)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ARGUMENT, "invalid value unknown1 (0x%08X)", value);
	area = ReadUnchecked_U32(arg - 4);
	if (!IsValid4AlignedRange(area, 12))
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid address for parameterArea on userMemory  (0x%08X)", area);
	if (ReadUnchecked_U32(area) < 12)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_SIZE, "invalid parameterArea size %d", ReadUnchecked_U32(area));
	WriteUnchecked_U32(0, area + 4);
	WriteUnchecked_U32((u32)-1, area + 8);
	return hleLogDebug(LOG_sceKernel, 0);
}

/* Handlers of thread events */

static bool call_event_handlers(SceUID key, SceUID threadID, u32 type)
{
	PSPThread *thread = currentThreadPtr;
	bool called       = false;
	int i;

	if (!thread || is_stopped(thread))
		thread = find_thread(thread_queue_peek(&readyQueue));

	for (i = uid_pairs_find(&threadEventHandlers, key); uid_pairs_is(&threadEventHandlers, i, key); i += 2)
	{
		u32 error;
		const ThreadEventHandler *teh = (const ThreadEventHandler *)kernel_object_get(threadEventHandlers.ids[i + 1], &kernel_thread_event_handler_type, &error);
		u32 args[3];

		if (!teh || (teh->nteh.mask & type) == 0)
			continue;
		args[0] = type;
		args[1] = threadID;
		args[2] = teh->nteh.commonArg;
		call_address(thread, teh->nteh.handlerPtr, args, 3, true, 0);
		called = true;
	}
	return called;
}

/* Those for the thread itself, and those for any. True if there were some. */
static bool trigger_event(SceUID threadID, u32 type)
{
	const bool exact = call_event_handlers(threadID, threadID, type);

	/* TODO: Those for all kernel threads and for all user threads should be different ones. */
	return call_event_handlers(SCE_TE_THREADID_ALL_USER, threadID, type) || exact;
}

SceUID sceKernelRegisterThreadEventHandler(const char *name, SceUID threadID, u32 mask, u32 handlerPtr, u32 commonArg)
{
	ThreadEventHandler *teh;
	SceUID uid;
	u32 error;

	if (!name)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");
	/* "atexit"? */
	if (threadID == 0 && mask != THREADEVENT_EXIT)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ATTR, "invalid thread id");
	if (!get_thread(threadID, &error) && threadID != SCE_TE_THREADID_ALL_USER)
		return hleLogError(LOG_sceKernel, error, "bad thread id");
	if ((mask & ~THREADEVENT_SUPPORTED) != 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_MASK, "invalid event mask");

	teh = (ThreadEventHandler *)event_handler_create();
	if (!teh)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	uid = kernel_object_add(&teh->base, &kernel_thread_event_handler_type);

	teh->nteh.size       = sizeof(teh->nteh);
	strncpy(teh->nteh.name, name, KERNELOBJECT_MAX_NAME_LENGTH);
	teh->nteh.threadID   = threadID;
	teh->nteh.mask       = mask;
	teh->nteh.handlerPtr = handlerPtr;
	teh->nteh.commonArg  = commonArg;

	uid_pairs_add(&threadEventHandlers, threadID, uid);
	return hleLogDebug(LOG_sceKernel, uid);
}

int sceKernelReleaseThreadEventHandler(SceUID uid)
{
	u32 error;
	const ThreadEventHandler *teh = (const ThreadEventHandler *)kernel_object_get(uid, &kernel_thread_event_handler_type, &error);
	int i;

	if (!teh)
		return hleLogError(LOG_sceKernel, error, "bad handler id");
	for (i = 0; i < threadEventHandlers.count; i += 2)
	{
		if (threadEventHandlers.ids[i + 1] == uid)
		{
			uid_pairs_remove_at(&threadEventHandlers, i);
			break;
		}
	}
	return hleLogDebug(LOG_sceKernel, kernel_object_destroy(uid, &kernel_thread_event_handler_type));
}

int sceKernelReferThreadEventHandlerStatus(SceUID uid, u32 infoPtr)
{
	u32 error;
	const ThreadEventHandler *teh = (const ThreadEventHandler *)kernel_object_get(uid, &kernel_thread_event_handler_type, &error);
	NativeThreadEventHandler *info;

	if (!teh)
		return hleLogError(LOG_sceKernel, error, "bad handler id");
	info = GUEST_PTR(NativeThreadEventHandler, infoPtr);
	if (!info || info->size == 0)
		return hleLogDebug(LOG_sceKernel, 0, "struct size was 0");
	*info = teh->nteh;
	return hleLogDebug(LOG_sceKernel, 0);
}

/* All of it */

static void write_return_code(u32 nid, u32 *address, u32 *pos)
{
	*address = *pos;
	*pos    += 8;
	hle_write_syscall("FakeSysCalls", nid, *address);
}

u32 HLEMipsCallReturnAddress(void)
{
	if (hleReturnHackAddr == 0)
	{
		/* From an old save state, likely... try to recover. */
		u32 size = 2 * sizeof(u32);
		u32 pos  = block_alloc(&kernelMemory, &size, false, "hlerethack");

		write_return_code(NID_HLECALLRETURN, &hleReturnHackAddr, &pos);
	}
	return hleReturnHackAddr;
}

static SceUID create_idle_thread(const char *name)
{
	/* 4096 stack size - don't know what the right value is. Hm, if callbacks are ever to run on these threads... */
	PSPThread *t = create_thread(0, name, idleThreadHackAddr, 0x7f, 4096, PSP_THREAD_ATTR_KERNEL, NULL);

	if (!t)
		return 0;
	reset_thread(t, 0);
	return t->base.uid;
}

void __KernelThreadingInit(void)
{
	/* If you add another here, don't forget __KernelThreadingDoState() below. */
	static const u32 nids[] = { NID_THREADRETURN, NID_CALLBACKRETURN, NID_INTERRUPTRETURN, NID_EXTENDRETURN, NID_MODULERETURN, NID_HLECALLRETURN };
	u32 *const addresses[]  = { &threadReturnHackAddr, &cbReturnHackAddr, &intReturnHackAddr, &extendReturnHackAddr, &moduleReturnHackAddr, &hleReturnHackAddr };
	/* The code of the idle threads, and 8 bytes for each of the returns. */
	u32 blockSize           = (4 + 2 * ARRAY_SIZE(nids)) * sizeof(u32);
	u32 pos;
	int i;

	chanceAccumulator   = 50;
	dispatchEnabled     = true;
	readyCallbacksCount = 0;
	lastContextSwitchUs = 0;
	busyCount           = 0;
	set_current_thread(NULL);
	/* Don't clear waitTypeFuncs here: __KernelMemoryInit() registers VPL and FPL before this runs.
	 * Every entry is set again by its module's init anyway. */

	/* Yeah, this is straight out of JPCSP, I should be ashamed. */
	idleThreadHackAddr = block_alloc(&kernelMemory, &blockSize, false, "threadrethack");
	WriteUnchecked_U32(MIPS_MAKE_LUI(MIPS_REG_RA, 0x0800), idleThreadHackAddr);
	WriteUnchecked_U32(MIPS_MAKE_JR_RA(), idleThreadHackAddr + 4);
	WriteUnchecked_U32(hle_syscall_op("FakeSysCalls", NID_IDLE), idleThreadHackAddr + 8);
	WriteUnchecked_U32(MIPS_MAKE_BREAK(0), idleThreadHackAddr + 12);
	pos = idleThreadHackAddr + 16;
	for (i = 0; i < (int)ARRAY_SIZE(nids); i++)
		write_return_code(nids[i], addresses[i], &pos);

	eventScheduledWakeup    = coretiming_register("ScheduledWakeup", scheduled_wakeup);
	eventWaitTimeout        = coretiming_register("WaitTimeout", wait_timeout_fired);
	eventBusySyscallDone    = coretiming_register("BusySyscallDone", busy_syscall_done);
	/* Only for the numbers. */
	actionAfterMipsCall     = mips_action_register(NULL);
	actionAfterCallback     = mips_action_register(NULL);
	actionAfterExitCallback = mips_action_register(NULL);

	/* Create the two idle threads, as well. With the absolute minimal possible priority.
	 * These idle threads are later started in LoadExec, which calls __KernelStartIdleThreads. */
	threadIdleID[0] = create_idle_thread("idle0");
	threadIdleID[1] = create_idle_thread("idle1");

	__KernelListenThreadEnd(cancel_wakeup);
	__KernelListenThreadEnd(cancel_wait_timeout);

	__KernelRegisterWaitTypeFuncs(WAITTYPE_DELAY, delay_begin_callback, delay_end_callback, NULL);
	__KernelRegisterWaitTypeFuncs(WAITTYPE_SLEEP, sleep_begin_callback, sleep_end_callback, NULL);
	__KernelRegisterWaitTypeFuncs(WAITTYPE_THREADEND, thread_end_begin_callback, thread_end_end_callback, thread_end_timeout);
}

static void busy_do_state(PointerWrap *p)
{
	const int count = state_count(p, busyCount, sizeof(SceUID) + sizeof(s64) + sizeof(bool));
	int i;

	if (!reserve_busy(count))
	{
		busyCount = 0;
		state_fail(p);
		return;
	}
	busyCount = count;
	for (i = 0; i < count; i++)
	{
		STATE_DO(p, busySyscalls[i].threadID);
		STATE_DO(p, busySyscalls[i].remainingCycles);
		STATE_DO(p, busySyscalls[i].counting);
	}
}

/* How many there are for the thread at i, which is the first of them. */
static int count_handlers(int i)
{
	const SceUID key = threadEventHandlers.ids[i];
	int count        = 0;

	while (uid_pairs_is(&threadEventHandlers, i + count * 2, key))
		count++;
	return count;
}

/* For each thread, the number of handlers and them. */
static void event_handlers_do_state(PointerWrap *p)
{
	uid_list_t *list = &threadEventHandlers;
	int threads      = 0;
	int i;

	if (state_loading(p))
	{
		threads     = state_count(p, 0, 2 * sizeof(int));
		list->count = 0;
		for (; threads > 0 && !state_failed(p); threads--)
		{
			SceUID key = 0;
			int count;

			STATE_DO(p, key);
			for (count = state_count(p, 0, sizeof(SceUID)); count > 0; count--)
			{
				SceUID uid = 0;

				STATE_DO(p, uid);
				uid_pairs_add(list, key, uid);
			}
		}
		return;
	}

	for (i = 0; i < list->count; i += count_handlers(i) * 2)
		threads++;
	state_count(p, threads, 1);
	for (i = 0; i < list->count; )
	{
		const int end = i + count_handlers(i) * 2;

		STATE_DO(p, list->ids[i]);
		state_count(p, (end - i) / 2, 1);
		for (; i < end; i += 2)
			STATE_DO(p, list->ids[i + 1]);
	}
}

void __KernelThreadingDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceKernelThread", 1, 8);
	/* No longer used, callback nesting is tracked per thread. */
	int legacy[2];

	if (!ver)
		return;

	memset(legacy, 0, sizeof(legacy));
	STATE_DO(p, legacy);
	STATE_DO(p, readyCallbacksCount);
	STATE_DO(p, idleThreadHackAddr);
	STATE_DO(p, threadReturnHackAddr);
	STATE_DO(p, cbReturnHackAddr);
	STATE_DO(p, intReturnHackAddr);
	STATE_DO(p, extendReturnHackAddr);
	STATE_DO(p, moduleReturnHackAddr);
	if (ver >= 4)
		STATE_DO(p, hleReturnHackAddr);
	else
		hleReturnHackAddr = 0;

	STATE_DO(p, currentThread);
	uid_list_do_state(p, &threadqueue);
	STATE_DO(p, threadIdleID);
	STATE_DO(p, dispatchEnabled);

	thread_queue_do_state(p, &readyQueue);

	STATE_DO(p, eventScheduledWakeup);
	eventScheduledWakeup = coretiming_restore(eventScheduledWakeup, "ScheduledWakeup", scheduled_wakeup);
	STATE_DO(p, eventWaitTimeout);
	eventWaitTimeout = coretiming_restore(eventWaitTimeout, "WaitTimeout", wait_timeout_fired);
	STATE_DO(p, actionAfterMipsCall);
	mips_action_restore(actionAfterMipsCall, NULL);
	STATE_DO(p, actionAfterCallback);
	mips_action_restore(actionAfterCallback, NULL);
	if (ver >= 5)
	{
		STATE_DO(p, actionAfterExitCallback);
		mips_action_restore(actionAfterExitCallback, NULL);
	}
	else
	{
		/* Older states numbered the action types without this one, so the slot it got at boot may
		 * now be restored to another type (sceMpeg's).  Give it a new one after all of those. */
		actionAfterExitCallback = mips_action_register(NULL);
	}

	wait_list_do_state_paused(p, &delay_waits, &pausedDelays);

	if (ver >= 6)
	{
		STATE_DO(p, eventBusySyscallDone);
		busy_do_state(p);
	}
	else
	{
		eventBusySyscallDone = -1;
		busyCount            = 0;
	}
	eventBusySyscallDone = coretiming_restore(eventBusySyscallDone, "BusySyscallDone", busy_syscall_done);
	if (ver >= 7)
		STATE_DO(p, chanceAccumulator);
	else
		chanceAccumulator = 50;

	set_current_thread(find_thread(currentThread));

	if (ver >= 2)
		event_handlers_do_state(p);
	if (ver >= 3)
		uid_list_do_state(p, &pendingDeleteThreads);

	/* When the running thread was switched in: its runForClocks goes on from there. A state from
	 * before version 8 re-bases instead, so the thread isn't billed for all the emulated time up
	 * to the save. */
	if (ver >= 8)
		STATE_DO(p, lastContextSwitchUs);
	else
		lastContextSwitchUs = coretiming_us();
	state_section_end(p, "sceKernelThread");
}

/* We do this late to give modules time to register actions. */
void __KernelThreadingDoStateLate(PointerWrap *p)
{
	mips_calls_do_state(p);
	state_section_end(p, "sceKernelThread Late");
}

void __KernelThreadingShutdown(void)
{
	block_free(&kernelMemory, threadReturnHackAddr);
	threadReturnHackAddr = 0;
	cbReturnHackAddr     = 0;
	hleReturnHackAddr    = 0;
	intReturnHackAddr    = 0;
	set_current_thread(NULL);

	thread_queue_clear(&readyQueue);
	uid_list_free(&threadqueue);
	uid_list_free(&threadEventHandlers);
	uid_list_free(&pendingDeleteThreads);
	wait_list_free(&pausedDelays);
	threadEndListenerCount = 0;

	free(busySyscalls);
	busySyscalls     = NULL;
	busyCount        = 0;
	busyCapacity     = 0;
	free(mipsCalls);
	mipsCalls        = NULL;
	mipsCallCount    = 0;
	mipsCallCapacity = 0;
	lastMipsCallId   = 0;
	mips_action_clear();
}
