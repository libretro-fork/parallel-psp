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
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelVTimer.h"

#define HANDLER_STACK_SPACE 48

typedef struct
{
	u32 size;
	char name[KERNELOBJECT_MAX_NAME_LENGTH + 1];
	s32 active;
	u64 base;
	u64 current;
	u64 schedule;
	u32 handlerAddr;
	u32 commonAddr;
} NativeVTimer;

typedef struct
{
	KernelObject base;
	NativeVTimer nvt;
} VTimer;

static int vtimerTimer = -1;
static SceUID runningVTimer;
/* The ones that have gone off and whose handlers have yet to return. */
static uid_list_t vtimers;

static KernelObject *vtimer_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(VTimer));
}

static void vtimer_destroy(KernelObject *o)
{
	pool_free(o);
}

static void vtimer_do_state(PointerWrap *p, KernelObject *o)
{
	const int ver = state_section(p, "VTimer", 1, 2);

	if (!ver)
		return;
	STATE_DO(p, ((VTimer *)o)->nvt);
	if (ver < 2)
		state_skip(p, sizeof(u32));
	state_section_end(p, "VTimer");
}

const kernel_type_t kernel_vtimer_type = {
	SCE_KERNEL_TMID_VTimer, "VTimer", SCE_KERNEL_ERROR_UNKNOWN_VTID, vtimer_create, vtimer_destroy, vtimer_do_state
};

static VTimer *get_vtimer(SceUID id, u32 *error)
{
	return (VTimer *)kernel_object_get(id, &kernel_vtimer_type, error);
}

/* A 64-bit result for the log, which has room for 32. */
static u64 log_result(u64 res)
{
	hleLogDebug(LOG_sceKernel, (u32)res, "upper half %08x", (u32)(res >> 32));
	return res;
}

static u64 running_time(const VTimer *vt)
{
	return vt->nvt.active == 0 ? 0 : coretiming_us() - vt->nvt.base;
}

static u64 current_time(const VTimer *vt)
{
	return vt->nvt.current + running_time(vt);
}

static u32 cancel_handler(SceUID id)
{
	u32 error;
	VTimer *vt = get_vtimer(id, &error);

	if (!vt)
		return error;
	coretiming_unschedule(vtimerTimer, id);
	vt->nvt.handlerAddr = 0;
	return 0;
}

static void schedule_vtimer(VTimer *vt, u64 schedule)
{
	coretiming_unschedule(vtimerTimer, vt->base.uid);
	vt->nvt.schedule = schedule;

	if (vt->nvt.active == 1 && vt->nvt.handlerAddr != 0)
	{
		/* The "real" base is base + current.  But when setting the time, base is important.
		 * The schedule is relative to those. */
		const s64 now = coretiming_us();
		s64 goal;

		if (schedule < 250)
			schedule = 250;
		goal = vt->nvt.base + schedule - vt->nvt.current;
		if (goal < now + 250)
			goal = now + 250;
		coretiming_schedule(US_TO_CYCLES(goal - now), vtimerTimer, vt->base.uid);
	}
}

static bool vtimer_run(int subintr)
{
	const SceUID id   = vtimers.count > 0 ? vtimers.ids[0] : 0;
	u32 error;
	const VTimer *vt  = get_vtimer(id, &error);
	u32 argArea;

	(void)subintr;
	if (!vt)
		return false;

	/* Reserve some stack space for arguments. */
	argArea = currentMIPS->r[MIPS_REG_SP];
	currentMIPS->r[MIPS_REG_SP] -= HANDLER_STACK_SPACE;
	if (IsValidRange(argArea - HANDLER_STACK_SPACE, HANDLER_STACK_SPACE))
	{
		WriteUnchecked_U64(vt->nvt.schedule, argArea - 16);
		WriteUnchecked_U64(current_time(vt), argArea - 8);
	}

	mips_set_pc(vt->nvt.handlerAddr);
	currentMIPS->r[MIPS_REG_A0] = id;
	currentMIPS->r[MIPS_REG_A1] = argArea - 16;
	currentMIPS->r[MIPS_REG_A2] = argArea - 8;
	currentMIPS->r[MIPS_REG_A3] = vt->nvt.commonAddr;

	runningVTimer = id;
	return true;
}

static void vtimer_done(int subintr)
{
	const u32 result = currentMIPS->r[MIPS_REG_V0];
	SceUID id        = runningVTimer;
	u32 error;
	VTimer *vt;

	(void)subintr;
	currentMIPS->r[MIPS_REG_SP] += HANDLER_STACK_SPACE;

	/* The oldest states don't have which one is running. */
	if (id == 0 && vtimers.count > 0)
		id = vtimers.ids[0];
	/* The handler can have deleted its own timer, then it isn't in the list anymore. */
	if (vtimers.count > 0 && vtimers.ids[0] == id)
		uid_list_remove_at(&vtimers, 0);
	runningVTimer = 0;

	vt = get_vtimer(id, &error);
	if (!vt)
		return;
	if (result == 0)
		cancel_handler(id);
	else
		schedule_vtimer(vt, vt->nvt.schedule + result);
}

static const intr_ops_t vtimer_ops = { vtimer_run, vtimer_done };

static void vtimer_trigger(u64 userdata, int cyclesLate)
{
	const SceUID uid = (SceUID)userdata;

	(void)cyclesLate;
	if (kernel_object_is(uid, &kernel_vtimer_type))
	{
		uid_list_add(&vtimers, uid);
		__TriggerInterrupt(PSP_INTR_IMMEDIATE, PSP_SYSTIMER1_INTR, PSP_INTR_SUB_NONE);
	}
}

void __KernelVTimerDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceKernelVTimer", 1, 2);

	if (!ver)
		return;
	STATE_DO(p, vtimerTimer);
	uid_list_do_state(p, &vtimers);
	vtimerTimer = coretiming_restore(vtimerTimer, "VTimer", vtimer_trigger);
	if (ver >= 2)
		STATE_DO(p, runningVTimer);
	else
		runningVTimer = 0;
	state_section_end(p, "sceKernelVTimer");
}

void __KernelVTimerShutdown(void)
{
	uid_list_free(&vtimers);
}

void __KernelVTimerInit(void)
{
	vtimers.count = 0;
	__RegisterIntrHandler(PSP_SYSTIMER1_INTR, &vtimer_ops);
	vtimerTimer = coretiming_register("VTimer", vtimer_trigger);

	/* Intentionally starts at 0.  This explains the behavior where 0 is treated differently outside a timer. */
	runningVTimer = 0;
}

u32 sceKernelCreateVTimer(const char *name, u32 optParamAddr)
{
	VTimer *vt;
	SceUID id;

	if (!name)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ERROR, "invalid name");

	vt = (VTimer *)vtimer_create();
	if (!vt)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_NO_MEMORY);
	id = kernel_object_add(&vt->base, &kernel_vtimer_type);

	vt->nvt.size = sizeof(vt->nvt);
	strncpy(vt->nvt.name, name, KERNELOBJECT_MAX_NAME_LENGTH);

	if (optParamAddr != 0)
	{
		const u32 size = ReadOrException_U32(optParamAddr);

		if (size > 4)
			WARN_LOG(LOG_sceKernel, "sceKernelCreateVTimer(%s) unsupported options parameter, size = %d", name, size);
	}
	return hleLogDebug(LOG_sceKernel, id);
}

u32 sceKernelDeleteVTimer(SceUID uid)
{
	u32 error;
	int i;

	if (!get_vtimer(uid, &error))
		return hleLogError(LOG_sceKernel, error, "bad timer ID");

	i = uid_list_find(&vtimers, uid);
	if (i >= 0)
		uid_list_remove_at(&vtimers, i);
	return hleLogDebugOrError(LOG_sceKernel, kernel_object_destroy(uid, &kernel_vtimer_type));
}

u32 sceKernelGetVTimerBase(SceUID uid, u32 baseClockAddr)
{
	u32 error;
	const VTimer *vt = get_vtimer(uid, &error);

	if (!vt)
		return hleLogError(LOG_sceKernel, error, "bad timer ID");
	if (IsValid4AlignedRange(baseClockAddr, 8))
		WriteUnchecked_U64(vt->nvt.base, baseClockAddr);
	return hleLogDebug(LOG_sceKernel, 0);
}

/* Strange error code! But, it matches tests. */
static u64 bad_vtimer_wide(u32 error)
{
	hleLogError(LOG_sceKernel, -1, "bad timer ID. error=%08x", error);
	return (u64)(s64)-1;
}

u64 sceKernelGetVTimerBaseWide(SceUID uid)
{
	u32 error;
	const VTimer *vt = get_vtimer(uid, &error);

	return vt ? log_result(vt->nvt.base) : bad_vtimer_wide(error);
}

u32 sceKernelGetVTimerTime(SceUID uid, u32 timeClockAddr)
{
	u32 error;
	const VTimer *vt = get_vtimer(uid, &error);

	if (!vt)
		return hleLogError(LOG_sceKernel, error, "bad timer ID");
	if (IsValid4AlignedRange(timeClockAddr, 8))
		WriteUnchecked_U64(current_time(vt), timeClockAddr);
	return hleLogDebug(LOG_sceKernel, 0);
}

u64 sceKernelGetVTimerTimeWide(SceUID uid)
{
	u32 error;
	const VTimer *vt = get_vtimer(uid, &error);

	return vt ? log_result(current_time(vt)) : bad_vtimer_wide(error);
}

/* Returns what it was. */
static u64 set_time(VTimer *vt, u64 time)
{
	const u64 before = current_time(vt);

	vt->nvt.current = time - running_time(vt);

	/* Run if we're now passed the schedule. */
	schedule_vtimer(vt, vt->nvt.schedule);
	return before;
}

u32 sceKernelSetVTimerTime(SceUID uid, u32 timeClockAddr)
{
	u32 error;
	VTimer *vt = get_vtimer(uid, &error);

	if (!vt)
		return hleLogError(LOG_sceKernel, error, "bad timer ID");
	if (IsValid4AlignedRange(timeClockAddr, 8))
		WriteUnchecked_U64(set_time(vt, ReadUnchecked_U64(timeClockAddr)), timeClockAddr);
	return hleLogDebug(LOG_sceKernel, 0);
}

u64 sceKernelSetVTimerTimeWide(SceUID uid, u64 timeClock)
{
	u32 error;
	VTimer *vt;

	if (__IsInInterrupt())
	{
		hleLogWarning(LOG_sceKernel, -1, "in interrupt");
		return (u64)(s64)-1;
	}
	vt = get_vtimer(uid, &error);
	return vt ? log_result(set_time(vt, timeClock)) : bad_vtimer_wide(error);
}

u32 sceKernelStartVTimer(SceUID uid)
{
	u32 error;
	VTimer *vt;

	hleEatCycles(12200);
	if (uid == runningVTimer)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_VTID, "invalid vtimer - can't be runningVTimer");
	vt = get_vtimer(uid, &error);
	if (!vt)
		return hleLogError(LOG_sceKernel, error, "bad timer ID");
	if (vt->nvt.active)
		return hleLogDebug(LOG_sceKernel, 1);

	vt->nvt.active = 1;
	vt->nvt.base   = coretiming_us();
	if (vt->nvt.handlerAddr != 0)
		schedule_vtimer(vt, vt->nvt.schedule);
	return hleLogDebug(LOG_sceKernel, 0);
}

u32 sceKernelStopVTimer(SceUID uid)
{
	u32 error;
	VTimer *vt;

	if (uid == runningVTimer)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_VTID, "invalid vtimer - can't be runningVTimer");
	vt = get_vtimer(uid, &error);
	if (!vt)
		return hleLogError(LOG_sceKernel, error, "bad timer ID");
	if (vt->nvt.active == 0)
		return hleLogDebug(LOG_sceKernel, 0);

	/* This increases (current_time() includes nvt.current.) */
	vt->nvt.current = current_time(vt);
	vt->nvt.active  = 0;
	vt->nvt.base    = 0;
	return hleLogDebug(LOG_sceKernel, 1);
}

static void set_handler(VTimer *vt, u64 schedule, u32 handlerFuncAddr, u32 commonAddr)
{
	vt->nvt.handlerAddr = handlerFuncAddr;
	if (handlerFuncAddr)
		vt->nvt.commonAddr = commonAddr;
	else
		schedule = vt->nvt.schedule;
	schedule_vtimer(vt, schedule);
}

u32 sceKernelSetVTimerHandler(SceUID uid, u32 scheduleAddr, u32 handlerFuncAddr, u32 commonAddr)
{
	u64 schedule = 0;
	u32 error;
	VTimer *vt;

	hleEatCycles(900);
	if (uid == runningVTimer)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_VTID, "invalid vtimer - can't be runningVTimer");
	vt = get_vtimer(uid, &error);
	if (!vt)
		return hleLogError(LOG_sceKernel, error, "bad timer ID");

	hleEatCycles(2000);
	if (IsValidRange(scheduleAddr, 8))
		schedule = ReadUnchecked_U64(scheduleAddr);
	else
		ERROR_LOG(LOG_sceKernel, "sceKernelSetVTimerHandler: invalid schedule address %08x", scheduleAddr);

	set_handler(vt, schedule, handlerFuncAddr, commonAddr);
	return hleLogDebug(LOG_sceKernel, 0);
}

u32 sceKernelSetVTimerHandlerWide(SceUID uid, u64 schedule, u32 handlerFuncAddr, u32 commonAddr)
{
	u32 error;
	VTimer *vt;

	hleEatCycles(900);
	if (uid == runningVTimer)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_VTID, "invalid vtimer - can't be runningVTimer");
	vt = get_vtimer(uid, &error);
	if (!vt)
		return hleLogError(LOG_sceKernel, error, "bad timer ID");

	set_handler(vt, schedule, handlerFuncAddr, commonAddr);
	return hleLogDebug(LOG_sceKernel, 0);
}

u32 sceKernelCancelVTimerHandler(SceUID uid)
{
	if (uid == runningVTimer)
		return hleLogWarning(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_VTID, "invalid vtimer - can't be runningVTimer");
	return hleLogDebugOrError(LOG_sceKernel, cancel_handler(uid));
}

u32 sceKernelReferVTimerStatus(SceUID uid, u32 statusAddr)
{
	u32 error;
	const VTimer *vt = get_vtimer(uid, &error);

	if (!vt)
		return hleLogError(LOG_sceKernel, error, "bad timer ID");

	if (IsValid4AlignedAddress(statusAddr))
	{
		NativeVTimer status = vt->nvt;
		u32 size            = ReadUnchecked_U32(statusAddr);

		status.current = current_time(vt);
		if (size > sizeof(status))
			size = sizeof(status);
		MemcpyToGuest(statusAddr, &status, size);
	}
	return hleLogDebug(LOG_sceKernel, 0);
}

void _sceKernelReturnFromTimerHandler(void)
{
	ERROR_LOG(LOG_sceKernel, "_sceKernelReturnFromTimerHandler - should not be called!");
	hleNoLogVoid();
}
