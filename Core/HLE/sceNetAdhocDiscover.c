/* Copyright (c) 2013- PPSSPP Project.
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
/* Finding the console of a group: it only looks as if it did, and ends when the game stops it.
 *
 * Note1: When canceling the progress, Legend Of The Dragon will use DiscoverStop -> AdhocctlDisconnect -> DiscoverTerm (when
 * status changed to 2)
 * Note2: When result = NO_PEER_FOUND or PEER_FOUND the progress can no longer be canceled on Legend Of The Dragon */

#include "Common/LogC.h"
#include "Core/ConfigC.h"
#include "Core/HLE/AdhocInternal.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/MemMapC.h"
#include "Core/Util/BlockAllocator.h"

/* In case of less stack than that. AdhocDiscover seems to be storing some data in the stack. */
#define ERROR_STACK          0x80410005u
#define MIN_STACK_INIT       0x0FE0
#define MIN_STACK            0x0FF0

/* sceNetAdhocDiscoverGetStatus */
enum
{
	STATUS_NONE        = 0,
	STATUS_IN_PROGRESS = 1,
	STATUS_COMPLETED   = 2
};

/* The parameters: 32 bits (SleepMode? ie. 0 on on Legend Of The Dragon, 1 on Dissidia 012), the group's name, 32 bits (size
 * of something? ie. 0x3c on Legend Of The Dragon, 0x14 on Dissidia 012), and the result */
#define PARAM_SIZE           20
#define PARAM_MODE           0
#define PARAM_RESULT         16

enum
{
	RESULT_NO_PEER_FOUND = 0,  /* Initial value */
	RESULT_CANCELED      = 1,  /* CANCELED or STOPPED? */
	RESULT_PEER_FOUND    = 2,
	RESULT_ABORTED       = 3   /* Internal Error occured? */
};

/* What the library works with, based on Legend Of The Dragon:
 * The 1st 24 x 32bit(addr) seems to be pointers to subroutine containings
 * sceNetAdhocctlCreate/sceNetAdhocctlJoin/sceNetAdhocctlDisconnect/sceNetAdhocctlScan/sceNetRand/
 * sceKernelGetSystemTimeWide/etc.
 * Offset 0x60: 10 00 06 06
 * Offset 0x70: FF FF FF FF (before Init) -> 00 00 00 00 (after Init) -> FF FF FF FF (after Term): Seems to be value returned
 * from sceNetAdhocctl_lib_F8BABD85, and the address (0x000010A0) seems to be the lowest one for storing data
 * Offset 0x80: 00 -> 0B/0C/0D/13 -> 00: This seems to be (current step?) at address at 0x000010B0, something todo with
 * param->unknown1(sleep mode?)
 * Offset 0x84: 00 -> 03 -> 03: somekind of State? Something todo with param->unknown1(sleep mode?) along with data at
 * 0x000010B0 (current step?)
 * Offset 0x98: 0000 -> 0000/0200 -> 0000: This seems to be somekind of flags at 0x000010C8 (ie. *((int *) 0x000010C8) = (var4
 * | 0x00000080)), something todo with data at 0x000010B0 (current step?)
 * Offset 0xA0: WLAN channel from sceUtilityGetSystemParamInt
 * Offset 0xA4: Seems to be at 0x000010D4 and related to RequestSuspend
 * Offset 0xA8: paramAddr
 * The rest are zeroed */
#define WORK_SIZE            256   /* not sure how large it supposed to be */
#define WORK_CALLBACK        0x70
#define WORK_STEP            0x80
#define WORK_STATE           0x84
#define WORK_FLAGS           0x98
#define WORK_CHANNEL         0xA0
#define WORK_SUSPEND         0xA4
#define WORK_PARAM           0xA8

static int discover_status;
static bool discover_stopping;
static u32 discover_param;
static u32 discover_work;

void adhoc_discover_init(void)
{
	discover_status   = STATUS_NONE;
	discover_stopping = false;
	discover_param    = 0;
	discover_work     = 0;
}

/* Return value: 0/0x80410005/0x80411301/error returned from sceNetAdhocctl_lib_F8BABD85[/error returned from
 * sceUtilityGetSystemParamInt?]
 * TODO: setup adhocctl state callback handler to detects state change (using
 * sceNetAdhocctl_lib_F8BABD85(stateCallbackFunction=0x09F436F8, adhocctlStateCallbackArg=0x0) on JPCSP+prx), and check whether
 * we're already in the correct group and change the status and result accordingly */
static int sceNetAdhocDiscoverInitStart(u32 param)
{
	u32 size = WORK_SIZE;
	u32 mode;

	if (sceKernelCheckThreadStack() < MIN_STACK_INIT)
		return (int)hleLogError(LOG_sceNet, ERROR_STACK, "too little stack");
	if (discover_work == 0)
	{
		/* The address returned on DiscoverUpdate seems to be much higher than the param address, closer to the internal
		 * stateCallbackFunction address */
		const u32 addr = block_alloc(&userMemory, &size, true, "AdhocDiscover");

		if (!IsValidAddress(addr))
			return (int)hleLogError(LOG_sceNet, ERROR_STACK, "no memory");
		discover_work = addr;
		MemsetGuest(discover_work, 0, size);
	}
	/* TODO: Need to findout whether using invalid params or param address will return an error code or not */
	if (!IsValidRange(param, PARAM_SIZE))
		return (int)hleLogError(LOG_sceNet, -1, "invalid param?");
	discover_param = param;

	mode = ReadUnchecked_U32(param + PARAM_MODE);
	WriteUnchecked_U32(0x06060010, discover_work + 0x60);
	WriteUnchecked_U32(0xffffffff, discover_work + WORK_CALLBACK);
	if (mode <= 1)
	{
		WriteUnchecked_U32(mode == 0 ? 0x0B : 0x0F, discover_work + WORK_STEP);
		WriteUnchecked_U32(mode == 0 ? 0x03 : 0x04, discover_work + WORK_STATE);
	}
	WriteUnchecked_U32(0, discover_work + WORK_FLAGS);
	WriteUnchecked_U32(config_adhoc_channel(), discover_work + WORK_CHANNEL);
	WriteUnchecked_U32(0, discover_work + WORK_SUSPEND);
	WriteUnchecked_U32(param, discover_work + WORK_PARAM);

	discover_stopping = false;
	discover_status   = STATUS_IN_PROGRESS;
	WriteUnchecked_U32(RESULT_NO_PEER_FOUND, param + PARAM_RESULT);
	return (int)hleLogInfo(LOG_sceNet, 0, "UNIMPL, mode %08x", mode);
}

static int sceNetAdhocDiscoverStop(void)
{
	if (sceKernelCheckThreadStack() < MIN_STACK)
		return (int)hleLogError(LOG_sceNet, ERROR_STACK, "too little stack");
	if (discover_work && IsValid4AlignedRange(discover_work, WORK_SIZE))
	{
		const u32 step = ReadUnchecked_U32(discover_work + WORK_STEP);

		if (step != 0 && step != 0x13)
		{
			WriteUnchecked_U32(ReadUnchecked_U32(discover_work + WORK_FLAGS) | 0x20, discover_work + WORK_FLAGS);
			WriteUnchecked_U32(0, discover_work + WORK_SUSPEND);
		}
	}
	/* FIXME: Doesn't seems to be immediately changed the status, may be waiting until Disconnected from Adhocctl before
	 * changing the status to Completed? */
	discover_stopping = true;
	return (int)hleLogWarning(LOG_sceNet, 0, "UNIMPL");
}

/* Using result = RESULT_NO_PEER_FOUND will trigger Legend Of The Dragon to call sceNetAdhocctlGetPeerList after DiscoverTerm
 * TODO: Use sceNetAdhocctl_lib_1C679240 to remove adhocctl state callback handler setup in sceNetAdhocDiscoverInitStart */
static int sceNetAdhocDiscoverTerm(void)
{
	discover_status = STATUS_NONE;
	if (discover_work)
		block_free(&userMemory, discover_work);
	discover_work     = 0;
	discover_stopping = false;
	return (int)hleLogWarning(LOG_sceNet, 0, "UNIMPL");
}

/* Returning 2 will trigger Legend Of The Dragon to call sceNetAdhocctlGetPeerList (only happened if it was the first
 * sceNetAdhocDiscoverGetStatus after sceNetAdhocDiscoverInitStart) */
static int sceNetAdhocDiscoverGetStatus(void)
{
	if (sceKernelCheckThreadStack() < MIN_STACK)
		return (int)hleLogError(LOG_sceNet, ERROR_STACK, "too little stack");
	return (int)hleLogDebug(LOG_sceNet, discover_status, "UNIMPL");
}

/* FIXME: Not sure what is this syscall used for, may be related to Sleep Mode and can be triggered by using Power/Hold
 * Switch? (based on what's written on Dissidia 012) It can return 0x80411303 (Already Suspended?).
 * Since we don't know what this supposed to do, may be we should cancel the progress for now? */
static int sceNetAdhocDiscoverRequestSuspend(void)
{
	if (sceKernelCheckThreadStack() < MIN_STACK)
		return (int)hleLogError(LOG_sceNet, ERROR_STACK, "too little stack");
	discover_stopping = true;
	return (int)hleLogError(LOG_sceNet, 0, "UNIMPL");
}

/* FIXME: Based on JPCSP+prx, it seems to be returning a pointer to the internal buffer/struct (only when status = 1 ?), But
 * when i stepped the code it returns 0 (might be a bug on JPCSP LLE Logging?) */
static int sceNetAdhocDiscoverUpdate(void)
{
	if (sceKernelCheckThreadStack() < MIN_STACK)
		return (int)hleLogError(LOG_sceNet, ERROR_STACK, "too little stack");
	if (discover_status == STATUS_IN_PROGRESS && discover_stopping)
	{
		discover_status = STATUS_COMPLETED;
		if (discover_param)
			WriteUnchecked_U32(RESULT_CANCELED, discover_param + PARAM_RESULT);
	}
	return (int)hleDelayResult(hleLogDebug(LOG_sceNet, 0, "UNIMPL"), "adhoc discover update", 300);
}

HLE_WRAP1(HLE_RET, sceNetAdhocDiscoverInitStart, N)
HLE_WRAP0(HLE_RET, sceNetAdhocDiscoverUpdate)
HLE_WRAP0(HLE_RET, sceNetAdhocDiscoverGetStatus)
HLE_WRAP0(HLE_RET, sceNetAdhocDiscoverTerm)
HLE_WRAP0(HLE_RET, sceNetAdhocDiscoverStop)
HLE_WRAP0(HLE_RET, sceNetAdhocDiscoverRequestSuspend)

static const HLEFunction sceNetAdhocDiscover[] =
{
	{0X941B3877, Wrap_sceNetAdhocDiscoverInitStart,             "sceNetAdhocDiscoverInitStart",           'i', "x"        },
	{0X52DE1B97, Wrap_sceNetAdhocDiscoverUpdate,                "sceNetAdhocDiscoverUpdate",              'i', ""         },
	{0X944DDBC6, Wrap_sceNetAdhocDiscoverGetStatus,             "sceNetAdhocDiscoverGetStatus",           'i', ""         },
	{0XA2246614, Wrap_sceNetAdhocDiscoverTerm,                  "sceNetAdhocDiscoverTerm",                'i', ""         },
	{0XF7D13214, Wrap_sceNetAdhocDiscoverStop,                  "sceNetAdhocDiscoverStop",                'i', ""         },
	{0XA423A21B, Wrap_sceNetAdhocDiscoverRequestSuspend,        "sceNetAdhocDiscoverRequestSuspend",      'i', ""         },
};

void Register_sceNetAdhocDiscover(void)
{
	RegisterHLEModule("sceNetAdhocDiscover", ARRAY_SIZE(sceNetAdhocDiscover), sceNetAdhocDiscover);
}
