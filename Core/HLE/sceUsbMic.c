/* Copyright (c) 2019- PPSSPP Project.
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

#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/sceUsbMic.h"

/* There is no microphone: what a game records is a sawtooth, and takes the time it should. */

typedef struct
{
	SceUID threadID;
	u32 addr;
	int needSize;
	u32 sampleRate;
} MicWaitInfo;

static int eventMicBlockingResume = -1;

static MicWaitInfo *waiting;
static int waiting_count;
static int waiting_capacity;

static u32 numNeedSamples;
static u32 curSampleRate;
static u32 curChannels;
static u32 readMicDataLength;
static u32 curTargetAddr;
static int micState;        /* 0 means stopped, 1 means started, for save state. */

static void mic_resume(u64 userdata, int cyclesLate)
{
	const SceUID threadID = (SceUID)userdata;
	int i                 = 0;
	u32 error;

	(void)cyclesLate;
	while (i < waiting_count)
	{
		const MicWaitInfo info = waiting[i];

		if (info.threadID != threadID || __KernelGetWaitID(threadID, WAITTYPE_MICINPUT, &error) == 0)
		{
			i++;
			continue;
		}
		if (info.needSize > 0)
		{
			const u32 size = ClampValidSizeAt(info.addr, info.needSize);
			u8 *out        = GetPointerWriteUnchecked(info.addr);
			u32 j;

			for (j = 0; j < size; j++)
				out[j] = (u8)j;
		}
		readMicDataLength += info.needSize;
		DEBUG_LOG(LOG_HLE, "sceUsbMic: Waking up thread(%d)", threadID);
		__KernelResumeThreadFromWait(threadID, __KernelGetWaitValue(threadID, &error));
		waiting_count--;
		memmove(&waiting[i], &waiting[i + 1], (waiting_count - i) * sizeof(*waiting));
	}
}

static void mic_reset(void)
{
	waiting_count     = 0;
	numNeedSamples    = 0;
	curTargetAddr     = 0;
	readMicDataLength = 0;
	micState          = 0;
}

void __UsbMicInit(void)
{
	mic_reset();
	curSampleRate          = 44100;
	curChannels            = 1;
	eventMicBlockingResume = coretiming_register("MicBlockingResume", mic_resume);
}

void __UsbMicShutdown(void)
{
	mic_reset();
	free(waiting);
	waiting          = NULL;
	waiting_capacity = 0;
}

static bool reserve_waiting(int count)
{
	MicWaitInfo *grown;

	if (count <= waiting_capacity)
		return true;
	grown = (MicWaitInfo *)realloc(waiting, count * 2 * sizeof(*waiting));
	if (!grown)
		return false;
	waiting          = grown;
	waiting_capacity = count * 2;
	return true;
}

void __UsbMicDoState(PointerWrap *p)
{
	const int ver    = state_section(p, "sceUsbMic", 0, 3);
	/* Nothing asks anymore, it always was. */
	bool isNeedInput = true;
	int count;

	if (!ver)
	{
		/* Still need to restore the event (unless this is a save that failed earlier.) */
		if (state_loading(p))
		{
			mic_reset();
			eventMicBlockingResume = -1;
			eventMicBlockingResume = coretiming_restore(eventMicBlockingResume, "MicBlockingResume", mic_resume);
		}
		return;
	}
	STATE_DO(p, numNeedSamples);
	count = state_count(p, waiting_count, sizeof(*waiting));
	if (!reserve_waiting(count))
	{
		count = 0;
		state_fail(p);
	}
	waiting_count = count;
	if (count > 0)
		state_do(p, waiting, count * sizeof(*waiting));
	STATE_DO(p, isNeedInput);
	STATE_DO(p, curSampleRate);
	STATE_DO(p, curChannels);
	STATE_DO(p, micState);
	if (ver > 1)
		STATE_DO(p, eventMicBlockingResume);
	else
		eventMicBlockingResume = -1;
	eventMicBlockingResume = coretiming_restore(eventMicBlockingResume, "MicBlockingResume", mic_resume);

	if (ver > 2)
	{
		STATE_DO(p, curTargetAddr);
		STATE_DO(p, readMicDataLength);
	}
	else if (state_loading(p))
	{
		curTargetAddr     = 0;
		readMicDataLength = 0;
	}
	state_section_end(p, "sceUsbMic");
}

int __MicReadDataLength(void)
{
	return readMicDataLength;
}

u32 __MicInput(u32 maxSamples, u32 sampleRate, u32 bufAddr, mic_type_t type, bool block)
{
	const int size       = maxSamples << 1;
	const u32 result     = type == MIC_CAMERA ? (u32)size : maxSamples;
	const SceUID current = __KernelGetCurThread();

	curSampleRate     = sampleRate;
	curChannels       = 1;
	curTargetAddr     = bufAddr;
	numNeedSamples    = maxSamples;
	readMicDataLength = 0;
	micState          = 1;

	if (!block || !reserve_waiting(waiting_count + 1))
		return result;

	coretiming_schedule(US_TO_CYCLES(sampleRate != 0 ? (u64)(u32)size * 1000000 / 2 / sampleRate : 0), eventMicBlockingResume, current);
	waiting[waiting_count].threadID   = current;
	waiting[waiting_count].addr       = bufAddr;
	waiting[waiting_count].needSize   = size;
	waiting[waiting_count].sampleRate = sampleRate;
	waiting_count++;
	DEBUG_LOG(LOG_HLE, "MicInputBlocking: blocking thread(%d)", current);
	__KernelWaitCurThread(WAITTYPE_MICINPUT, 1, size, 0, false, "blocking microphone");
	return result;
}

static int sceUsbMicPollInputEnd(void)
{
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

/* 0 if it is. */
static u32 check_input(u32 maxSamples, u32 sampleRate, u32 bufAddr)
{
	if (!IsValidAddress(bufAddr))
		return -1;
	if (maxSamples == 0 || (maxSamples & 0x3F) != 0)
		return SCE_ERROR_USBMIC_INVALID_MAX_SAMPLES;
	if (sampleRate != 44100 && sampleRate != 22050 && sampleRate != 11025)
		return SCE_ERROR_USBMIC_INVALID_SAMPLERATE;
	return 0;
}

static int sceUsbMicInputBlocking(u32 maxSamples, u32 sampleRate, u32 bufAddr)
{
	const u32 error = check_input(maxSamples, sampleRate, bufAddr);

	if (error != 0)
		return hleLogError(LOG_HLE, error);
	return hleLogInfo(LOG_HLE, __MicInput(maxSamples, sampleRate, bufAddr, MIC_USB, true));
}

static int sceUsbMicInputInitEx(u32 paramAddr)
{
	(void)paramAddr;
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static int sceUsbMicInput(u32 maxSamples, u32 sampleRate, u32 bufAddr)
{
	const u32 error = check_input(maxSamples, sampleRate, bufAddr);

	if (error != 0)
		return hleLogError(LOG_HLE, error);
	return hleLogWarning(LOG_HLE, __MicInput(maxSamples, sampleRate, bufAddr, MIC_USB, false), "UNTESTED");
}

static int sceUsbMicGetInputLength(void)
{
	return hleLogError(LOG_HLE, __MicReadDataLength() / 2, "UNTESTED");
}

static int sceUsbMicInputInit(int unknown1, int inputVolume, int unknown2)
{
	(void)unknown1;
	(void)inputVolume;
	(void)unknown2;
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static int sceUsbMicWaitInputEnd(void)
{
	/* Hack: Just task switch so other threads get to do work. Helps Beaterator (although recording does not appear to work correctly). */
	return hleDelayResult(hleLogWarning(LOG_HLE, 0, "UNIMPL"), "MicWait", 100);
}

HLE_WRAP0(HLE_RET, sceUsbMicPollInputEnd)
HLE_WRAP3(HLE_RET, sceUsbMicInputBlocking, N, N, N)
HLE_WRAP1(HLE_RET, sceUsbMicInputInitEx, N)
HLE_WRAP3(HLE_RET, sceUsbMicInput, N, N, N)
HLE_WRAP0(HLE_RET, sceUsbMicGetInputLength)
HLE_WRAP3(HLE_RET, sceUsbMicInputInit, N, N, N)
HLE_WRAP0(HLE_RET, sceUsbMicWaitInputEnd)

static const HLEFunction sceUsbMic[] = {
	{0x06128E42, &Wrap_sceUsbMicPollInputEnd,   "sceUsbMicPollInputEnd",   'i', ""   },
	{0x2E6DCDCD, &Wrap_sceUsbMicInputBlocking,  "sceUsbMicInputBlocking",  'i', "xxx"},
	{0x45310F07, &Wrap_sceUsbMicInputInitEx,    "sceUsbMicInputInitEx",    'i', "x"  },
	{0x5F7F368D, &Wrap_sceUsbMicInput,          "sceUsbMicInput",          'i', "xxx"},
	{0x63400E20, &Wrap_sceUsbMicGetInputLength, "sceUsbMicGetInputLength", 'i', ""   },
	{0xB8E536EB, &Wrap_sceUsbMicInputInit,      "sceUsbMicInputInit",      'i', "iii"},
	{0xF899001C, &Wrap_sceUsbMicWaitInputEnd,   "sceUsbMicWaitInputEnd",   'i', ""   },
};

void Register_sceUsbMic(void)
{
	RegisterHLEModule("sceUsbMic", ARRAY_SIZE(sceUsbMic), sceUsbMic);
}
