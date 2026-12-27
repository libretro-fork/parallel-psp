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

#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceUsb.h"

enum {
	USB_STATUS_STOPPED      = 0x001,
	USB_STATUS_STARTED      = 0x002,
	USB_STATUS_DISCONNECTED = 0x010,
	USB_STATUS_CONNECTED    = 0x020,
	USB_STATUS_DEACTIVATED  = 0x100,
	USB_STATUS_ACTIVATED    = 0x200
};

/* TODO: Map by driver name */
static bool usbStarted;
/* TODO: Check actual status */
static bool usbConnected = true;
/* TODO: Activation by product id */
static bool usbActivated;

static int usbWaitTimer = -1;
static uid_list_t waitingThreads;

static int current_state(void)
{
	if (!usbStarted)
		return 0;
	return USB_STATUS_STARTED
		| (usbConnected ? USB_STATUS_CONNECTED : USB_STATUS_DISCONNECTED)
		| (usbActivated ? USB_STATUS_ACTIVATED : USB_STATUS_DEACTIVATED);
}

/* All of it, or with a mode any of it. */
static bool match_state(int state, u32 mode)
{
	const int match = state & current_state();

	return mode == 0 ? match == state : match != 0;
}

static void remove_waiting(SceUID threadID)
{
	const int i = uid_list_find(&waitingThreads, threadID);

	if (i >= 0)
		uid_list_remove_at(&waitingThreads, i);
}

static void wait_timed_out(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	u32 error;
	const u32 timeoutPtr  = __KernelGetWaitTimeoutPtr(threadID, &error);

	(void)cyclesLate;
	if (IsValidRange(timeoutPtr, 4))
		WriteUnchecked_U32(0, timeoutPtr);

	remove_waiting(threadID);
	__KernelResumeThreadFromWait(threadID, SCE_ERROR_USB_WAIT_TIMEOUT);
	__KernelReSchedule("wait timed out");
}

/* Wakes the threads that waited for how things are now. */
static void update_state(void)
{
	int i = 0;

	while (i < waitingThreads.count)
	{
		const SceUID threadID = waitingThreads.ids[i];
		u32 error;
		const int state       = __KernelGetWaitID(threadID, WAITTYPE_USB, &error);
		u32 timeoutPtr;

		if (error != 0 || !match_state(state, __KernelGetWaitValue(threadID, &error)))
		{
			i++;
			continue;
		}
		uid_list_remove_at(&waitingThreads, i);

		timeoutPtr = __KernelGetWaitTimeoutPtr(threadID, &error);
		if (IsValidRange(timeoutPtr, 4) && usbWaitTimer != -1)
		{
			/* Remove any event for this thread. */
			s64 left = coretiming_unschedule(usbWaitTimer, threadID);

			if (left < 0)
				left = 0;
			WriteUnchecked_U32((u32)CYCLES_TO_US(left), timeoutPtr);
		}
		__KernelResumeThreadFromWait(threadID, current_state());
	}
}

void __UsbInit(void)
{
	usbStarted           = false;
	usbConnected         = true;
	usbActivated         = false;
	waitingThreads.count = 0;
	usbWaitTimer         = coretiming_register("UsbWaitTimeout", wait_timed_out);
}

void __UsbDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceUsb", 1, 3);

	if (!ver)
		return;
	if (ver >= 2)
	{
		STATE_DO(p, usbStarted);
		STATE_DO(p, usbConnected);
	}
	else
	{
		usbStarted   = false;
		usbConnected = true;
	}
	STATE_DO(p, usbActivated);
	if (ver >= 3)
	{
		uid_list_do_state(p, &waitingThreads);
		STATE_DO(p, usbWaitTimer);
	}
	else
	{
		waitingThreads.count = 0;
		usbWaitTimer         = -1;
	}
	usbWaitTimer = coretiming_restore(usbWaitTimer, "UsbWaitTimeout", wait_timed_out);
	state_section_end(p, "sceUsb");
}

static int sceUsbStart(const char *driverName, u32 argsSize, u32 argsPtr)
{
	(void)driverName;
	(void)argsSize;
	(void)argsPtr;
	usbStarted = true;
	update_state();
	return hleLogInfo(LOG_HLE, 0);
}

static int sceUsbStop(const char *driverName, u32 argsSize, u32 argsPtr)
{
	(void)driverName;
	(void)argsSize;
	(void)argsPtr;
	usbStarted = false;
	update_state();
	return hleLogInfo(LOG_HLE, 0);
}

static int sceUsbGetState(void)
{
	return hleLogDebug(LOG_HLE, usbStarted ? current_state() : (int)0x80243007);
}

static int sceUsbActivate(u32 pid)
{
	(void)pid;
	usbActivated = true;
	update_state();
	return hleLogDebug(LOG_HLE, 0);
}

static int sceUsbDeactivate(u32 pid)
{
	(void)pid;
	usbActivated = false;
	update_state();
	return hleLogDebug(LOG_HLE, 0);
}

static int sceUsbWaitState(int state, u32 waitMode, u32 timeoutPtr)
{
	const SceUID threadID = __KernelGetCurThread();

	hleEatCycles(10000);

	if (waitMode >= 2)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_ILLEGAL_MODE, "invalid mode");
	if (state == 0)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_EVF_ILPAT, "bad state");
	if (match_state(state, waitMode))
		return hleLogDebug(LOG_HLE, current_state());

	/* We'll have to wait as long as it takes.  Cleanup first, just in case. */
	remove_waiting(threadID);
	uid_list_add(&waitingThreads, threadID);

	/* This calls wait_timed_out() later, unless we cancel it. */
	if (IsValidRange(timeoutPtr, 4) && usbWaitTimer != -1)
		coretiming_schedule(US_TO_CYCLES((int)ReadUnchecked_U32(timeoutPtr)), usbWaitTimer, threadID);
	__KernelWaitCurThread(WAITTYPE_USB, state, waitMode, timeoutPtr, false, "usb state waited");
	return hleLogDebug(LOG_HLE, 0, "waiting");
}

static int sceUsbWaitStateCB(int state, u32 waitMode, u32 timeoutPtr)
{
	(void)state;
	(void)waitMode;
	(void)timeoutPtr;
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static int sceUsbstorBootSetCapacity(u32 capacity)
{
	(void)capacity;
	return hleLogError(LOG_HLE, 0, "unimplemented");
}

/* Purpose unknown - JPCSP names it after its NID and returns 0. */
static int sceUsb_8BFC3DE8(u32 arg)
{
	(void)arg;
	return hleLogWarning(LOG_sceMisc, 0, "UNIMPL");
}

HLE_WRAP1(HLE_RET, sceUsb_8BFC3DE8, N)
HLE_WRAP3(HLE_RET, sceUsbStart, S, N, N)
HLE_WRAP3(HLE_RET, sceUsbStop, S, N, N)
HLE_WRAP0(HLE_RET, sceUsbGetState)
HLE_WRAP1(HLE_RET, sceUsbActivate, N)
HLE_WRAP1(HLE_RET, sceUsbDeactivate, N)
HLE_WRAP3(HLE_RET, sceUsbWaitState, N, N, N)
HLE_WRAP3(HLE_RET, sceUsbWaitStateCB, N, N, N)
HLE_WRAP1(HLE_RET, sceUsbstorBootSetCapacity, N)

static const HLEFunction sceUsb[] = {
	{0X8BFC3DE8, &Wrap_sceUsb_8BFC3DE8,          "sceUsb_8BFC3DE8",                         'i', "x"  },
	{0XAE5DE6AF, &Wrap_sceUsbStart,            "sceUsbStart",                             'i', "sxx"},
	{0XC2464FA0, &Wrap_sceUsbStop,             "sceUsbStop",                              'i', "sxx"},
	{0XC21645A4, &Wrap_sceUsbGetState,           "sceUsbGetState",                          'i', ""   },
	{0X4E537366, NULL,                               "sceUsbGetDrvList",                        '?', ""   },
	{0X112CC951, NULL,                               "sceUsbGetDrvState",                       '?', ""   },
	{0X586DB82C, &Wrap_sceUsbActivate,           "sceUsbActivate",                          'i', "x"  },
	{0XC572A9C8, &Wrap_sceUsbDeactivate,         "sceUsbDeactivate",                        'i', "x"  },
	{0X5BE0E002, &Wrap_sceUsbWaitState,        "sceUsbWaitState",                         'x', "xip"},
	{0X616F2B61, &Wrap_sceUsbWaitStateCB,      "sceUsbWaitStateCB",                       'x', "xip"},
	{0X1C360735, NULL,                               "sceUsbWaitCancel",                        '?', ""   },
};

static const HLEFunction sceUsbstor[] = {
	{0X60066CFE, NULL,                               "sceUsbstorGetStatus",                     '?', ""   },
};

static const HLEFunction sceUsbstorBoot[] = {
	{0XE58818A8, &Wrap_sceUsbstorBootSetCapacity,"sceUsbstorBootSetCapacity",               'i', "x"  },
	{0X594BBF95, NULL,                               "sceUsbstorBootSetLoadAddr",               '?', ""   },
	{0X6D865ECD, NULL,                               "sceUsbstorBootGetDataSize",               '?', ""   },
	{0XA1119F0D, NULL,                               "sceUsbstorBootSetStatus",                 '?', ""   },
	{0X1F080078, NULL,                               "sceUsbstorBootRegisterNotify",            '?', ""   },
	{0XA55C9E16, NULL,                               "sceUsbstorBootUnregisterNotify",          '?', ""   },
};

void Register_sceUsb(void)
{
	RegisterHLEModule("sceUsbstor", ARRAY_SIZE(sceUsbstor), sceUsbstor);
	RegisterHLEModule("sceUsbstorBoot", ARRAY_SIZE(sceUsbstorBoot), sceUsbstorBoot);
	RegisterHLEModule("sceUsb", ARRAY_SIZE(sceUsb), sceUsb);
}
