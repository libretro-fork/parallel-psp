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

#include <retro_miscellaneous.h>

#include "Common/LogOnce.h"
#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceGe.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "GPU/GPUC.h"

/* What the game knows a list by, with its number. */
#define LIST_ID_MAGIC 0x35000000

#define LIST_COUNT     64
#define CALLBACK_COUNT 16
#define SUB_INTR_BASE(callback) ((callback) * 2)

typedef struct
{
	u32 signal_func;
	u32 signal_arg;
	u32 finish_func;
	u32 finish_arg;
} PspGeCallbackData;

typedef struct
{
	int listid;
	u32 pc;
	u32 cmd;   /* GE_CMD_SIGNAL or GE_CMD_FINISH */
} interrupt_t;

static PspGeCallbackData callbacks[CALLBACK_COUNT];
static bool callback_used[CALLBACK_COUNT];

/* Of each list, and of all drawing. States have those lists that were ever waited for. */
static uid_list_t list_waiters[LIST_COUNT];
static bool list_waited[LIST_COUNT];
static uid_list_t draw_waiters;

/* The oldest first. */
static interrupt_t *pending;
static int pending_count;
static int pending_capacity;

static int geSyncEvent;
static int geInterruptEvent;
/* Nothing uses it anymore, but states have it. */
static int geCycleEvent;

static bool resize_pending(int count)
{
	if (count > pending_capacity)
	{
		const int capacity = MAX(count, MAX(16, pending_capacity * 2));
		interrupt_t *more  = (interrupt_t *)realloc(pending, capacity * sizeof(*more));

		if (!more)
			return false;
		pending          = more;
		pending_capacity = capacity;
	}
	pending_count = count;
	return true;
}

static void add_pending(int listid, u32 pc)
{
	if (!resize_pending(pending_count + 1))
		return;
	pending[pending_count - 1].listid = listid;
	pending[pending_count - 1].pc     = pc;
	pending[pending_count - 1].cmd    = ReadUnchecked_U32(pc - 4) >> 24;
}

static void remove_pending(int i)
{
	pending_count--;
	memmove(&pending[i], &pending[i + 1], (pending_count - i) * sizeof(*pending));
}

static bool run_interrupt(int subintr)
{
	const bool old_sdk = sceKernelGetCompiledSdkVersion() <= 0x02000010;
	const SubIntrHandler *handler;
	interrupt_t intr;
	DisplayList *dl;

	(void)subintr;
	if (!pending_count)
	{
		/* sceGeBreak(1) got there first.  If interrupts were off, this one had already been raised. */
		DEBUG_LOG(LOG_sceGe, "Ignoring GE interrupt, nothing pending anymore");
		return false;
	}

	intr = pending[0];
	dl   = gpu_list(intr.listid);
	if (!dl->interruptsEnabled)
	{
		ERROR_LOG(LOG_sceGe, "Unable to run GE interrupt: list has interrupts disabled, should not happen");
		return false;
	}

	gpu_interrupt_start(intr.listid);

	subintr = -1;
	if (dl->subIntrBase >= 0)
	{
		switch (dl->signal)
		{
		case PSP_GE_SIGNAL_SYNC:
		case PSP_GE_SIGNAL_JUMP:
		case PSP_GE_SIGNAL_CALL:
		case PSP_GE_SIGNAL_RET:
			break;

		case PSP_GE_SIGNAL_HANDLER_PAUSE:
			if (intr.cmd == GE_CMD_FINISH)
				subintr = dl->subIntrBase | PSP_GE_SUBINTR_SIGNAL;
			break;

		default:
			subintr = dl->subIntrBase | (intr.cmd == GE_CMD_SIGNAL ? PSP_GE_SUBINTR_SIGNAL : PSP_GE_SUBINTR_FINISH);
			break;
		}
	}

	/* Set the list as complete once the interrupt starts.
	 * In other words, not before another interrupt finishes.
	 * A list that sceGeBreak(1) reset in the meantime stays that way. */
	if (dl->signal != PSP_GE_SIGNAL_HANDLER_PAUSE && intr.cmd == GE_CMD_FINISH && dl->state != PSP_GE_DL_STATE_NONE)
		dl->state = PSP_GE_DL_STATE_COMPLETED;

	/* The pause has been delivered now. It's marked the same way as sceGeBreak does, which
	 * is what lets sceGeContinue through again. */
	if (dl->signal == PSP_GE_SIGNAL_HANDLER_PAUSE && intr.cmd == GE_CMD_FINISH)
		dl->signal = PSP_GE_SIGNAL_HANDLER_SUSPEND;

	if ((handler = __GetSubIntrHandler(PSP_GE_INTR, subintr)))
	{
		DEBUG_LOG(LOG_CPU, "Entering GE interrupt handler %08x", handler->handlerAddress);
		mips_set_pc(handler->handlerAddress);
		currentMIPS->r[MIPS_REG_A0] = dl->subIntrToken;
		currentMIPS->r[MIPS_REG_A1] = handler->handlerArg;
		currentMIPS->r[MIPS_REG_A2] = old_sdk ? 0 : intr.pc + 4;
		/* RA is already taken care of in __RunOnePendingInterrupt */
		return true;
	}

	if (old_sdk && dl->signal == PSP_GE_SIGNAL_HANDLER_SUSPEND && intr.cmd == GE_CMD_SIGNAL &&
			dl->state != PSP_GE_DL_STATE_NONE && dl->state != PSP_GE_DL_STATE_COMPLETED)
		dl->state = PSP_GE_DL_STATE_QUEUED;

	remove_pending(0);
	gpu_interrupt_end(intr.listid);
	/* Seen in GoW. */
	if (subintr >= 0)
		DEBUG_LOG(LOG_sceGe, "Ignoring interrupt for display list %d, already been released.", intr.listid);

	gpu_process_lists();
	return false;
}

static void interrupt_done(int subintr)
{
	interrupt_t intr;
	DisplayList *dl;

	(void)subintr;
	if (!pending_count)
		return;
	intr = pending[0];
	remove_pending(0);

	dl = gpu_list(intr.listid);
	if (!dl->interruptsEnabled)
	{
		ERROR_LOG(LOG_sceGe, "Unable to finish GE interrupt: list has interrupts disabled, should not happen");
		return;
	}

	/* uofw says dl->state = endCmd & 0xFF; */
	if (intr.cmd == GE_CMD_SIGNAL && dl->signal == PSP_GE_SIGNAL_HANDLER_SUSPEND && sceKernelGetCompiledSdkVersion() <= 0x02000010 &&
			dl->state != PSP_GE_DL_STATE_NONE && dl->state != PSP_GE_DL_STATE_COMPLETED)
		dl->state = PSP_GE_DL_STATE_QUEUED;

	gpu_interrupt_end(intr.listid);

	/* TODO: This is called from __KernelReturnFromInterrupt which does a bunch of stuff afterwards.
	 * Using hleSplitSyscallOverGe here breaks the gpu/signals/suspend.prx test, for that reason. */
	gpu_process_lists();
}

static const intr_ops_t interrupt_ops = { run_interrupt, interrupt_done };

static void sync_event(u64 userdata, int cycles_late)
{
	const int list = (int)(userdata >> 32);
	const int type = (int)(userdata & 0xFFFFFFFF);

	(void)cycles_late;
	gpu_sync_end(type, list, __GeTriggerWait(type, list));
}

static void interrupt_event(u64 userdata, int cycles_late)
{
	(void)userdata;
	(void)cycles_late;
	__TriggerInterrupt(PSP_INTR_IMMEDIATE, PSP_GE_INTR, PSP_INTR_SUB_NONE);
}

static void cycle_event(u64 userdata, int cycles_late)
{
	(void)userdata;
	(void)cycles_late;
}

static void clear_waiters(void)
{
	int i;

	for (i = 0; i < LIST_COUNT; i++)
		uid_list_free(&list_waiters[i]);
	memset(list_waited, 0, sizeof(list_waited));
	uid_list_free(&draw_waiters);
}

void __GeInit(void)
{
	memset(callback_used, 0, sizeof(callback_used));
	memset(callbacks, 0, sizeof(callbacks));
	pending_count = 0;
	clear_waiters();
	__RegisterIntrHandler(PSP_GE_INTR, &interrupt_ops);

	geSyncEvent      = coretiming_register("GeSyncEvent", sync_event);
	geInterruptEvent = coretiming_register("GeInterruptEvent", interrupt_event);
	geCycleEvent     = coretiming_register("GeCycleEvent", cycle_event);
}

static void do_list_waiters(PointerWrap *p)
{
	int count = 0;
	int id;

	for (id = 0; id < LIST_COUNT; id++)
		count += list_waited[id];
	count = state_count(p, count, sizeof(int) * 2);

	if (!state_loading(p))
	{
		for (id = 0; id < LIST_COUNT; id++)
			if (list_waited[id])
			{
				STATE_DO(p, id);
				uid_list_do_state(p, &list_waiters[id]);
			}
		return;
	}

	for (id = 0; id < LIST_COUNT; id++)
		uid_list_free(&list_waiters[id]);
	memset(list_waited, 0, sizeof(list_waited));
	for (; count && !state_failed(p); count--)
	{
		STATE_DO(p, id);
		if (id < 0 || id >= LIST_COUNT)
		{
			state_fail(p);
			return;
		}
		list_waited[id] = true;
		uid_list_do_state(p, &list_waiters[id]);
	}
}

void __GeDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceGe", 1, 2);
	int count, i;

	if (!ver)
		return;

	STATE_DO(p, callbacks);
	STATE_DO(p, callback_used);

	count = state_count(p, pending_count, ver >= 2 ? sizeof(interrupt_t) : 8);
	if (state_loading(p) && !resize_pending(count))
	{
		state_fail(p);
		return;
	}
	for (i = 0; i < count; i++)
	{
		interrupt_t *intr = &pending[i];

		STATE_DO(p, intr->listid);
		STATE_DO(p, intr->pc);
		if (ver >= 2)
			STATE_DO(p, intr->cmd);
		else
			intr->cmd = IsValid4AlignedAddress(intr->pc - 4) ? ReadUnchecked_U32(intr->pc - 4) >> 24 : 0;
		/* It is an index. */
		if (intr->listid < 0 || intr->listid >= LIST_COUNT)
		{
			pending_count = 0;
			state_fail(p);
			return;
		}
	}

	STATE_DO(p, geSyncEvent);
	geSyncEvent = coretiming_restore(geSyncEvent, "GeSyncEvent", sync_event);
	STATE_DO(p, geInterruptEvent);
	geInterruptEvent = coretiming_restore(geInterruptEvent, "GeInterruptEvent", interrupt_event);
	STATE_DO(p, geCycleEvent);
	geCycleEvent = coretiming_restore(geCycleEvent, "GeCycleEvent", cycle_event);

	do_list_waiters(p);
	uid_list_do_state(p, &draw_waiters);

	/* Everything else is done in sceDisplay. */
	state_section_end(p, "sceGe");
}

void __GeShutdown(void)
{
	free(pending);
	pending          = NULL;
	pending_count    = 0;
	pending_capacity = 0;
	clear_waiters();
}

void __GeTriggerSync(int type, int id, u64 atTicks)
{
	const u64 userdata = ((u64)id << 32) | (u32)type;
	s64 future         = atTicks - coretiming_ticks();

	if (type == GPU_SYNC_DRAW)
	{
		const s64 left = coretiming_unschedule(geSyncEvent, userdata);

		future = MAX(future, left);
	}
	coretiming_schedule(future, geSyncEvent, userdata);
}

void __GeCancelRaisedInterrupts(bool interruptRunning)
{
	int count = __CancelRaisedInterrupts(PSP_GE_INTR);
	/* They're raised in the order they were triggered. Hence these are the oldest ones - after the one
	 * being handled right now (if any) which is still needed when its handler returns. */
	const int first = interruptRunning ? 1 : 0;

	for (; count > 0 && first < pending_count; count--)
	{
		gpu_list(pending[first].listid)->pendingInterrupt = false;
		remove_pending(first);
	}
}

void __GeTriggerInterrupt(int listid, u32 pc, u64 atTicks)
{
	add_pending(listid, pc);
	coretiming_schedule(atTicks - coretiming_ticks(), geInterruptEvent, ((u64)listid << 32) | pc);
}

void __GeWaitCurrentThread(int type, int id, const char *reason)
{
	if (type == GPU_SYNC_DRAW)
		uid_list_add(&draw_waiters, __KernelGetCurThread());
	else
	{
		uid_list_add(&list_waiters[id], __KernelGetCurThread());
		list_waited[id] = true;
	}
	__KernelWaitCurThread(type == GPU_SYNC_DRAW ? WAITTYPE_GEDRAWSYNC : WAITTYPE_GELISTSYNC, id, 0, 0, false, reason);
}

bool __GeTriggerWait(int type, int id)
{
	uid_list_t *waiters;
	WaitType wait_type;
	bool woke = false;
	int i;

	/* Old states have the type of the wait. */
	if (type == GPU_SYNC_DRAW || type == WAITTYPE_GEDRAWSYNC)
	{
		waiters   = &draw_waiters;
		wait_type = WAITTYPE_GEDRAWSYNC;
	}
	else if ((type == GPU_SYNC_LIST || type == WAITTYPE_GELISTSYNC) && id >= 0 && id < LIST_COUNT)
	{
		waiters   = &list_waiters[id];
		wait_type = WAITTYPE_GELISTSYNC;
	}
	else
	{
		ERROR_LOG(LOG_sceGe, "__GeTriggerWait: bad wait type");
		return false;
	}

	/* TODO: Do they ever get a result other than 0? */
	for (i = 0; i < waiters->count; i++)
		woke |= wait_finish(waiters->ids[i], wait_type, id, 0);
	waiters->count = 0;
	gpu_waiters_done();
	return woke;
}

/* Some games spam this, like MediEvil. */
static u32 sceGeEdramGetAddr(void)
{
	hleEatCycles(150);
	return hleLogVerbose(LOG_sceGe, 0x04000000);
}

/* TODO: Return a different value for the PS3 enhanced-emulator games? */
static u32 sceGeEdramGetSize(void)
{
	return hleLogVerbose(LOG_sceGe, 0x00200000);
}

static u32 enqueue(u32 list, u32 stall, int callback, u32 param, bool head)
{
	const PspGeListArgs *args = param ? GUEST_PTR(const PspGeListArgs, param) : NULL;
	const u32 id              = gpu_list_enqueue(list, stall, SUB_INTR_BASE(callback), args, head);

	return (int)id >= 0 ? LIST_ID_MAGIC ^ id : id;
}

u32 sceGeListEnQueue(u32 listAddress, u32 stallAddress, int callbackId, u32 optParamAddr)
{
	const u32 id = enqueue(listAddress, stallAddress, callbackId, optParamAddr, false);

	hleEatCycles(490);
	hleCoreTimingForceCheck();
	return hleLogDebug(LOG_sceGe, id);
}

static u32 sceGeListEnQueueHead(u32 listAddress, u32 stallAddress, int callbackId, u32 optParamAddr)
{
	const u32 id = enqueue(listAddress, stallAddress, callbackId, optParamAddr, true);

	hleEatCycles(480);
	hleCoreTimingForceCheck();
	return hleLogDebug(LOG_sceGe, id);
}

static int sceGeListDeQueue(u32 listID)
{
	const int result = gpu_list_dequeue(LIST_ID_MAGIC ^ listID);

	hleReSchedule("dlist dequeued");
	return hleLogWarning(LOG_sceGe, result);
}

static int sceGeListUpdateStallAddr(u32 displayListID, u32 stallAddress)
{
	/* Advance() might cause an interrupt, so defer the Advance but do it ASAP.
	 * Final Fantasy Type-0 has a graphical artifact without this (timing issue.) */
	hleEatCycles(190);
	hleCoreTimingForceCheck();
	return hleLogDebug(LOG_sceGe, gpu_list_update_stall(LIST_ID_MAGIC ^ displayListID, stallAddress));
}

/* 0 : wait for completion. 1:check and return */
static int sceGeListSync(u32 displayListID, u32 mode)
{
	hleEatCycles(220);  /* Fudged without measuring, copying sceGeContinue. */
	gpu_synced();
	return hleLogDebug(LOG_sceGe, gpu_list_sync(LIST_ID_MAGIC ^ displayListID, mode));
}

static u32 sceGeDrawSync(u32 mode)
{
	/* wait/check entire drawing state */
	if (psp_compat_flags()->DrawSyncEatCycles)
		hleEatCycles(500000);  /* HACK(?) : Potential fix for Crash Tag Team Racing and a few Gundam games */
	else if (!psp_compat_flags()->DrawSyncInstant)
		hleEatCycles(1240);
	gpu_synced();
	return hleLogDebug(LOG_sceGe, gpu_draw_sync(mode));
}

static int sceGeContinue(void)
{
	const int result = gpu_continue();

	hleEatCycles(220);
	hleReSchedule("ge continue");
	return hleLogDebug(LOG_sceGe, result);
}

/* 0: the current list, 1: all drawing */
static int sceGeBreak(u32 mode, u32 unknownPtr)
{
	int result;

	if (mode > 1)
		return hleLogWarning(LOG_sceGe, SCE_KERNEL_ERROR_INVALID_MODE, "invalid mode");
	/* Not sure what this is supposed to be for... */
	if ((int)unknownPtr < 0 || (int)(unknownPtr + 16) < 0)
		return hleLogWarning(LOG_sceGe, SCE_KERNEL_ERROR_PRIV_REQUIRED, "invalid ptr");
	if (unknownPtr)
		WARN_LOG_ONCE(gebreak_unkptr, LOG_sceGe, "sceGeBreak(mode=%d, unknown=%08x): unknown ptr (%s)", mode, unknownPtr, IsValidAddress(unknownPtr) ? "valid" : "invalid");

	result = gpu_break(mode);
	return hleLogDebug(LOG_sceGe, result >= 0 && mode == 0 ? LIST_ID_MAGIC ^ result : result);
}

/* TODO: Maybe don't ignore return values of the calls? */
static void set_handler(u32 subintr, u32 func, u32 arg)
{
	if (!func)
		return;
	hle_push_call("InterruptManager", "sceKernelRegisterSubIntrHandler");
	sceKernelRegisterSubIntrHandler(PSP_GE_INTR, subintr, func, arg);
	hle_push_call("InterruptManager", "sceKernelEnableSubIntr");
	sceKernelEnableSubIntr(PSP_GE_INTR, subintr);
}

static u32 sceGeSetCallback(u32 structAddr)
{
	const PspGeCallbackData *data = GUEST_PTR(const PspGeCallbackData, structAddr);
	int id;

	for (id = 0; id < CALLBACK_COUNT && callback_used[id]; id++) {}
	if (id == CALLBACK_COUNT)
		return hleLogWarning(LOG_sceGe, SCE_KERNEL_ERROR_OUT_OF_MEMORY, "out of callback ids");
	if (!data)
		return hleLogError(LOG_sceGe, SCE_KERNEL_ERROR_INVALID_POINTER, "bad callback data");

	callback_used[id] = true;
	callbacks[id]     = *data;
	set_handler(SUB_INTR_BASE(id) | PSP_GE_SUBINTR_FINISH, callbacks[id].finish_func, callbacks[id].finish_arg);
	set_handler(SUB_INTR_BASE(id) | PSP_GE_SUBINTR_SIGNAL, callbacks[id].signal_func, callbacks[id].signal_arg);
	return hleLogDebug(LOG_sceGe, id);
}

static int sceGeUnsetCallback(u32 cbID)
{
	if (cbID >= CALLBACK_COUNT)
		return hleLogWarning(LOG_sceGe, SCE_KERNEL_ERROR_INVALID_ID, "invalid callback id");
	if (!callback_used[cbID])
		return hleLogWarning(LOG_sceGe, 0, "ignoring unregistered callback id");

	/* TODO: Maybe don't ignore return values? */
	hle_push_call("InterruptManager", "sceKernelReleaseSubIntrHandler");
	sceKernelReleaseSubIntrHandler(PSP_GE_INTR, SUB_INTR_BASE(cbID) | PSP_GE_SUBINTR_FINISH);
	hle_push_call("InterruptManager", "sceKernelReleaseSubIntrHandler");
	sceKernelReleaseSubIntrHandler(PSP_GE_INTR, SUB_INTR_BASE(cbID) | PSP_GE_SUBINTR_SIGNAL);
	callback_used[cbID] = false;
	return hleLogDebug(LOG_sceGe, 0);
}

/* Points to 512 32-bit words, where we can probably layout the context however we want
 * unless some insane game pokes it and relies on it... */
#define CONTEXT_SIZE (512 * 4)

static u32 sceGeSaveContext(u32 ctxAddr)
{
	/* Real error code. */
	if (gpu_busy())
		return hleLogWarning(LOG_sceGe, -1, "lists in process, aborting");

	if (IsValidRange(ctxAddr, CONTEXT_SIZE))
		gpu_save_context((u32 *)GetPointerWriteUnchecked(ctxAddr));

	/* This action should probably be pushed to the end of the queue of the display thread -
	 * when we have one. */
	return hleLogDebug(LOG_sceGe, 0);
}

static u32 sceGeRestoreContext(u32 ctxAddr)
{
	if (gpu_busy())
		return hleLogWarning(LOG_sceGe, SCE_KERNEL_ERROR_BUSY, "lists in process, aborting");

	gpu_restore_context((const u32 *)GuestStruct(ctxAddr, CONTEXT_SIZE));
	return hleLogDebug(LOG_sceGe, 0);
}

static int sceGeGetMtx(int type, u32 matrixPtr)
{
	const u32 size = (type == GE_MTX_PROJECTION ? 16 : 12) * sizeof(float);

	if (!IsValidRange(matrixPtr, size))
		return hleLogError(LOG_sceGe, -1, "bad matrix ptr");

	/* Note: this reads the CPU-visible matrix values, which may differ from the actual used values.
	 * They only differ when more DATA commands are sent than are valid for a matrix. */
	if (!gpu_get_matrix(type, (u32 *)GetPointerWriteUnchecked(matrixPtr)))
		return hleLogError(LOG_sceGe, SCE_KERNEL_ERROR_INVALID_INDEX, "invalid matrix");

	return hleLogDebug(LOG_sceGe, 0);
}

static u32 sceGeGetCmd(int cmd)
{
	u32 mask = 0xFFFFFFFF;

	if (cmd < 0 || cmd > 0xFF)
		return hleLogError(LOG_sceGe, SCE_KERNEL_ERROR_INVALID_INDEX);

	/* Does not mask away the high bits.  But matrix regs don't read back. */
	switch (cmd)
	{
	case GE_CMD_BONEMATRIXDATA:
	case GE_CMD_WORLDMATRIXDATA:
	case GE_CMD_VIEWMATRIXDATA:
	case GE_CMD_PROJMATRIXDATA:
	case GE_CMD_TGENMATRIXDATA:
		mask = 0xFF000000;
		break;

	case GE_CMD_BONEMATRIXNUMBER:
		mask = 0xFF00007F;
		break;

	case GE_CMD_WORLDMATRIXNUMBER:
	case GE_CMD_VIEWMATRIXNUMBER:
	case GE_CMD_PROJMATRIXNUMBER:
	case GE_CMD_TGENMATRIXNUMBER:
		mask = 0xFF00000F;
		break;

	default:
		break;
	}
	return hleLogDebug(LOG_sceGe, gpu_get_command(cmd) & mask);
}

static int sceGeGetStack(int index, u32 stackPtr)
{
	return hleLogWarning(LOG_sceGe, gpu_get_stack(index, stackPtr));
}

static u32 sceGeEdramSetAddrTranslation(u32 new_size)
{
	const bool outside = new_size && (new_size < 0x200 || new_size > 0x1000);

	if (outside || (new_size & (new_size - 1)))
		return hleLogWarning(LOG_sceGe, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid value");
	return hleLogDebug(LOG_sceGe, gpu_set_address_translation(new_size));
}

HLE_WRAP0(HLE_RET, sceGeEdramGetAddr)
HLE_WRAP4(HLE_RET, sceGeListEnQueue, N, N, N, N)
HLE_WRAP4(HLE_RET, sceGeListEnQueueHead, N, N, N, N)
HLE_WRAP2(HLE_RET, sceGeListUpdateStallAddr, N, N)
HLE_WRAP2(HLE_RET, sceGeListSync, N, N)
HLE_WRAP1(HLE_RET, sceGeDrawSync, N)
HLE_WRAP2(HLE_RET, sceGeBreak, N, N)
HLE_WRAP0(HLE_RET, sceGeContinue)
HLE_WRAP1(HLE_RET, sceGeSetCallback, N)
HLE_WRAP1(HLE_RET, sceGeUnsetCallback, N)
HLE_WRAP0(HLE_RET, sceGeEdramGetSize)
HLE_WRAP1(HLE_RET, sceGeEdramSetAddrTranslation, N)
HLE_WRAP1(HLE_RET, sceGeGetCmd, N)
HLE_WRAP2(HLE_RET, sceGeGetMtx, N, N)
HLE_WRAP1(HLE_RET, sceGeSaveContext, N)
HLE_WRAP1(HLE_RET, sceGeRestoreContext, N)
HLE_WRAP1(HLE_RET, sceGeListDeQueue, N)
HLE_WRAP2(HLE_RET, sceGeGetStack, N, N)

static const HLEFunction sceGe_user[] =
{
	{ 0xE47E40E4, &Wrap_sceGeEdramGetAddr, "sceGeEdramGetAddr", 'x', "" },
	{ 0xAB49E76A, &Wrap_sceGeListEnQueue, "sceGeListEnQueue", 'x', "xxip" },
	{ 0x1C0D95A6, &Wrap_sceGeListEnQueueHead, "sceGeListEnQueueHead", 'x', "xxip" },
	{ 0xE0D68148, &Wrap_sceGeListUpdateStallAddr, "sceGeListUpdateStallAddr", 'i', "xx" },
	{ 0x03444EB4, &Wrap_sceGeListSync, "sceGeListSync", 'x', "xx" },
	{ 0xB287BD61, &Wrap_sceGeDrawSync, "sceGeDrawSync", 'x', "x" },
	{ 0xB448EC0D, &Wrap_sceGeBreak, "sceGeBreak", 'i', "xx" },
	{ 0x4C06E472, &Wrap_sceGeContinue, "sceGeContinue", 'i', "" },
	{ 0xA4FC06A4, &Wrap_sceGeSetCallback, "sceGeSetCallback", 'i', "p" },
	{ 0x05DB22CE, &Wrap_sceGeUnsetCallback, "sceGeUnsetCallback", 'i', "x" },
	{ 0x1F6752AD, &Wrap_sceGeEdramGetSize, "sceGeEdramGetSize", 'x', "" },
	{ 0xB77905EA, &Wrap_sceGeEdramSetAddrTranslation, "sceGeEdramSetAddrTranslation", 'x', "x" },
	{ 0xDC93CFEF, &Wrap_sceGeGetCmd, "sceGeGetCmd", 'x', "i" },
	{ 0x57C8945B, &Wrap_sceGeGetMtx, "sceGeGetMtx", 'i', "ip" },
	{ 0x438A385A, &Wrap_sceGeSaveContext, "sceGeSaveContext", 'x', "x" },
	{ 0x0BF608FB, &Wrap_sceGeRestoreContext, "sceGeRestoreContext", 'x', "x" },
	{ 0x5FB86AB0, &Wrap_sceGeListDeQueue, "sceGeListDeQueue", 'i', "x" },
	{ 0xE66CB92E, &Wrap_sceGeGetStack, "sceGeGetStack", 'i', "ix" }
};

void Register_sceGe_user(void)
{
	RegisterHLEModule("sceGe_user", ARRAY_SIZE(sceGe_user), sceGe_user);
}
