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

#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceUmd.h"

/* The states of the drive. */
enum {
	PSP_UMD_INIT        = 0x00,
	PSP_UMD_NOT_PRESENT = 0x01,
	PSP_UMD_PRESENT     = 0x02,
	PSP_UMD_CHANGED     = 0x04,
	PSP_UMD_NOT_READY   = 0x08,
	PSP_UMD_READY       = 0x10,
	PSP_UMD_READABLE    = 0x20
};

enum {
	PSP_UMD_TYPE_GAME  = 0x10,
	PSP_UMD_TYPE_VIDEO = 0x20,
	PSP_UMD_TYPE_AUDIO = 0x40
};

#define MICRO_DELAY_ACTIVATE 4000
/* Does not include PSP_UMD_CHANGED. */
#define UMD_STAT_ALLOW_WAIT (PSP_UMD_NOT_PRESENT | PSP_UMD_PRESENT | PSP_UMD_NOT_READY | PSP_UMD_READY | PSP_UMD_READABLE)

static bool umdActivated = true;
static u32 umdStatus;
static u32 umdErrorStat;
static int driveCBId;
static int umdStatTimeoutEvent  = -1;
static int umdStatChangeEvent   = -1;
static int umdInsertChangeEvent = -1;
static wait_list_t waits;

static bool replacePermit;
static bool umdInserted = true;

/* There is only the drive to wait on, it isn't an object. */
static const wait_kind_t umd_waits = { WAITTYPE_UMD, NULL, 0, sizeof(SceUID), -1, false };

static u32 drive_state(void)
{
	if (!umdInserted)
		return PSP_UMD_NOT_PRESENT;

	/* Most games seem to expect the disc to be ready early on, active or not.
	 * It seems like the PSP sets this state when the disc is "ready". */
	return PSP_UMD_PRESENT | PSP_UMD_READY | (umdActivated ? PSP_UMD_READABLE : 0);
}

static bool is_waiting(SceUID threadID)
{
	return wait_verify(threadID, WAITTYPE_UMD, 1);
}

static void wake_threads(void)
{
	int i = 0;

	while (i < waits.count)
	{
		const SceUID threadID = *(const SceUID *)wait_list_at(&umd_waits, &waits, i);
		u32 error;

		if (is_waiting(threadID))
		{
			/* Only if they are still waiting do we keep them in the list. */
			if ((__KernelGetWaitValue(threadID, &error) & drive_state()) == 0)
			{
				i++;
				continue;
			}
			__KernelResumeThreadFromWait(threadID, 0);
		}
		wait_list_remove(&umd_waits, &waits, i);
	}
}

static void stat_change(u64 userdata, int cyclesLate)
{
	(void)cyclesLate;
	umdActivated = userdata != 0;
	wake_threads();
}

static void insert_change(u64 userdata, int cyclesLate)
{
	(void)userdata;
	(void)cyclesLate;
	umdInserted = true;
	wake_threads();
}

static void stat_timeout(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	u32 error;

	(void)cyclesLate;
	/* Assuming it's still waiting. */
	if (__KernelGetWaitID(threadID, WAITTYPE_UMD, &error) == 1)
		__KernelResumeThreadFromWait(threadID, SCE_KERNEL_ERROR_WAIT_TIMEOUT);
	wait_list_remove_thread(&umd_waits, &waits, threadID);
}

static void umd_begin_callback(SceUID threadID, SceUID prevCallbackId)
{
	const SceUID key = prevCallbackId == 0 ? threadID : prevCallbackId;
	s64 left;

	if (!is_waiting(threadID))
	{
		WARN_LOG(LOG_sceIo, "sceUmdWaitDriveStatCB: beginning callback with bad wait id?");
		return;
	}
	/* Shouldn't happen: each nesting level pauses under its own key, and on hardware a callback can
	 * nest only one level (a CB wait that would go deeper never returns.) */
	if (wait_list_is_paused(&umd_waits, &waits, key))
		return;

	/* A deadline of 0 means the wait has no timeout. */
	left = coretiming_unschedule(umdStatTimeoutEvent, threadID);
	wait_list_pause(&umd_waits, &waits, key, threadID, left != 0 ? coretiming_ticks() + left : 0);
	DEBUG_LOG(LOG_sceIo, "sceUmdWaitDriveStatCB: Suspending lock wait for callback");
}

static void umd_end_callback(SceUID threadID, SceUID prevCallbackId)
{
	const SceUID key = prevCallbackId == 0 ? threadID : prevCallbackId;
	SceUID waiter;
	u64 deadline;
	s64 left;
	u32 error;

	if (!wait_list_unpause(&umd_waits, &waits, key, threadID, &waiter, &deadline))
	{
		WARN_LOG(LOG_sceIo, "__UmdEndCallback(): UMD paused wait missing");
		__KernelResumeThreadFromWait(threadID, 0);
		return;
	}

	/* TODO: Don't wake up if __KernelCurHasReadyCallbacks()? */

	if ((__KernelGetWaitValue(threadID, &error) & drive_state()) != 0)
	{
		__KernelResumeThreadFromWait(threadID, 0);
		return;
	}

	left = deadline - coretiming_ticks();
	if (left < 0 && deadline != 0)
	{
		__KernelResumeThreadFromWait(threadID, SCE_KERNEL_ERROR_WAIT_TIMEOUT);
		return;
	}
	if (deadline != 0)
		coretiming_schedule(left, umdStatTimeoutEvent, threadID);
	wait_list_insert(&umd_waits, &waits, waits.count, &waiter);
	DEBUG_LOG(LOG_sceIo, "sceUmdWaitDriveStatCB: Resuming lock wait for callback");
}

void __UmdShutdown(void)
{
	wait_list_free(&waits);
}

void __UmdInit(void)
{
	umdStatTimeoutEvent  = coretiming_register("UmdTimeout", stat_timeout);
	umdStatChangeEvent   = coretiming_register("UmdChange", stat_change);
	umdInsertChangeEvent = coretiming_register("UmdInsertChange", insert_change);
	umdActivated  = true;
	umdStatus     = 0;
	umdErrorStat  = 0;
	driveCBId     = 0;
	replacePermit = false;
	wait_list_free(&waits);

	__KernelRegisterWaitTypeFuncs(WAITTYPE_UMD, umd_begin_callback, umd_end_callback, NULL);
}

void __UmdDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceUmd", 1, 3);

	if (!ver)
		return;
	STATE_DO(p, umdActivated);
	STATE_DO(p, umdStatus);
	STATE_DO(p, umdErrorStat);
	STATE_DO(p, driveCBId);
	STATE_DO(p, umdStatTimeoutEvent);
	umdStatTimeoutEvent = coretiming_restore(umdStatTimeoutEvent, "UmdTimeout", stat_timeout);
	STATE_DO(p, umdStatChangeEvent);
	umdStatChangeEvent = coretiming_restore(umdStatChangeEvent, "UmdChange", stat_change);
	wait_list_do_state(p, &umd_waits, &waits);

	if (ver > 1)
		STATE_DO(p, replacePermit);
	else
		replacePermit = false;
	if (ver > 2)
	{
		STATE_DO(p, umdInsertChangeEvent);
		STATE_DO(p, umdInserted);
	}
	else
	{
		umdInsertChangeEvent = -1;
		umdInserted          = true;
	}
	umdInsertChangeEvent = coretiming_restore(umdInsertChangeEvent, "UmdInsertChange", insert_change);
	state_section_end(p, "sceUmd");
}

static int sceUmdCheckMedium(void)
{
	/* non-zero: disc in drive */
	return hleLogDebug(LOG_sceKernel, umdInserted ? 1 : 0);
}

/* A user mode caller can't pass a kernel address. (mediaman.prx checks these with k1.) */
static bool is_user_address(u32 addr)
{
	return (addr & 0x80000000) == 0;
}

static u32 sceUmdGetDiscInfo(u32 infoAddr)
{
	/* The size of the structure, which has the type behind it. */
	if (!IsValidRange(infoAddr, 8) || !is_user_address(infoAddr) || !is_user_address(infoAddr + 4) || ReadUnchecked_U32(infoAddr) != 8)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
	WriteUnchecked_U32(PSP_UMD_TYPE_GAME, infoAddr + 4);
	return hleLogDebug(LOG_sceIo, 0);
}

static int sceUmdActivate(u32 mode, u32 namePtr)
{
	const char *name;
	u32 notifyArg = PSP_UMD_PRESENT | PSP_UMD_READABLE;

	if (mode < 1 || mode > 2)
		return hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
	/* The firmware compares the name before checking the pointer, so a bad one crashes there. */
	name = namePtr != 0 ? GetCharPointer(namePtr) : NULL;
	if (!name || strncmp(name, "disc0:", 7) != 0 || !is_user_address(namePtr))
		return hleLogWarning(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT, "bad name");

	/* PSP_UMD_READY will be returned when sceKernelGetCompiledSdkVersion() != 0 */
	if (sceKernelGetCompiledSdkVersion() != 0)
		notifyArg |= PSP_UMD_READY;
	if (driveCBId != 0)
		__KernelNotifyCallback(driveCBId, notifyArg);

	/* Don't activate immediately, take time to "spin up." */
	coretiming_remove(umdStatChangeEvent);
	coretiming_schedule(US_TO_CYCLES(MICRO_DELAY_ACTIVATE), umdStatChangeEvent, 1);

	if (mode != 1)
		return hleLogError(LOG_sceIo, 0, "UNTESTED");
	return hleLogDebug(LOG_sceIo, 0);
}

static int sceUmdDeactivate(u32 mode, u32 namePtr)
{
	/* Why 18?  No idea. */
	if (mode > 18)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
	/* Unlike sceUmdActivate(), the name isn't compared, and only mode 2 requires one. */
	if ((mode == 2 && namePtr == 0) || !is_user_address(namePtr))
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT, "bad name");

	if (driveCBId != 0)
		__KernelNotifyCallback(driveCBId, PSP_UMD_PRESENT | PSP_UMD_READY);
	coretiming_remove(umdStatChangeEvent);
	stat_change(0, 0);

	if (mode != 1)
		return hleLogError(LOG_sceIo, 0, "UNTESTED mode != 1");
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceUmdRegisterUMDCallBack(u32 cbId)
{
	if (!kernel_object_is(cbId, &kernel_callback_type))
		return hleLogDebug(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
	/* There's only ever one. */
	driveCBId = cbId;
	return hleLogDebug(LOG_sceIo, 0);
}

static int sceUmdUnRegisterUMDCallBack(int cbId)
{
	if (cbId != driveCBId)
		return hleLogError(LOG_sceIo, SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT);
	driveCBId = 0;
	return hleLogDebug(LOG_sceIo, sceKernelGetCompiledSdkVersion() > 0x3000000 ? 0 : cbId);
}

static u32 sceUmdGetDriveStat(void)
{
	const u32 state = drive_state();

	if (!umdInserted)
		return hleLogWarning(LOG_sceIo, state, "sceUmdGetDriveStat: UMD is taking out for switch UMD");
	/* This one can be very spammy. */
	return hleLogVerbose(LOG_sceIo, state, "0x%02x=sceUmdGetDriveStat()", state);
}

/* An error of a wait for the drive to reach a certain state, or 0. */
static u32 check_wait(u32 stat)
{
	if ((stat & UMD_STAT_ALLOW_WAIT) == 0)
		return SCE_KERNEL_ERROR_ERRNO_INVALID_ARGUMENT;
	if (!__KernelIsDispatchEnabled())
		return SCE_KERNEL_ERROR_CAN_NOT_WAIT;
	if (__IsInInterrupt())
		return SCE_KERNEL_ERROR_ILLEGAL_CONTEXT;
	return 0;
}

/* The firmware waits on an event flag holding the drive state (mediaman.prx), and passes no
 * timeout at all for 0, so that waits forever. */
static void start_wait(u32 stat, u32 timeout, bool callbacks)
{
	const SceUID threadID = __KernelGetCurThread();

	if (timeout != 0)
	{
		/* Measured on hardware. Oddly, the CB version doesn't have the shortest step. */
		if (timeout <= 1 && !callbacks)
			timeout = 25;
		else if (timeout <= 209)
			timeout = 240;
		coretiming_schedule(US_TO_CYCLES((int)timeout), umdStatTimeoutEvent, threadID);
	}
	wait_list_insert(&umd_waits, &waits, waits.count, &threadID);
	__KernelWaitCurThread(WAITTYPE_UMD, 1, stat, 0, callbacks, "umd stat waited");
}

static int sceUmdWaitDriveStat(u32 stat)
{
	const u32 error = check_wait(stat);

	if (error != 0)
		return hleLogDebug(LOG_sceIo, error, "can't wait");

	hleEatCycles(520);
	if ((stat & drive_state()) == 0)
	{
		start_wait(stat, 0, false);
		return hleLogDebug(LOG_sceIo, 0, "waiting");
	}
	return hleLogDebug(LOG_sceIo, 0);
}

static int sceUmdWaitDriveStatWithTimer(u32 stat, u32 timeout)
{
	const u32 error = check_wait(stat);

	if (error != 0)
		return hleLogDebug(LOG_sceIo, error, "can't wait");

	hleEatCycles(520);
	if ((stat & drive_state()) == 0)
	{
		start_wait(stat, timeout, false);
		return hleLogDebug(LOG_sceIo, 0, "waiting");
	}
	hleReSchedule("umd stat checked");
	return hleLogDebug(LOG_sceIo, 0);
}

static int sceUmdWaitDriveStatCB(u32 stat, u32 timeout)
{
	const u32 error = check_wait(stat);

	if (error != 0)
		return hleLogDebug(LOG_sceIo, error, "can't wait");

	hleEatCycles(520);
	hleCheckCurrentCallbacks();
	if ((stat & drive_state()) == 0)
	{
		start_wait(stat, timeout, true);
		return hleLogDebug(LOG_sceIo, 0, "waiting");
	}
	hleReSchedule("umd stat waited");
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceUmdCancelWaitDriveStat(void)
{
	int i;

	for (i = 0; i < waits.count; i++)
	{
		const SceUID threadID = *(const SceUID *)wait_list_at(&umd_waits, &waits, i);

		coretiming_unschedule(umdStatTimeoutEvent, threadID);
		if (is_waiting(threadID))
			__KernelResumeThreadFromWait(threadID, SCE_KERNEL_ERROR_WAIT_CANCEL);
	}
	waits.count = 0;
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceUmdGetErrorStat(void)
{
	return hleLogDebug(LOG_sceIo, umdErrorStat);
}

static u32 sceUmdReplaceProhibit(void)
{
	replacePermit = false;
	return hleLogDebug(LOG_sceIo, 0);
}

static u32 sceUmdReplacePermit(void)
{
	replacePermit = true;
	return hleLogDebug(LOG_sceIo, 0);
}

HLE_WRAP2(HLE_RET, sceUmdActivate, N, N)
HLE_WRAP0(HLE_RET, sceUmdGetDriveStat)
HLE_WRAP0(HLE_RET, sceUmdCheckMedium)
HLE_WRAP2(HLE_RET, sceUmdDeactivate, N, N)
HLE_WRAP1(HLE_RET, sceUmdWaitDriveStat, N)
HLE_WRAP2(HLE_RET, sceUmdWaitDriveStatWithTimer, N, N)
HLE_WRAP2(HLE_RET, sceUmdWaitDriveStatCB, N, N)
HLE_WRAP0(HLE_RET, sceUmdCancelWaitDriveStat)
HLE_WRAP0(HLE_RET, sceUmdGetErrorStat)
HLE_WRAP1(HLE_RET, sceUmdGetDiscInfo, N)
HLE_WRAP1(HLE_RET, sceUmdRegisterUMDCallBack, N)
HLE_WRAP1(HLE_RET, sceUmdUnRegisterUMDCallBack, N)
HLE_WRAP0(HLE_RET, sceUmdReplaceProhibit)
HLE_WRAP0(HLE_RET, sceUmdReplacePermit)

static const HLEFunction sceUmdUser[] = {
	{0XC6183D47, &Wrap_sceUmdActivate,               "sceUmdActivate",               'i', "is"},
	{0X6B4A146C, &Wrap_sceUmdGetDriveStat,            "sceUmdGetDriveStat",           'x', ""  },
	{0X46EBB729, &Wrap_sceUmdCheckMedium,             "sceUmdCheckMedium",            'i', ""  },
	{0XE83742BA, &Wrap_sceUmdDeactivate,             "sceUmdDeactivate",             'i', "xs"},
	{0X8EF08FCE, &Wrap_sceUmdWaitDriveStat,           "sceUmdWaitDriveStat",          'i', "x" },
	{0X56202973, &Wrap_sceUmdWaitDriveStatWithTimer, "sceUmdWaitDriveStatWithTimer", 'i', "xx"},
	{0X4A9E5E29, &Wrap_sceUmdWaitDriveStatCB,        "sceUmdWaitDriveStatCB",        'i', "xx"},
	{0X6AF9B50A, &Wrap_sceUmdCancelWaitDriveStat,     "sceUmdCancelWaitDriveStat",    'x', ""  },
	{0X20628E6F, &Wrap_sceUmdGetErrorStat,            "sceUmdGetErrorStat",           'x', ""  },
	{0X340B7686, &Wrap_sceUmdGetDiscInfo,             "sceUmdGetDiscInfo",            'x', "x" },
	{0XAEE7404D, &Wrap_sceUmdRegisterUMDCallBack,     "sceUmdRegisterUMDCallBack",    'x', "x" },
	{0XBD2BDE07, &Wrap_sceUmdUnRegisterUMDCallBack,   "sceUmdUnRegisterUMDCallBack",  'i', "i" },
	{0X87533940, &Wrap_sceUmdReplaceProhibit,         "sceUmdReplaceProhibit",        'x', ""  },
	{0XCBE9F02A, &Wrap_sceUmdReplacePermit,           "sceUmdReplacePermit",          'x', ""  },
	{0X14C6C45C, NULL,                                    "sceUmdUnuseUMDInMsUsbWlan",    '?', ""  },
	{0XB103FA38, NULL,                                    "sceUmdUseUMDInMsUsbWlan",      '?', ""  },
	{0X1A2485D2, NULL,                                    "sceUmdUseUMDDetectIntr",       '?', ""  },
	{0X3BA4EC53, NULL,                                    "sceUmdUnuseUMDDetectIntr",     '?', ""  },
};

void Register_sceUmdUser(void)
{
	RegisterHLEModule("sceUmdUser", ARRAY_SIZE(sceUmdUser), sceUmdUser);
}
