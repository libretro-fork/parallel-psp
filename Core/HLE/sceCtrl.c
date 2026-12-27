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

#include <math.h>
#include <string.h>

#include <retro_atomic.h>

#include "Core/CompatFlags.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/UidList.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceKernelInterrupt.h"

/* Index for the two analog directions */
#define CTRL_ANALOG_X      0
#define CTRL_ANALOG_Y      1
#define CTRL_ANALOG_CENTER 128

#define CTRL_MODE_DIGITAL  0
#define CTRL_MODE_ANALOG   1

#define NUM_CTRL_BUFFERS   64

enum {
	CTRL_WAIT_POSITIVE = 1,
	CTRL_WAIT_NEGATIVE = 2
};

typedef struct
{
	u32 frame;
	u32 buttons;
	/* The PSP has only one stick, but has space for more info.
	 * The second stick is populated for HD remasters and possibly in the PSP emulator on PS3/Vita. */
	u8 analog[2][2];
	u8 unused[4];
} CtrlData;

typedef struct
{
	u32 btnMake;
	u32 btnBreak;
	u32 btnPress;
	u32 btnRelease;
} CtrlLatch;

static bool analogEnabled;
static int ctrlLatchBufs;
static u32 ctrlOldButtons;

static CtrlData ctrlBufs[NUM_CTRL_BUFFERS];
static u32 ctrlBuf;
static u32 ctrlBufRead;
static CtrlLatch latch;
static u32 dialogBtnMake;

static int ctrlIdleReset = -1;
static int ctrlIdleBack  = -1;
static int ctrlCycle;
static int ctrlTimer     = -1;
static uid_list_t waitingThreads;

/* The host's input, set from any thread and sampled by the emulation thread. Analog is packed:
 * byte (stick * 2 + axis). Not in states. */
static retro_atomic_int_t inputButtons = RETRO_ATOMIC_INT_INITIALIZER(0);
static retro_atomic_int_t inputAnalog  = RETRO_ATOMIC_INT_INITIALIZER((int)0x80808080u);

static void set_bits(retro_atomic_int_t *value, u32 clear, u32 set)
{
	int cur;

	do
		cur = retro_atomic_load_relaxed_int(value);
	while (!retro_atomic_cas_int(value, cur, (int)(((u32)cur & ~clear) | set)));
}

static u8 rotated(float value)
{
	value += 128;
	return (u8)(value < 0.0f ? 0.0f : value > 255.0f ? 255.0f : value);
}

static void update_latch(void)
{
	const u32 buttons = (u32)retro_atomic_load_acquire_int(&inputButtons);
	const u32 analog  = (u32)retro_atomic_load_acquire_int(&inputAnalog);
	const u32 changed = buttons ^ ctrlOldButtons;
	CtrlData *data    = &ctrlBufs[ctrlBuf];

	memset(data, 0, sizeof(*data));
	data->frame   = (u32)coretiming_us();
	data->buttons = buttons;
	if (analogEnabled)
	{
		data->analog[0][CTRL_ANALOG_X] = (u8)analog;
		data->analog[0][CTRL_ANALOG_Y] = (u8)(analog >> 8);
		data->analog[1][CTRL_ANALOG_X] = (u8)(analog >> 16);
		data->analog[1][CTRL_ANALOG_Y] = (u8)(analog >> 24);
		if (psp_compat_flags()->DaxterRotatedAnalogStick)
		{
			/* For some reason, Daxter rotates the analog input, by 15 degrees. See #17015 */
			const float cosAngle = 0.965925813f;
			const float sinAngle = 0.258819044f;
			const float x        = (float)(data->analog[0][CTRL_ANALOG_X] - 128);
			const float y        = (float)(data->analog[0][CTRL_ANALOG_Y] - 128);

			data->analog[0][CTRL_ANALOG_X] = rotated(x * cosAngle - y * sinAngle);
			data->analog[0][CTRL_ANALOG_Y] = rotated(x * sinAngle + y * cosAngle);
		}
	}
	else
		memset(data->analog, CTRL_ANALOG_CENTER, sizeof(data->analog));

	latch.btnMake    |= buttons & changed;
	latch.btnBreak   |= ctrlOldButtons & changed;
	latch.btnPress   |= buttons;
	latch.btnRelease |= ~buttons;
	dialogBtnMake    |= buttons & changed;
	ctrlLatchBufs++;
	ctrlOldButtons    = buttons;

	ctrlBuf = (ctrlBuf + 1) % NUM_CTRL_BUFFERS;
	/* If we wrapped around, push the read head forward.
	 * TODO: Is this right? */
	if (ctrlBufRead == ctrlBuf)
		ctrlBufRead = (ctrlBufRead + 1) % NUM_CTRL_BUFFERS;
}

u32 __CtrlPeekButtons(void)
{
	return (u32)retro_atomic_load_acquire_int(&inputButtons);
}

u32 __CtrlReadLatch(void)
{
	const u32 ret = dialogBtnMake;

	dialogBtnMake = 0;
	return ret;
}

void __CtrlUpdateButtons(u32 bitsToSet, u32 bitsToClear)
{
	set_bits(&inputButtons, bitsToClear & CTRL_MASK_USER, bitsToSet & CTRL_MASK_USER);
}

static u32 analog_byte(float value)
{
	const int scaled = (int)ceil(value * 127.5f + 127.5f);

	return scaled < 0 ? 0 : scaled > 255 ? 255 : scaled;
}

void __CtrlSetAnalogXY(int stick, float x, float y)
{
	/* TODO: We might have too many negations of Y... */
	set_bits(&inputAnalog, 0xFFFFu << (stick * 16), (analog_byte(x) | analog_byte(-y) << 8) << (stick * 16));
}

static int read_single_buffer(u32 address, bool negative)
{
	CtrlData *data = GUEST_PTR(CtrlData, address);

	if (!data)
		return 0;
	*data       = ctrlBufs[ctrlBufRead];
	ctrlBufRead = (ctrlBufRead + 1) % NUM_CTRL_BUFFERS;

	/* Mask out buttons games aren't allowed to see. */
	data->buttons &= CTRL_MASK_USER;
	if (negative)
		data->buttons = ~data->buttons;
	return 1;
}

static int read_buffer(u32 address, u32 nBufs, bool negative, bool peek)
{
	const u32 resetRead = ctrlBufRead;
	u32 available       = nBufs;
	int done            = 0;
	u32 i;

	if (nBufs > NUM_CTRL_BUFFERS)
		return SCE_KERNEL_ERROR_INVALID_SIZE;
	/* Peeks always work, they just go go from now X buffers. */
	if (!peek)
	{
		if (!__KernelIsDispatchEnabled())
			return SCE_KERNEL_ERROR_CAN_NOT_WAIT;
		if (__IsInInterrupt())
			return SCE_KERNEL_ERROR_ILLEGAL_CONTEXT;
		available = (ctrlBuf - ctrlBufRead + NUM_CTRL_BUFFERS) % NUM_CTRL_BUFFERS;
		if (available > nBufs)
			available = nBufs;
	}

	ctrlBufRead = (ctrlBuf - available + NUM_CTRL_BUFFERS) % NUM_CTRL_BUFFERS;
	for (i = 0; i < available; i++)
		done += read_single_buffer(address + i * (u32)sizeof(CtrlData), negative);
	if (peek)
		ctrlBufRead = resetRead;
	return done;
}

static void do_sample(void)
{
	/* This samples the ctrl data into the buffers and updates the latch. */
	update_latch();

	/* Wake up a single thread that was waiting for the buffer. */
	while (waitingThreads.count > 0 && ctrlBuf != ctrlBufRead)
	{
		const SceUID threadID = waitingThreads.ids[0];
		u32 error;
		const SceUID wait     = __KernelGetWaitID(threadID, WAITTYPE_CTRL, &error);

		uid_list_remove_at(&waitingThreads, 0);
		/* Make sure it didn't get woken or something. */
		if (wait == 0)
			continue;
		__KernelResumeThreadFromWait(threadID, read_single_buffer(__KernelGetWaitValue(threadID, &error), wait == CTRL_WAIT_NEGATIVE));
		__KernelReSchedule("ctrl buffers updated");
		break;
	}
}

void __CtrlVblank(void)
{
	/* This always runs, so make sure we're in vblank mode. */
	if (ctrlCycle == 0)
		do_sample();
}

static void timer_update(u64 userdata, int cyclesLate)
{
	(void)userdata;
	/* This only runs in timer mode (ctrlCycle > 0.) */
	coretiming_schedule(US_TO_CYCLES(ctrlCycle) - cyclesLate, ctrlTimer, 0);
	do_sample();
}

void __CtrlInit(void)
{
	int i;

	ctrlTimer = coretiming_register("CtrlSampleTimer", timer_update);

	ctrlIdleReset  = -1;
	ctrlIdleBack   = -1;
	ctrlCycle      = 0;
	ctrlBuf        = 1;
	ctrlBufRead    = 0;
	ctrlOldButtons = 0;
	ctrlLatchBufs  = 0;
	dialogBtnMake  = 0;
	analogEnabled  = false;

	/* Start with everything released. */
	memset(&latch, 0, sizeof(latch));
	latch.btnRelease = 0xffffffff;
	retro_atomic_store_release_int(&inputButtons, 0);
	retro_atomic_store_release_int(&inputAnalog, (int)0x80808080u);

	memset(ctrlBufs, 0, sizeof(ctrlBufs));
	for (i = 0; i < NUM_CTRL_BUFFERS; i++)
		memset(ctrlBufs[i].analog, CTRL_ANALOG_CENTER, sizeof(ctrlBufs[i].analog));
}

void __CtrlDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceCtrl", 1, 3);

	if (!ver)
		return;

	STATE_DO(p, analogEnabled);
	STATE_DO(p, ctrlLatchBufs);
	STATE_DO(p, ctrlOldButtons);

	STATE_DO(p, ctrlBufs);
	if (ver <= 2)
		state_skip(p, sizeof(CtrlData));
	STATE_DO(p, ctrlBuf);
	STATE_DO(p, ctrlBufRead);
	ctrlBuf     %= NUM_CTRL_BUFFERS;
	ctrlBufRead %= NUM_CTRL_BUFFERS;
	STATE_DO(p, latch);
	if (ver >= 2)
		STATE_DO(p, dialogBtnMake);
	else
		dialogBtnMake = 0;

	STATE_DO(p, ctrlIdleReset);
	STATE_DO(p, ctrlIdleBack);
	STATE_DO(p, ctrlCycle);
	uid_list_do_state(p, &waitingThreads);

	STATE_DO(p, ctrlTimer);
	ctrlTimer = coretiming_restore(ctrlTimer, "CtrlSampleTimer", timer_update);
	state_section_end(p, "sceCtrl");
}

void __CtrlShutdown(void)
{
	uid_list_free(&waitingThreads);
}

static u32 sceCtrlSetSamplingCycle(u32 cycle)
{
	const u32 prev = ctrlCycle;

	if ((cycle > 0 && cycle < 5555) || cycle > 20000)
		return hleLogWarning(LOG_sceCtrl, SCE_KERNEL_ERROR_INVALID_VALUE);

	ctrlCycle = cycle;
	if (prev > 0)
		coretiming_unschedule(ctrlTimer, 0);
	if (cycle > 0)
		coretiming_schedule(US_TO_CYCLES(ctrlCycle), ctrlTimer, 0);
	return hleLogDebug(LOG_sceCtrl, prev);
}

static int sceCtrlGetSamplingCycle(u32 cyclePtr)
{
	if (IsValidAddress(cyclePtr))
		WriteUnchecked_U32(ctrlCycle, cyclePtr);
	return hleLogDebug(LOG_sceCtrl, 0);
}

static u32 sceCtrlSetSamplingMode(u32 mode)
{
	const u32 prev = analogEnabled ? CTRL_MODE_ANALOG : CTRL_MODE_DIGITAL;

	if (mode > 1)
		return hleLogError(LOG_sceCtrl, SCE_KERNEL_ERROR_INVALID_MODE);
	analogEnabled = mode == CTRL_MODE_ANALOG;
	return hleLogDebug(LOG_sceCtrl, prev);
}

static int sceCtrlGetSamplingMode(u32 modePtr)
{
	if (IsValidAddress(modePtr))
		WriteUnchecked_U32(analogEnabled ? CTRL_MODE_ANALOG : CTRL_MODE_DIGITAL, modePtr);
	return hleLogDebug(LOG_sceCtrl, 0);
}

static int sceCtrlSetIdleCancelThreshold(int idleReset, int idleBack)
{
	if (idleReset < -1 || idleBack < -1 || idleReset > 128 || idleBack > 128)
		return hleLogError(LOG_sceCtrl, SCE_KERNEL_ERROR_INVALID_VALUE);
	ctrlIdleReset = idleReset;
	ctrlIdleBack  = idleBack;
	return hleLogDebug(LOG_sceCtrl, 0);
}

static int sceCtrlGetIdleCancelThreshold(u32 idleResetPtr, u32 idleBackPtr)
{
	if (idleResetPtr && !IsValid4AlignedAddress(idleResetPtr))
		return hleLogError(LOG_sceCtrl, SCE_KERNEL_ERROR_PRIV_REQUIRED);
	if (idleBackPtr && !IsValid4AlignedAddress(idleBackPtr))
		return hleLogError(LOG_sceCtrl, SCE_KERNEL_ERROR_PRIV_REQUIRED);

	if (idleResetPtr)
		WriteUnchecked_U32(ctrlIdleReset, idleResetPtr);
	if (idleBackPtr)
		WriteUnchecked_U32(ctrlIdleBack, idleBackPtr);
	return hleLogDebug(LOG_sceCtrl, 0);
}

static int read_or_wait(u32 ctrlDataPtr, u32 nBufs, bool negative)
{
	const int done = read_buffer(ctrlDataPtr, nBufs, negative, false);

	hleEatCycles(330);
	if (done != 0)
		return hleLogDebug(LOG_sceCtrl, done);
	uid_list_add(&waitingThreads, __KernelGetCurThread());
	__KernelWaitCurThread(WAITTYPE_CTRL, negative ? CTRL_WAIT_NEGATIVE : CTRL_WAIT_POSITIVE, ctrlDataPtr, 0, false, "ctrl buffer waited");
	return hleLogDebug(LOG_sceCtrl, done, "waiting");
}

int sceCtrlReadBufferPositive(u32 ctrlDataPtr, u32 nBufs)
{
	return read_or_wait(ctrlDataPtr, nBufs, false);
}

static int sceCtrlReadBufferNegative(u32 ctrlDataPtr, u32 nBufs)
{
	return read_or_wait(ctrlDataPtr, nBufs, true);
}

/* Some homebrew call these in a tight loop - so VERBOSE it is. */
static int sceCtrlPeekBufferPositive(u32 ctrlDataPtr, u32 nBufs)
{
	const int done = read_buffer(ctrlDataPtr, nBufs, false, true);

	hleEatCycles(330);
	return hleLogVerbose(LOG_sceCtrl, done);
}

static int sceCtrlPeekBufferNegative(u32 ctrlDataPtr, u32 nBufs)
{
	const int done = read_buffer(ctrlDataPtr, nBufs, true, true);

	hleEatCycles(330);
	return hleLogVerbose(LOG_sceCtrl, done);
}

static void write_user_latch(u32 address)
{
	CtrlLatch *user = GUEST_PTR(CtrlLatch, address);

	if (!user)
		return;
	*user           = latch;
	user->btnBreak &= CTRL_MASK_USER;
	user->btnMake  &= CTRL_MASK_USER;
	user->btnPress &= CTRL_MASK_USER;
	if (ctrlLatchBufs > 0)
		user->btnRelease |= ~CTRL_MASK_USER;
}

static u32 sceCtrlPeekLatch(u32 latchDataPtr)
{
	write_user_latch(latchDataPtr);
	return hleLogDebug(LOG_sceCtrl, ctrlLatchBufs);
}

static u32 sceCtrlReadLatch(u32 latchDataPtr)
{
	const int bufs = ctrlLatchBufs;

	write_user_latch(latchDataPtr);
	memset(&latch, 0, sizeof(latch));
	ctrlLatchBufs = 0;
	return hleLogDebug(LOG_sceCtrl, bufs);
}

HLE_WRAP1(HLE_RET, sceCtrlSetSamplingMode, N)
HLE_WRAP1(HLE_RET, sceCtrlSetSamplingCycle, N)
HLE_WRAP1(HLE_RET, sceCtrlGetSamplingCycle, N)
HLE_WRAP1(HLE_RET, sceCtrlGetSamplingMode, N)
HLE_WRAP2(HLE_RET, sceCtrlReadBufferPositive, N, N)
HLE_WRAP2(HLE_RET, sceCtrlPeekBufferPositive, N, N)
HLE_WRAP2(HLE_RET, sceCtrlPeekBufferNegative, N, N)
HLE_WRAP2(HLE_RET, sceCtrlReadBufferNegative, N, N)
HLE_WRAP1(HLE_RET, sceCtrlPeekLatch, N)
HLE_WRAP1(HLE_RET, sceCtrlReadLatch, N)
HLE_WRAP2(HLE_RET, sceCtrlSetIdleCancelThreshold, N, N)
HLE_WRAP2(HLE_RET, sceCtrlGetIdleCancelThreshold, N, N)

static const HLEFunction sceCtrl[] = {
	{0X3E65A0EA, NULL,                                "sceCtrlInit",                      '?', ""  }, /* (int unknown), init with 0 */
	{0X1F4011E6, &Wrap_sceCtrlSetSamplingMode,        "sceCtrlSetSamplingMode",           'x', "x" },
	{0X6A2774F3, &Wrap_sceCtrlSetSamplingCycle,       "sceCtrlSetSamplingCycle",          'x', "x" },
	{0X02BAAD91, &Wrap_sceCtrlGetSamplingCycle,       "sceCtrlGetSamplingCycle",          'i', "x" },
	{0XDA6B76A1, &Wrap_sceCtrlGetSamplingMode,        "sceCtrlGetSamplingMode",           'i', "x" },
	{0X1F803938, &Wrap_sceCtrlReadBufferPositive,     "sceCtrlReadBufferPositive",        'i', "xx"},
	{0X3A622550, &Wrap_sceCtrlPeekBufferPositive,     "sceCtrlPeekBufferPositive",        'i', "xx"},
	{0XC152080A, &Wrap_sceCtrlPeekBufferNegative,     "sceCtrlPeekBufferNegative",        'i', "xx"},
	{0X60B81F86, &Wrap_sceCtrlReadBufferNegative,     "sceCtrlReadBufferNegative",        'i', "xx"},
	{0XB1D0E5CD, &Wrap_sceCtrlPeekLatch,              "sceCtrlPeekLatch",                 'i', "x" },
	{0X0B588501, &Wrap_sceCtrlReadLatch,              "sceCtrlReadLatch",                 'i', "x" },
	{0X348D99D4, NULL,                                "sceCtrlSetSuspendingExtraSamples", '?', ""  },
	{0XAF5960F3, NULL,                                "sceCtrlGetSuspendingExtraSamples", '?', ""  },
	{0XA68FD260, NULL,                                "sceCtrlClearRapidFire",            '?', ""  },
	{0X6841BE1A, NULL,                                "sceCtrlSetRapidFire",              '?', ""  },
	{0XA7144800, &Wrap_sceCtrlSetIdleCancelThreshold, "sceCtrlSetIdleCancelThreshold",    'i', "ii"},
	{0X687660FA, &Wrap_sceCtrlGetIdleCancelThreshold, "sceCtrlGetIdleCancelThreshold",    'i', "xx"},
	/* The "2" variants take a port first: (int port, data, int count). */
	{0X5A36B1C2, NULL,                                "sceCtrlPeekBufferPositive2",       '?', ""  },
	{0X239A6BA7, NULL,                                "sceCtrlPeekBufferNegative2",       '?', ""  },
	{0X1098030B, NULL,                                "sceCtrlReadBufferPositive2",       '?', ""  },
	{0X7C3675AB, NULL,                                "sceCtrlReadBufferNegative2",       '?', ""  },
	/* sceCtrl_driver's NID for sceCtrlPeekBufferPositive in 3.71. Imported by NJEMU's SystemButtons.prx */
	/* kernel plugin, which picks it when sceKernelDevkitVersion() is 3.71 or newer (#8925). */
	{0XC4AAD55F, &Wrap_sceCtrlPeekBufferPositive,     "sceCtrlPeekBufferPositive",        'i', "xx"},
};

void Register_sceCtrl(void)
{
	RegisterHLEModule("sceCtrl", ARRAY_SIZE(sceCtrl), sceCtrl);
}

void Register_sceCtrl_driver(void)
{
	RegisterHLEModule("sceCtrl_driver", ARRAY_SIZE(sceCtrl), sceCtrl);
}
