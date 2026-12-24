/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.	See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "Core/CompatFlags.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/scePower.h"

typedef struct
{
	SceUID threadID;
	u32 addrPtr;
	u32 sizePtr;
} VolatileWaitingThread;

#define PSP_POWER_ERROR_TAKEN_SLOT   0x80000020
#define PSP_POWER_ERROR_SLOTS_FULL   0x80000022
#define PSP_POWER_ERROR_EMPTY_SLOT   0x80000025
#define PSP_POWER_ERROR_INVALID_CB   0x80000100
#define PSP_POWER_ERROR_INVALID_SLOT 0x80000102

#define PSP_POWER_CB_AC_POWER        0x00001000
#define PSP_POWER_CB_BATTERY_EXIST   0x00000080
#define PSP_POWER_CB_BATTERY_FULL    0x00000064

#define POWER_CB_AUTO                -1

enum {
	/* These are the callback slots for user mode applications. */
	NUM_CB_SLOTS         = 16,
	/* These are the callback slots for kernel mode applications. */
	NUM_CB_SLOTS_PRIVATE = 32
};

/* Volatile RAM is always here, and always available in the emu.
 * TODO: Should really reserve this properly! */
#define VOLATILE_MEM_ADDRESS 0x08400000
#define VOLATILE_MEM_SIZE    0x00400000

static bool volatileMemLocked;
static int powerCbSlots[NUM_CB_SLOTS];

/* In the order they came. */
static VolatileWaitingThread *waiting;
static int waiting_count;
static int waiting_capacity;

/* Should this belong here, or in CoreTiming? What the game asked for, and what it is with a CPU
 * speed locked in the settings. */
static int RealpllFreq = 222000000;
static int RealbusFreq = 111000000;
static int pllFreq     = 222000000;
static int busFreq     = 111000000;

int PowerScaleFromDefaultClock(int us)
{
	return (int)((s64)us * 222000000 / (pllFreq > 0 ? pllFreq : 222000000));
}

/* 0 for default. */
static int locked_mhz(void)
{
	return psp_compat_flags()->RequireDefaultCPUClock ? 0 : config_locked_cpu_speed();
}

/* The CPU mhz can only be a multiple of the PLL divided by 511. */
static int cpu_mhz_to_hz(int desired, int pllHz)
{
	const double maxfreq = desired * 1000000.0;
	const double step    = (double)pllHz / 511.0;
	double freq          = 0;

	/* These values seem to be locked. */
	if (pllHz >= 333000000 && desired == 333)
		return 333000000;
	if (pllHz >= 222000000 && desired == 222)
		return 222000000;

	while (freq + step < maxfreq)
		freq += step;

	/* We match the PSP's HLE funcs better when we have the same float error, it seems. */
	return (int)((float)(freq / 1000000.0f) * 1000000);
}

/* These seem to be the only steps it has. */
static int pll_mhz_to_hz(int mhz)
{
	if (mhz <= 190)
		return 190285721;
	if (mhz <= 222)
		return 222000000;
	if (mhz <= 266)
		return 266399994;
	if (mhz <= 333)
		return 333000000;
	return mhz * 1000000;
}

static int bus_mhz_to_hz(int mhz)
{
	if (mhz <= 95)
		return 95142860;
	if (mhz <= 111)
		return 111000000;
	if (mhz <= 133)
		return 133199997;
	if (mhz <= 166)
		return 166500000;
	return mhz * 1000000;
}

static void set_locked_clock(int mhz)
{
	pllFreq = pll_mhz_to_hz(mhz);
	busFreq = bus_mhz_to_hz(pllFreq / 2000000);
	coretiming_set_clock(cpu_mhz_to_hz(mhz, pllFreq));
}

void __PowerInit(void)
{
	memset(powerCbSlots, 0, sizeof(powerCbSlots));
	volatileMemLocked = false;
	waiting_count     = 0;

	RealpllFreq = pll_mhz_to_hz(222);
	RealbusFreq = bus_mhz_to_hz(111);
	if (locked_mhz() > 0)
		set_locked_clock(locked_mhz());
	else
	{
		pllFreq = RealpllFreq;
		busFreq = RealbusFreq;
	}
}

static bool reserve_waiting(int count)
{
	VolatileWaitingThread *grown;

	if (count <= waiting_capacity)
		return true;
	grown = (VolatileWaitingThread *)realloc(waiting, count * 2 * sizeof(*waiting));
	if (!grown)
		return false;
	waiting          = grown;
	waiting_capacity = count * 2;
	return true;
}

void __PowerDoState(PointerWrap *p)
{
	const int ver = state_section(p, "scePower", 1, 2);
	int count;

	if (!ver)
		return;

	if (ver >= 2)
	{
		STATE_DO(p, RealpllFreq);
		STATE_DO(p, RealbusFreq);

		if (RealpllFreq < 1000000)
			RealpllFreq = pll_mhz_to_hz(RealpllFreq);
		if (RealbusFreq < 1000000)
			RealbusFreq = bus_mhz_to_hz(RealbusFreq);
	}
	else
	{
		RealpllFreq = pll_mhz_to_hz(222);
		RealbusFreq = bus_mhz_to_hz(111);
	}
	if (state_loading(p))
	{
		if (locked_mhz() > 0)
			set_locked_clock(locked_mhz());
		else
		{
			pllFreq = RealpllFreq;
			busFreq = RealbusFreq;
		}
	}
	STATE_DO(p, powerCbSlots);
	STATE_DO(p, volatileMemLocked);
	count = state_count(p, waiting_count, sizeof(*waiting));
	if (!reserve_waiting(count))
	{
		count = 0;
		state_fail(p);
	}
	waiting_count = count;
	if (count > 0)
		state_do(p, waiting, count * sizeof(*waiting));
	state_section_end(p, "scePower");
}

void __PowerShutdown(void)
{
	free(waiting);
	waiting          = NULL;
	waiting_count    = 0;
	waiting_capacity = 0;
}

static int scePowerGetBatteryLifePercent(void)
{
	return hleLogDebug(LOG_HLE, 100);
}

static int scePowerGetBatteryLifeTime(void)
{
	/* 0 means we're on AC power. */
	return hleLogDebug(LOG_HLE, 0);
}

static int scePowerGetBatteryTemp(void)
{
	/* 0 means celsius temperature of the battery */
	return hleLogDebug(LOG_HLE, 0);
}

static int scePowerIsPowerOnline(void)
{
	return hleLogDebug(LOG_HLE, 1);
}

static int scePowerIsBatteryExist(void)
{
	return hleLogDebug(LOG_HLE, 1);
}

static int scePowerIsBatteryCharging(void)
{
	return hleLogDebug(LOG_HLE, 0);
}

static int scePowerGetBatteryChargingStatus(void)
{
	return hleLogDebug(LOG_HLE, 0);
}

static int scePowerIsLowBattery(void)
{
	return hleLogDebug(LOG_HLE, 0);
}

static int scePowerIsSuspendRequired(void)
{
	return hleLogDebug(LOG_HLE, 0);
}

static int scePowerCancelRequest(u32 something)
{
	(void)something;
	return hleLogError(LOG_sceMisc, 0, "UNIMPL");
}

/* Don't think we need to do anything in these two. */
static int scePowerRequestSuspend(void)
{
	return hleLogWarning(LOG_sceMisc, 0, "UNIMPL");
}

static int scePowerRequestStandby(void)
{
	return hleLogWarning(LOG_sceMisc, 0, "UNIMPL");
}

static int scePowerRegisterCallback(int slot, int cbId)
{
	int retval = 0;

	if (slot < -1 || slot >= NUM_CB_SLOTS_PRIVATE)
		return hleLogError(LOG_HLE, PSP_POWER_ERROR_INVALID_SLOT);
	if (slot >= NUM_CB_SLOTS)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_PRIV_REQUIRED);
	/* TODO: If cbId is invalid return PSP_POWER_ERROR_INVALID_CB. */
	if (cbId == 0)
		return hleLogError(LOG_HLE, PSP_POWER_ERROR_INVALID_CB);

	if (slot == POWER_CB_AUTO)
	{
		for (slot = 0; slot < NUM_CB_SLOTS && powerCbSlots[slot] != 0; slot++)
			;
		if (slot == NUM_CB_SLOTS)
			return hleLogError(LOG_HLE, PSP_POWER_ERROR_SLOTS_FULL);
		retval = slot;
	}
	else if (powerCbSlots[slot] != 0)
		return hleLogError(LOG_HLE, PSP_POWER_ERROR_TAKEN_SLOT);

	powerCbSlots[slot] = cbId;
	__KernelNotifyCallback(cbId, PSP_POWER_CB_AC_POWER | PSP_POWER_CB_BATTERY_EXIST | PSP_POWER_CB_BATTERY_FULL);
	return hleLogDebug(LOG_HLE, retval);
}

static int scePowerUnregisterCallback(int slotId)
{
	int cbId;

	if (slotId < 0 || slotId >= NUM_CB_SLOTS_PRIVATE)
		return hleLogError(LOG_HLE, PSP_POWER_ERROR_INVALID_SLOT);
	if (slotId >= NUM_CB_SLOTS)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_PRIV_REQUIRED);

	cbId = powerCbSlots[slotId];
	if (cbId == 0)
		return hleLogError(LOG_HLE, PSP_POWER_ERROR_EMPTY_SLOT);
	powerCbSlots[slotId] = 0;
	return hleLogDebug(LOG_HLE, 0, "(cbid = %i)", cbId);
}

static int sceKernelPowerLock(int lockType)
{
	if (lockType != 0)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_MODE);
	return hleLogDebug(LOG_HLE, 0);
}

static int sceKernelPowerUnlock(int lockType)
{
	if (lockType != 0)
		return hleLogError(LOG_HLE, SCE_KERNEL_ERROR_INVALID_MODE);
	return hleLogDebug(LOG_HLE, 0);
}

static int sceKernelPowerTick(int flag)
{
	(void)flag;
	return hleLogDebug(LOG_HLE, 0, "UNIMPL");
}

/* not a syscall */
int KernelVolatileMemLock(int type, u32 paddr, u32 psize)
{
	if (type != 0)
		return SCE_KERNEL_ERROR_INVALID_MODE;
	if (volatileMemLocked)
		return SCE_KERNEL_ERROR_POWER_VMEM_IN_USE;

	if (IsValidAddress(paddr))
		WriteUnchecked_U32(VOLATILE_MEM_ADDRESS, paddr);
	if (IsValidAddress(psize))
		WriteUnchecked_U32(VOLATILE_MEM_SIZE, psize);
	volatileMemLocked = true;
	return 0;
}

static int sceKernelVolatileMemTryLock(int type, u32 paddr, u32 psize)
{
	const u32 error = KernelVolatileMemLock(type, paddr, psize);

	/* This is OK, let's not ERROR_LOG. */
	if (error == SCE_KERNEL_ERROR_POWER_VMEM_IN_USE)
		return hleLogDebug(LOG_HLE, error, "already locked!");
	/* Under 100us on hardware (tests/threads/scheduling/syscallkinds). This used to eat 500000
	 * cycles as a hack for Crash Tag Team Racing, which no longer needs it. */
	if (error == 0)
		hleEatCycles(1200);
	return hleLogDebugOrError(LOG_HLE, error);
}

int KernelVolatileMemUnlock(int type)
{
	bool woke = false;

	if (type != 0)
		return SCE_KERNEL_ERROR_INVALID_MODE;
	/* I guess it must use a sema. */
	if (!volatileMemLocked)
		return SCE_KERNEL_ERROR_SEMA_OVF;

	volatileMemLocked = false;

	/* Wake someone, always fifo. */
	while (waiting_count > 0 && !volatileMemLocked)
	{
		const VolatileWaitingThread info = waiting[0];
		u32 error;

		waiting_count--;
		memmove(waiting, waiting + 1, waiting_count * sizeof(*waiting));
		/* If they were force-released, just skip. */
		if (__KernelGetWaitID(info.threadID, WAITTYPE_VMEM, &error) == 1 && KernelVolatileMemLock(0, info.addrPtr, info.sizePtr) == 0)
		{
			__KernelResumeThreadFromWait(info.threadID, 0);
			woke = true;
		}
	}

	if (woke)
	{
		INFO_LOG(LOG_HLE, "KernelVolatileMemUnlock(%i) handed over to another thread", type);
		hleReSchedule("volatile mem unlocked");
	}
	return 0;
}

static int sceKernelVolatileMemUnlock(int type)
{
	return hleLogDebugOrError(LOG_HLE, KernelVolatileMemUnlock(type));
}

static int sceKernelVolatileMemLock(int type, u32 paddr, u32 psize)
{
	u32 error;

	/* If dispatch is disabled or in an interrupt, don't check, just return an error.
	 * But still write the addr and size (some games require this to work, and it's testably true.) */
	if (!__KernelIsDispatchEnabled() || __IsInInterrupt())
	{
		error = __KernelIsDispatchEnabled() ? SCE_KERNEL_ERROR_ILLEGAL_CONTEXT : SCE_KERNEL_ERROR_CAN_NOT_WAIT;
		/* Only through pointers that are there: intr/waits passes NULL and gets just the error. */
		if (IsValid4AlignedAddress(paddr))
			WriteUnchecked_U32(VOLATILE_MEM_ADDRESS, paddr);
		if (IsValid4AlignedAddress(psize))
			WriteUnchecked_U32(VOLATILE_MEM_SIZE, psize);
		return hleLogWarning(LOG_HLE, error);
	}

	error = KernelVolatileMemLock(type, paddr, psize);
	if (error == SCE_KERNEL_ERROR_POWER_VMEM_IN_USE)
	{
		if (!reserve_waiting(waiting_count + 1))
			return hleLogError(LOG_HLE, error);
		waiting[waiting_count].threadID = __KernelGetCurThread();
		waiting[waiting_count].addrPtr  = paddr;
		waiting[waiting_count].sizePtr  = psize;
		waiting_count++;
		__KernelWaitCurThread(WAITTYPE_VMEM, 1, 0, 0, false, "volatile mem waited");
		return hleLogWarning(LOG_HLE, error, "already locked, waiting");
	}
	/* Should only wait 1200 cycles though according to Unknown's testing, */
	if (error == 0)
		hleEatCycles(1200);
	return hleLogDebugOrError(LOG_HLE, error);
}

static u32 scePowerSetClockFrequency(u32 pllfreq, u32 cpufreq, u32 busfreq)
{
	/* 190 might (probably) be a typo for 19, but it's what the actual PSP validates against. */
	if (pllfreq < 19 || pllfreq < cpufreq || pllfreq > 333)
		return hleLogWarning(LOG_sceMisc, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid pll frequency");
	if (cpufreq == 0 || cpufreq > 333)
		return hleLogWarning(LOG_sceMisc, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid cpu frequency");
	if (busfreq == 0 || busfreq > 166)
		return hleLogWarning(LOG_sceMisc, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid bus frequency");
	/* Only reschedules when the stepped PLL frequency changes.
	 * It seems like the busfreq parameter has no effect (but can cause errors.) */
	if (RealpllFreq != pll_mhz_to_hz(pllfreq))
	{
		const int oldPll = RealpllFreq / 1000000;
		int newPll;
		int usec         = 150000;

		RealpllFreq = pll_mhz_to_hz(pllfreq);
		RealbusFreq = bus_mhz_to_hz(RealpllFreq / 2000000);
		if (locked_mhz() <= 0)
		{
			pllFreq = RealpllFreq;
			busFreq = RealbusFreq;
			coretiming_set_clock(cpu_mhz_to_hz(cpufreq, pllFreq));
		}

		/* The delay depends on the source and destination frequency, most are 150ms. */
		newPll = RealpllFreq / 1000000;
		if ((newPll == 190 && oldPll == 222) || (newPll == 222 && oldPll == 190))
			usec = 15700;
		else if ((newPll == 266 && oldPll == 333) || (newPll == 333 && oldPll == 266))
			usec = 16600;

		return hleDelayResult(hleNoLog(0), "scepower set clockFrequency", usec);
	}
	if (locked_mhz() > 0)
		return hleLogInfo(LOG_HLE, 0, "locked by user config at %i, %i", locked_mhz(), busFreq);
	if (coretiming_set_clock(cpu_mhz_to_hz(cpufreq, pllFreq)))
		return hleLogInfo(LOG_HLE, 0);
	return hleLogDebug(LOG_HLE, 0);
}

static u32 scePowerSetCpuClockFrequency(u32 cpufreq)
{
	if (cpufreq == 0 || cpufreq > 333)
		return hleLogWarning(LOG_sceMisc, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid frequency");
	/* The CPU can't run faster than the PLL it's divided from. */
	if ((u64)cpufreq * 1000000 > (u64)pllFreq)
		return hleLogWarning(LOG_sceMisc, SCE_KERNEL_ERROR_INVALID_VALUE, "above the pll frequency");
	if (locked_mhz() > 0)
		return hleLogDebug(LOG_sceMisc, 0, "locked by user config at %i", locked_mhz());
	coretiming_set_clock(cpu_mhz_to_hz(cpufreq, pllFreq));
	return hleLogDebug(LOG_sceMisc, 0);
}

static u32 scePowerSetBusClockFrequency(u32 busfreq)
{
	if (busfreq == 0 || busfreq > 111)
		return hleLogWarning(LOG_sceMisc, SCE_KERNEL_ERROR_INVALID_VALUE, "invalid frequency");
	if (locked_mhz() > 0)
		return hleLogDebug(LOG_sceMisc, 0, "locked by user config at %i", locked_mhz() / 2);

	/* The value passed is validated, but then doesn't seem to matter for the result.
	 * However, this sets a different hz than scePowerSetClockFrequency would have. */
	if (pllFreq <= 190)
		busFreq = 94956673;
	else if (pllFreq <= 222)
		busFreq = 111000000;
	else if (pllFreq <= 266)
		busFreq = 132939331;
	else if (pllFreq <= 333)
		busFreq = 165848343;
	else
		busFreq = pllFreq / 2;
	return hleLogDebug(LOG_sceMisc, 0);
}

static u32 scePowerGetCpuClockFrequencyInt(void)
{
	return hleLogDebug(LOG_sceMisc, CPU_HZ / 1000000);
}

static u32 scePowerGetPllClockFrequencyInt(void)
{
	return hleLogDebug(LOG_sceMisc, pllFreq / 1000000);
}

static u32 scePowerGetBusClockFrequencyInt(void)
{
	return hleLogDebug(LOG_sceMisc, busFreq / 1000000);
}

static float scePowerGetCpuClockFrequencyFloat(void)
{
	/* The CPU runs at a multiple of pll/511, and the firmware works the value out in single
	 * precision, as pll * n / 511, rather than from whole Hz - which is off in the last digit
	 * (power/freq). */
	const double step  = (double)pllFreq / 511.0;
	const float steps  = (float)floor(CPU_HZ / step + 0.5);
	const float pllMhz = (float)(pllFreq / 1000000.0);
	const float freq   = (pllMhz * steps) / 511.0f;

	DEBUG_LOG(LOG_sceMisc, "%f=scePowerGetCpuClockFrequencyFloat()", freq);
	return freq;
}

static float scePowerGetPllClockFrequencyFloat(void)
{
	const float freq = (float)pllFreq / 1000000.0f;

	INFO_LOG(LOG_sceMisc, "%f=scePowerGetPllClockFrequencyFloat()", freq);
	return freq;
}

static float scePowerGetBusClockFrequencyFloat(void)
{
	const float freq = (float)busFreq / 1000000.0f;

	INFO_LOG(LOG_sceMisc, "%f=scePowerGetBusClockFrequencyFloat()", freq);
	return freq;
}

static int scePowerTick(void)
{
	/* Don't think we need to do anything. */
	return hleLogDebug(LOG_sceMisc, 0);
}

static u32 scePowerCheckWlanCoexistenceClock(void)
{
	/* PSP-1000 vs PSP-2000/3000 */
	return hleLogDebug(LOG_sceMisc, config_psp_model());
}

/* Real name unknown (jpcsp's scePower.java doesn't have one either - it's named after its
 * own NID, scePower_driver_5F5006D2, and just returns 0 unconditionally). Kernel-only alias
 * module some firmware-660+ code (e.g. the VSH's sceVshBridge_Driver) imports from. */
static int scePower_driver_5F5006D2(void)
{
	return hleLogDebug(LOG_HLE, 0, "UNTESTED");
}

/* Configures which events would wake the console from suspend. We never suspend, so there's
 * nothing to arm - but the VSH calls it during startup and wants a success back. */
static int scePowerSetWakeupCondition(u32 condition)
{
	(void)condition;
	return hleLogWarning(LOG_sceMisc, 0, "UNIMPL");
}

HLE_WRAP2(HLE_RET, scePowerRegisterCallback, N, N)
HLE_WRAP0(HLE_RET, scePowerTick)
HLE_WRAP0(HLE_RET, scePowerIsPowerOnline)
HLE_WRAP0(HLE_RET, scePowerIsBatteryExist)
HLE_WRAP0(HLE_RET, scePowerIsBatteryCharging)
HLE_WRAP0(HLE_RET, scePowerGetBatteryChargingStatus)
HLE_WRAP0(HLE_RET, scePowerIsLowBattery)
HLE_WRAP0(HLE_RET, scePowerIsSuspendRequired)
HLE_WRAP0(HLE_RET, scePowerGetBatteryLifePercent)
HLE_WRAP0(HLE_RET, scePowerGetBatteryLifeTime)
HLE_WRAP0(HLE_RET, scePowerGetBatteryTemp)
HLE_WRAP1(HLE_RET, scePowerCancelRequest, N)
HLE_WRAP0(HLE_RET, scePowerRequestStandby)
HLE_WRAP0(HLE_RET, scePowerRequestSuspend)
HLE_WRAP1(HLE_RET, scePowerUnregisterCallback, N)
HLE_WRAP1(HLE_RET, scePowerSetCpuClockFrequency, N)
HLE_WRAP1(HLE_RET, scePowerSetBusClockFrequency, N)
HLE_WRAP0(HLE_RET, scePowerGetCpuClockFrequencyInt)
HLE_WRAP0(HLE_RET, scePowerGetBusClockFrequencyInt)
HLE_WRAP0(HLE_RETF, scePowerGetCpuClockFrequencyFloat)
HLE_WRAP0(HLE_RETF, scePowerGetBusClockFrequencyFloat)
HLE_WRAP3(HLE_RET, scePowerSetClockFrequency, N, N, N)
HLE_WRAP0(HLE_RET, scePowerGetPllClockFrequencyInt)
HLE_WRAP0(HLE_RETF, scePowerGetPllClockFrequencyFloat)
HLE_WRAP0(HLE_RET, scePowerCheckWlanCoexistenceClock)
HLE_WRAP3(HLE_RET, sceKernelVolatileMemLock, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelVolatileMemTryLock, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelVolatileMemUnlock, N)
HLE_WRAP1(HLE_RET, sceKernelPowerLock, N)
HLE_WRAP1(HLE_RET, sceKernelPowerUnlock, N)
HLE_WRAP1(HLE_RET, sceKernelPowerTick, N)
HLE_WRAP0(HLE_RET, scePower_driver_5F5006D2)
HLE_WRAP1(HLE_RET, scePowerSetWakeupCondition, N)

static const HLEFunction scePower[] = {
	{0X04B7766E, &Wrap_scePowerRegisterCallback,          "scePowerRegisterCallback",          'i', "ii" },
	{0X2B51FE2F, NULL,                                    "scePower_2B51FE2F",                 '?', ""   },
	{0X442BFBAC, NULL,                                    "scePowerGetBacklightMaximum",       '?', ""   },
	{0XEFD3C963, &Wrap_scePowerTick,                      "scePowerTick",                      'i', ""   },
	{0XEDC13FE5, NULL,                                    "scePowerGetIdleTimer",              '?', ""   },
	{0X7F30B3B1, NULL,                                    "scePowerIdleTimerEnable",           '?', ""   },
	{0X972CE941, NULL,                                    "scePowerIdleTimerDisable",          '?', ""   },
	{0X27F3292C, NULL,                                    "scePowerBatteryUpdateInfo",         '?', ""   },
	{0XE8E4E204, NULL,                                    "scePowerGetForceSuspendCapacity",   '?', ""   },
	{0XB999184C, NULL,                                    "scePowerGetLowBatteryCapacity",     '?', ""   },
	{0X87440F5E, &Wrap_scePowerIsPowerOnline,             "scePowerIsPowerOnline",             'i', ""   },
	{0X0AFD0D8B, &Wrap_scePowerIsBatteryExist,            "scePowerIsBatteryExist",            'i', ""   },
	{0X1E490401, &Wrap_scePowerIsBatteryCharging,         "scePowerIsBatteryCharging",         'i', ""   },
	{0XB4432BC8, &Wrap_scePowerGetBatteryChargingStatus,  "scePowerGetBatteryChargingStatus",  'i', ""   },
	{0XD3075926, &Wrap_scePowerIsLowBattery,              "scePowerIsLowBattery",              'i', ""   },
	{0X78A1A796, &Wrap_scePowerIsSuspendRequired,         "scePowerIsSuspendRequired",         '?', ""   },
	{0X94F5A53F, NULL,                                    "scePowerGetBatteryRemainCapacity",  '?', ""   },
	{0XFD18A0FF, NULL,                                    "scePowerGetBatteryFullCapacity",    '?', ""   },
	{0X2085D15D, &Wrap_scePowerGetBatteryLifePercent,     "scePowerGetBatteryLifePercent",     'i', ""   },
	{0X8EFB3FA2, &Wrap_scePowerGetBatteryLifeTime,        "scePowerGetBatteryLifeTime",        'i', ""   },
	{0X28E12023, &Wrap_scePowerGetBatteryTemp,            "scePowerGetBatteryTemp",            'i', ""   },
	{0X862AE1A6, NULL,                                    "scePowerGetBatteryElec",            '?', ""   },
	{0X483CE86B, NULL,                                    "scePowerGetBatteryVolt",            '?', ""   },
	{0XCB49F5CE, NULL,                                    "scePowerGetBatteryChargeCycle",     '?', ""   },
	{0X23436A4A, NULL,                                    "scePowerGetInnerTemp",              '?', ""   },
	{0X0CD21B1F, NULL,                                    "scePowerSetPowerSwMode",            '?', ""   },
	{0X165CE085, NULL,                                    "scePowerGetPowerSwMode",            '?', ""   },
	{0XD6D016EF, NULL,                                    "scePowerLock",                      '?', ""   },
	{0XCA3D34C1, NULL,                                    "scePowerUnlock",                    '?', ""   },
	{0XDB62C9CF, &Wrap_scePowerCancelRequest,             "scePowerCancelRequest",             'i', ""   },
	{0X7FA406DD, NULL,                                    "scePowerIsRequest",                 '?', ""   },
	{0X2B7C7CF4, &Wrap_scePowerRequestStandby,            "scePowerRequestStandby",            'I', ""   },
	{0XAC32C9CC, &Wrap_scePowerRequestSuspend,            "scePowerRequestSuspend",            'I', ""   },
	{0X2875994B, NULL,                                    "scePower_2875994B",                 '?', ""   },
	{0X0074EF9B, NULL,                                    "scePowerGetResumeCount",            '?', ""   },
	{0XDFA8BAF8, &Wrap_scePowerUnregisterCallback,        "scePowerUnregisterCallback",        'i', "i"  },
	{0XDB9D28DD, &Wrap_scePowerUnregisterCallback,        "scePowerUnregitserCallback",        'i', "i"  },
	{0X843FBF43, &Wrap_scePowerSetCpuClockFrequency,      "scePowerSetCpuClockFrequency",      'x', "x"  },
	{0XB8D7B3FB, &Wrap_scePowerSetBusClockFrequency,      "scePowerSetBusClockFrequency",      'x', "x"  },
	{0XFEE03A2F, &Wrap_scePowerGetCpuClockFrequencyInt,   "scePowerGetCpuClockFrequency",      'x', ""   },
	{0X478FE6F5, &Wrap_scePowerGetBusClockFrequencyInt,   "scePowerGetBusClockFrequency",      'x', ""   },
	{0XFDB5BFE9, &Wrap_scePowerGetCpuClockFrequencyInt,   "scePowerGetCpuClockFrequencyInt",   'x', ""   },
	{0XBD681969, &Wrap_scePowerGetBusClockFrequencyInt,   "scePowerGetBusClockFrequencyInt",   'x', ""   },
	{0XB1A52C83, &Wrap_scePowerGetCpuClockFrequencyFloat, "scePowerGetCpuClockFrequencyFloat", 'f', ""   },
	{0X9BADB3EB, &Wrap_scePowerGetBusClockFrequencyFloat, "scePowerGetBusClockFrequencyFloat", 'f', ""   },
	{0X737486F2, &Wrap_scePowerSetClockFrequency,         "scePowerSetClockFrequency",         'x', "xxx"},
	{0X34F9C463, &Wrap_scePowerGetPllClockFrequencyInt,   "scePowerGetPllClockFrequencyInt",   'x', ""   },
	{0XEA382A27, &Wrap_scePowerGetPllClockFrequencyFloat, "scePowerGetPllClockFrequencyFloat", 'f', ""   },
	{0XEBD177D6, &Wrap_scePowerSetClockFrequency,         "scePowerSetClockFrequency350",      'x', "xxx"}, /* This is also the same as SetClockFrequency */
	{0X469989AD, &Wrap_scePowerSetClockFrequency,         "scePowerSetClockFrequency630",      'x', "xxx"}, /* This is also the same as SetClockFrequency */
	{0X545A7F3C, NULL,                                    "scePower_545A7F3C",                 '?', ""   }, /* TODO: Supposedly the same as SetClockFrequency also? */
	{0XA4E93389, NULL,                                    "scePower_A4E93389",                 '?', ""   }, /* TODO: Supposedly the same as SetClockFrequency also? */
	{0XA85880D0, &Wrap_scePowerCheckWlanCoexistenceClock, "scePowerCheckWlanCoexistenceClock", 'x', ""   },
	{0X3951AF53, NULL,                                    "scePowerWaitRequestCompletion",     '?', ""   },
	{0X0442D852, NULL,                                    "scePowerRequestColdReset",          '?', ""   },
	{0XBAFA3DF0, NULL,                                    "scePowerGetCallbackMode",           '?', ""   },
	{0XA9D22232, NULL,                                    "scePowerSetCallbackMode",           '?', ""   },

	/* These seem to be aliases. */
	{0X23C31FFE, &Wrap_sceKernelVolatileMemLock,          "scePowerVolatileMemLock",           'i', "ixx"},
	{0XFA97A599, &Wrap_sceKernelVolatileMemTryLock,       "scePowerVolatileMemTryLock",        'i', "ixx"},
	{0XB3EDD801, &Wrap_sceKernelVolatileMemUnlock,        "scePowerVolatileMemUnlock",         'i', "i"  },
};

static const HLEFunction sceSuspendForUser[] = {
	{0XEADB1BD7, &Wrap_sceKernelPowerLock,          "sceKernelPowerLock",          'i', "i"  }, /* (int param) set param to 0 */
	{0X3AEE7261, &Wrap_sceKernelPowerUnlock,        "sceKernelPowerUnlock",        'i', "i"  }, /* (int param) set param to 0 */
	{0X090CCB3F, &Wrap_sceKernelPowerTick,          "sceKernelPowerTick",          'i', "i"  },

	/* There's an extra 4MB that can be allocated, which seems to be "volatile". These functions */
	/* let you grab it. */
	{0XA14F40B2, &Wrap_sceKernelVolatileMemTryLock, "sceKernelVolatileMemTryLock", 'i', "ixx"},
	{0XA569E425, &Wrap_sceKernelVolatileMemUnlock,  "sceKernelVolatileMemUnlock",  'i', "i"  },
	{0X3E0271D3, &Wrap_sceKernelVolatileMemLock,    "sceKernelVolatileMemLock",    'i', "ixx"},
};

static const HLEFunction scePower_driver[] = {
	{0X5F5006D2, &Wrap_scePower_driver_5F5006D2,   "scePower_driver_5F5006D2",   'i', "" },
	{0XBA566CD0, &Wrap_scePowerSetWakeupCondition, "scePowerSetWakeupCondition", 'i', "x"},
};

void Register_scePower(void)
{
	RegisterHLEModule("scePower", ARRAY_SIZE(scePower), scePower);
}

void Register_scePower_driver(void)
{
	RegisterHLEModule("scePower_driver", ARRAY_SIZE(scePower_driver), scePower_driver);
}

void Register_sceSuspendForUser(void)
{
	RegisterHLEModule("sceSuspendForUser", ARRAY_SIZE(sceSuspendForUser), sceSuspendForUser);
}
