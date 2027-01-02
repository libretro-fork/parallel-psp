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


#include "Common/Data/Collections/Pool.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceKernelAlarm.h"
#include "Core/HLE/sceKernelInterrupt.h"

#define NATIVEALARM_SIZE 20

typedef struct
{
	u32 size;
	u32 pad;
	u64 schedule;
	u32 handlerPtr;
	u32 commonPtr;
} NativeAlarm;

typedef struct
{
	KernelObject base;
	NativeAlarm alm;
} PSPAlarm;

static int alarmTimer = -1;
/* One for each interrupt that is pending, in the same order. */
static uid_list_t triggeredAlarm;

static KernelObject *alarm_create(void)
{
	return (KernelObject *)pool_alloc(sizeof(PSPAlarm));
}

static void alarm_destroy(KernelObject *o)
{
	pool_free(o);
}

static void alarm_do_state(PointerWrap *p, KernelObject *o)
{
	if (!state_section(p, "Alarm", 1, 1))
		return;
	STATE_DO(p, ((PSPAlarm *)o)->alm);
	state_section_end(p, "Alarm");
}

const kernel_type_t kernel_alarm_type = {
	SCE_KERNEL_TMID_Alarm, "Alarm", SCE_KERNEL_ERROR_UNKNOWN_ALMID, alarm_create, alarm_destroy, alarm_do_state
};

static PSPAlarm *get_alarm(SceUID id, u32 *error)
{
	return (PSPAlarm *)kernel_object_get(id, &kernel_alarm_type, error);
}

/* Re-arms an alarm from its handler's return value. That counts from the previous deadline, so a
 * repeating alarm doesn't drift by the time it takes to get into and out of the handler
 * (pspautotests threads/alarm/set) - unless that's already gone by, say with interrupts suspended
 * for a while, when it counts from now instead of firing to catch up (threads/alarm/alarm). */
static void rearm(PSPAlarm *alarm, u64 micro)
{
	const u64 now  = coretiming_us();
	const u64 next = alarm->alm.schedule + micro;

	alarm->alm.schedule = next > now ? next : now + micro;
	coretiming_schedule(US_TO_CYCLES(alarm->alm.schedule - now), alarmTimer, alarm->base.uid);
}

static bool alarm_run(int subintr)
{
	const SceUID alarmID = triggeredAlarm.count > 0 ? triggeredAlarm.ids[0] : 0;
	u32 error;
	PSPAlarm *alarm      = get_alarm(alarmID, &error);

	(void)subintr;
	if (!alarm)
	{
		WARN_LOG(LOG_sceKernel, "Ignoring deleted alarm %08x", alarmID);
		/* The next interrupt is for the next one. */
		if (triggeredAlarm.count > 0)
			uid_list_remove_at(&triggeredAlarm, 0);
		return false;
	}

	mips_set_pc(alarm->alm.handlerPtr);
	currentMIPS->r[MIPS_REG_A0] = alarm->alm.commonPtr;
	DEBUG_LOG(LOG_sceKernel, "Entering alarm %08x handler: %08x", alarmID, alarm->alm.handlerPtr);
	return true;
}

static void alarm_done(int subintr)
{
	const int result = currentMIPS->r[MIPS_REG_V0];
	SceUID alarmID;

	(void)subintr;
	if (triggeredAlarm.count == 0)
		return;
	alarmID = triggeredAlarm.ids[0];
	uid_list_remove_at(&triggeredAlarm, 0);

	/* A non-zero result means to reschedule. */
	if (result > 0)
	{
		u32 error;
		PSPAlarm *alarm = get_alarm(alarmID, &error);

		if (alarm)
		{
			DEBUG_LOG(LOG_sceKernel, "Rescheduling alarm %08x for +%dus", alarmID, result);
			rearm(alarm, result);
		}
		else
		{
			/* The handler can have deleted its own alarm, in which case there's nothing to reschedule. */
			WARN_LOG(LOG_sceKernel, "Alarm %08x requested a reschedule but no longer exists", alarmID);
		}
		return;
	}

	if (result < 0)
		WARN_LOG(LOG_sceKernel, "Alarm requested reschedule for negative value %u, ignoring", (unsigned)result);
	DEBUG_LOG(LOG_sceKernel, "Finished alarm %08x", alarmID);

	/* Delete the alarm if it's not rescheduled. */
	kernel_object_destroy(alarmID, &kernel_alarm_type);
}

static const intr_ops_t alarm_ops = { alarm_run, alarm_done };

static void alarm_trigger(u64 userdata, int cyclesLate)
{
	const SceUID uid = (SceUID)userdata;

	(void)cyclesLate;
	if (kernel_object_is(uid, &kernel_alarm_type))
	{
		uid_list_add(&triggeredAlarm, uid);
		__TriggerInterrupt(PSP_INTR_IMMEDIATE, PSP_SYSTIMER0_INTR, PSP_INTR_SUB_NONE);
	}
}

void __KernelAlarmShutdown(void)
{
	uid_list_free(&triggeredAlarm);
}

void __KernelAlarmInit(void)
{
	triggeredAlarm.count = 0;
	__RegisterIntrHandler(PSP_SYSTIMER0_INTR, &alarm_ops);
	/* On hardware a thread that keeps running loses ~70us to an alarm handler, and one the handler
	 * wakes runs ~50us after it (pspautotests threads/scheduling/alarmcosts). */
	__SetIntrHandlerCosts(PSP_SYSTIMER0_INTR, (int)US_TO_CYCLES(17), (int)US_TO_CYCLES(40));
	alarmTimer = coretiming_register("Alarm", alarm_trigger);
}

void __KernelAlarmDoState(PointerWrap *p)
{
	if (!state_section(p, "sceKernelAlarm", 1, 1))
		return;
	STATE_DO(p, alarmTimer);
	uid_list_do_state(p, &triggeredAlarm);
	alarmTimer = coretiming_restore(alarmTimer, "Alarm", alarm_trigger);
	state_section_end(p, "sceKernelAlarm");
}

static SceUID set_alarm(u64 micro, u32 handlerPtr, u32 commonPtr)
{
	/* A few thousand years, so the conversion to cycles doesn't overflow. */
	const u64 longest = (u64)1 << 52;
	PSPAlarm *alarm;
	SceUID uid;

	if (!IsValidAddress(handlerPtr))
		return SCE_KERNEL_ERROR_ILLEGAL_ADDR;

	alarm = (PSPAlarm *)alarm_create();
	if (!alarm)
		return SCE_KERNEL_ERROR_NO_MEMORY;
	uid = kernel_object_add(&alarm->base, &kernel_alarm_type);

	alarm->alm.size       = NATIVEALARM_SIZE;
	alarm->alm.handlerPtr = handlerPtr;
	alarm->alm.commonPtr  = commonPtr;

	/* On hardware the call takes about 40us, and the alarm doesn't go off sooner than about 215us
	 * after the deadline is taken however short it's asked to be (pspautotests
	 * threads/scheduling/alarmcosts). The status still shows the time asked for. */
	hleEatCycles((int)US_TO_CYCLES(20));
	alarm->alm.schedule = coretiming_us() + micro;
	if (micro < 215)
		micro = 215;
	else if (micro > longest)
		micro = longest;
	coretiming_schedule(US_TO_CYCLES(micro), alarmTimer, uid);
	hleEatCycles((int)US_TO_CYCLES(20));
	return uid;
}

SceUID sceKernelSetAlarm(u32 micro, u32 handlerPtr, u32 commonPtr)
{
	return hleLogDebug(LOG_sceKernel, set_alarm(micro, handlerPtr, commonPtr));
}

SceUID sceKernelSetSysClockAlarm(u32 microPtr, u32 handlerPtr, u32 commonPtr)
{
	/* Note: we read 8 bytes here, so the whole range has to be valid, not just the first word. */
	if (!IsValid4AlignedRange(microPtr, 8))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid microPtr");
	return hleLogDebug(LOG_sceKernel, set_alarm(ReadUnchecked_U64(microPtr), handlerPtr, commonPtr));
}

int sceKernelCancelAlarm(SceUID uid)
{
	coretiming_unschedule(alarmTimer, uid);
	return hleLogDebug(LOG_sceKernel, kernel_object_destroy(uid, &kernel_alarm_type));
}

int sceKernelReferAlarmStatus(SceUID uid, u32 infoPtr)
{
	u32 error;
	const PSPAlarm *alarm = get_alarm(uid, &error);
	u32 size;

	if (!alarm)
		return hleLogError(LOG_sceKernel, error, "invalid alarm");
	if (!IsValidRange(infoPtr, NATIVEALARM_SIZE))
		return hleLogError(LOG_sceKernel, -1);

	size = ReadUnchecked_U32(infoPtr);

	/* Alarms actually respect size and write (kinda) what it can hold. */
	if (size > 0)
		WriteUnchecked_U32(alarm->alm.size, infoPtr);
	if (size > 4)
		WriteUnchecked_U64(alarm->alm.schedule, infoPtr + 4);
	if (size > 12)
		WriteUnchecked_U32(alarm->alm.handlerPtr, infoPtr + 12);
	if (size > 16)
		WriteUnchecked_U32(alarm->alm.commonPtr, infoPtr + 16);
	return hleLogDebug(LOG_sceKernel, 0);
}
