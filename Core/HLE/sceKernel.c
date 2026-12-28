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

/* The kernel as a whole: it starts and stops all modules, and has their states. */

#include <string.h>

#include <boolean.h>

#include "Common/LogOnce.h"
#include "Common/System/OSD.h"
#include "Core/ConfigC.h"
#include "Core/CoreC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelObject.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/__sceAudio.h"
#include "Core/HLE/sceAac.h"
#include "Core/HLE/sceAtrac.h"
#include "Core/HLE/sceAudio.h"
#include "Core/HLE/sceAudiocodec.h"
#include "Core/HLE/sceCcc.h"
#include "Core/HLE/sceCtrl.h"
#include "Core/HLE/sceDmac.h"
#include "Core/HLE/sceFont.h"
#include "Core/HLE/sceHeap.h"
#include "Core/HLE/sceHttp.h"
#include "Core/HLE/sceImpose.h"
#include "Core/HLE/sceIo.h"
#include "Core/HLE/sceJpeg.h"
#include "Core/HLE/sceKernel.h"
#include "Core/HLE/sceKernelAlarm.h"
#include "Core/HLE/sceKernelEventFlag.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMbx.h"
#include "Core/HLE/sceKernelMemory.h"
#include "Core/HLE/sceKernelModule.h"
#include "Core/HLE/sceKernelMsgPipe.h"
#include "Core/HLE/sceKernelMutex.h"
#include "Core/HLE/sceKernelSemaphore.h"
#include "Core/HLE/sceKernelThread.h"
#include "Core/HLE/sceKernelTime.h"
#include "Core/HLE/sceKernelVTimer.h"
#include "Core/HLE/sceMd5.h"
#include "Core/HLE/sceMp3.h"
#include "Core/HLE/sceMpeg.h"
#include "Core/HLE/sceMpegbase.h"
#include "Core/HLE/sceNet.h"
#include "Core/HLE/sceNetAdhoc.h"
#include "Core/HLE/sceNetAdhocMatching.h"
#include "Core/HLE/sceNp.h"
#include "Core/HLE/sceOpenPSID.h"
#include "Core/HLE/scePower.h"
#include "Core/HLE/scePsmf.h"
#include "Core/HLE/scePspNpDrm_user.h"
#include "Core/HLE/sceReg.h"
#include "Core/HLE/sceRtc.h"
#include "Core/HLE/sceSas.h"
#include "Core/HLE/sceSsl.h"
#include "Core/HLE/sceUmd.h"
#include "Core/HLE/sceUsb.h"
#include "Core/HLE/sceUsbCam.h"
#include "Core/HLE/sceUsbGps.h"
#include "Core/HLE/sceUsbMic.h"
#include "Core/HLE/sceUtility.h"
#include "Core/HLE/sceVaudio.h"
#include "Core/HLE/sceVideocodec.h"
#include "Core/Util/PPGeDraw.h"
#include "Core/SaveState.h"
#include "GPU/GPUC.h"

static bool is_running;
u32 registeredExitCbId;

void __KernelInit(void)
{
	if (is_running)
	{
		ERROR_LOG(LOG_sceKernel, "Can't init kernel when kernel is running");
		return;
	}
	INFO_LOG(LOG_sceKernel, "Initializing kernel...");

	__KernelTimeInit();
	__InterruptsInit();
	__KernelMemoryInit();
	__KernelThreadingInit();
	__KernelAlarmInit();
	__KernelVTimerInit();
	__KernelEventFlagInit();
	__KernelMbxInit();
	__KernelMutexInit();
	__KernelSemaInit();
	__KernelMsgPipeInit();
	__IoInit();
	__JpegInit();
	__AudioInit();
	__Mp3Init();
	__SasInit();
	__AtracInit();
	__CccInit();
	__DisplayInit();
	__GeInit();
	__PowerInit();
	__UtilityInit();
	__UmdInit();
	__MpegBaseInit();
	__MpegInit();
	__PsmfInit();
	__CtrlInit();
	__RtcInit();
	__SslInit();
	__ImposeInit();
	__UsbInit();
	__FontInit();
	__NetInit();
	__NetAdhocInit();
	__NetAdhocMatchingInit();
	__VaudioInit();
	__CheatInit();
	__HeapInit();
	__DmacInit();
	__AudioCodecInit();
	__VideocodecInit();
	__UsbGpsInit();
	__UsbCamInit();
	__UsbMicInit();
	__OpenPSIDInit();
	__NpInit();
	__RegInit();
	__NpDrmInit();

	save_state_init();
	log_n_times_reset();

	/* "Internal" PSP libraries */
	__PPGeInit();

	is_running = true;
	INFO_LOG(LOG_sceKernel, "Kernel initialized.");
}

void __KernelShutdown(void)
{
	if (!is_running)
	{
		INFO_LOG(LOG_sceKernel, "Can't shut down kernel - not running");
		return;
	}
	INFO_LOG(LOG_sceKernel, "Shutting down kernel - %i kernel objects alive", kernel_object_count());
	SetHLECurrentThreadName(NULL);
	kernel_object_clear();

	__RegShutdown();
	__HttpShutdown();
	__OpenPSIDShutdown();
	__UsbMicShutdown();
	__UsbGpsShutdown();

	__AudioCodecShutdown();
	__VideocodecShutdown();
	__AACShutdown();
	__NetAdhocShutdown();
	__NetAdhocMatchingShutdown();
	__NetShutdown();
	__FontShutdown();

	__Mp3Shutdown();
	__MpegShutdown();
	__PsmfShutdown();
	__PPGeShutdown();

	__CtrlShutdown();
	__PowerShutdown();
	__UtilityShutdown();
	__GeShutdown();
	__SasShutdown();
	__DisplayShutdown();
	__AtracShutdown();
	__AudioShutdown();
	__IoShutdown();
	__HeapShutdown();
	__KernelMutexShutdown();
	__UmdShutdown();
	__KernelVTimerShutdown();
	__KernelAlarmShutdown();
	__KernelThreadingShutdown();
	__KernelMemoryShutdown();
	__InterruptsShutdown();
	__CheatShutdown();
	__KernelModuleShutdown();

	coretiming_reset();

	is_running = false;
}

static bool do_kernel(PointerWrap *p)
{
	int ver = state_section(p, "Kernel", 1, 2);

	if (!ver)
		return false;

	STATE_DO(p, is_running);
	if (state_loading(p))
		SetHLECurrentThreadName(NULL);
	kernel_object_do_state(p);

	if (ver >= 2)
		STATE_DO(p, registeredExitCbId);

	state_section_end(p, "Kernel");
	return true;
}

static bool do_kernel_modules(PointerWrap *p)
{
	if (!state_section(p, "Kernel Modules", 1, 1))
		return false;

	__InterruptsDoState(p);
	/* Memory needs to be after kernel objects, which may free kernel memory. */
	__KernelMemoryDoState(p);
	__KernelThreadingDoState(p);
	__KernelAlarmDoState(p);
	__KernelVTimerDoState(p);
	__KernelEventFlagDoState(p);
	__KernelMbxDoState(p);
	__KernelModuleDoState(p);
	__KernelMsgPipeDoState(p);
	__KernelMutexDoState(p);
	__KernelSemaDoState(p);
	__KernelTimeDoState(p);

	state_section_end(p, "Kernel Modules");
	return true;
}

static bool do_hle_modules(PointerWrap *p)
{
	if (!state_section(p, "HLE Modules", 1, 1))
		return false;

	__AtracDoState(p);
	__AudioDoState(p);
	__CccDoState(p);
	__CtrlDoState(p);
	__DisplayDoState(p);
	__FontDoState(p);
	__GeDoState(p);
	__ImposeDoState(p);
	__IoDoState(p);
	__JpegDoState(p);
	__Mp3DoState(p);
	__MpegDoState(p);
	__MpegBaseDoState(p);
	__VideocodecDoState(p);
	__NetDoState(p);
	__NetAdhocDoState(p);
	__PowerDoState(p);
	__PsmfDoState(p);
	__PsmfPlayerDoState(p);
	__RtcDoState(p);
	__SasDoState(p);
	__SslDoState(p);
	__UmdDoState(p);
	__UtilityDoState(p);
	__UsbDoState(p);
	__VaudioDoState(p);
	__HeapDoState(p);

	__PPGeDoState(p);
	__CheatDoState(p);
	__sceAudiocodecDoState(p);
	__VideoPmpDoState(p);
	__AACDoState(p);
	__UsbGpsDoState(p);
	__UsbMicDoState(p);
	__RegDoState(p);
	/* These two were written long ago but never called, so older states lack them. */
	__DmacDoState(p);
	__UsbCamDoState(p);
	__NpDrmDoState(p);

	/* IMPORTANT! Add new sections last! */

	state_section_end(p, "HLE Modules");
	return true;
}

void __KernelDoState(PointerWrap *p)
{
	/* Each only if the one before was there. */
	if (!do_kernel(p) || !do_kernel_modules(p) || !do_hle_modules(p) || !state_section(p, "Kernel Cleanup", 1, 1))
		return;

	__InterruptsDoStateLate(p);
	__KernelThreadingDoStateLate(p);
	/* Of telemetry, which is gone */
	if (state_section(p, "Reporting", 0, 1))
	{
		bool unused = false;

		STATE_DO(p, unused);
		state_section_end(p, "Reporting");
	}
	state_section_end(p, "Kernel Cleanup");
}

bool __KernelIsRunning(void)
{
	return is_running;
}

static void exit_game(const char *call)
{
	INFO_LOG(LOG_sceKernel, "%s", call);
	__KernelSwitchOffThread("game exited");
	Core_Stop();
	osd_message(call, "");
}

void sceKernelExitGame(void)
{
	exit_game("sceKernelExitGame");
	hleNoLogVoid();
}

static void sceKernelExitGameWithStatus(void)
{
	exit_game("sceKernelExitGameWithStatus");
	hleNoLogVoid();
}

/* sceKernelExitVSHVSH and sceKernelExitVSHKernel (two NIDs each, across firmware versions) are
 * the VSH's own way of tearing itself down - when called from a regular game/homebrew context
 * (which can happen, since these live in a kernel-mode module games can still reach) they have
 * the same observable effect as sceKernelExitGame. The parameter is a SceKernelLoadExecVSHParam, see
 * JPCSP. */
static int sceKernelExitVSH(u32 paramPtr)
{
	exit_game("sceKernelExitVSH");
	return hleLogInfo(LOG_sceKernel, 0, "%08x", paramPtr);
}

/* The VSH's own version of sceKernelLoadExec, used for pushing a game to run over USB/WLAN
 * (e.g. from a PC) rather than loading it from a file already on the memory stick/UMD. */
static int sceKernelLoadExecBufferVSHUsbWlan(int bufferSize, u32 bufferAddr, u32 paramPtr)
{
	char error[256];

	if (bufferSize <= 0 || !IsValidRange(bufferAddr, bufferSize))
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_ILLEGAL_ADDR, "invalid buffer");

	if (!kernel_load_exec_from(GetPointerUnchecked(bufferAddr), bufferSize, paramPtr, error, sizeof(error)))
	{
		SET_CORE_STATE(CORE_RUNTIME_ERROR);
		return hleLogError(LOG_sceKernel, -1, "failed: %s", error);
	}
	gpu_reinitialize();
	return hleLogInfo(LOG_sceKernel, 0);
}

u32 sceKernelDevkitVersion(void)
{
	const int version  = config_firmware_version();
	const int major    = version / 100;
	const int minor    = (version / 10) % 10;
	const int revision = version % 10;

	return hleLogDebug(LOG_sceKernel, (major << 24) | (minor << 16) | (revision << 8) | 0x10, "%d.%d.%d", major, minor, revision);
}

/* The LEDs are on development hardware only: some games do interesting stuff with this, like a metronome in
 * Parappa. */
void sceKernelSetGPO(u32 ledBits)
{
	DEBUG_LOG(LOG_sceKernel, "sceKernelSetGPO: %08x", ledBits);
	hleNoLogVoid();
}

u32 sceKernelGetGPI(void)
{
	/* Always returns 0 on production systems.
	 * On developer systems, there are 8 switches that control the lower 8 bits of the return value. */
	return hleLogDebug(LOG_sceKernel, 0);
}

/* The caches. We don't have them, but what is written back is likely to be new for the GPU, and in the
 * instructions' for the jit. These don't log by default, they're spammy. */

int sceKernelDcacheInvalidateRange(u32 addr, int size)
{
	if (size < 0 || (int)(addr + (u32)size) < 0)
		return hleNoLog(SCE_KERNEL_ERROR_ILLEGAL_ADDR);

	if (size > 0)
	{
		if ((addr % 64) || (size % 64))
			return hleNoLog(SCE_KERNEL_ERROR_CACHE_ALIGNMENT);
		if (addr)
			gpu_memory_changed(addr, size);
	}
	hleEatCycles(190);
	return hleNoLog(0);
}

int sceKernelDcacheWritebackRange(u32 addr, int size)
{
	if (size < 0)
		return hleLogError(LOG_sceKernel, SCE_KERNEL_ERROR_INVALID_SIZE);

	if (size > 0 && addr)
		gpu_memory_changed(addr, size);
	hleEatCycles(165);
	return hleNoLog(0);
}

int sceKernelDcacheWritebackInvalidateRange(u32 addr, int size)
{
	return sceKernelDcacheWritebackRange(addr, size);
}

int sceKernelDcacheWritebackAll(void)
{
	/* Some games seem to use this a lot, it doesn't make sense
	 * to zap the whole texture cache. */
	gpu_all_memory_changed();
	hleEatCycles(3524);
	hleReSchedule("dcache writeback all");
	return hleNoLog(0);
}

int sceKernelDcacheWritebackInvalidateAll(void)
{
	gpu_all_memory_changed();
	hleEatCycles(1165);
	hleReSchedule("dcache invalidate all");
	return hleNoLog(0);
}

int sceKernelIcacheInvalidateRange(u32 addr, int size)
{
	if (size)
	{
		mips_invalidate_icache(addr, size);
		Core_ReenterDispatcher();
	}
	return hleLogDebug(LOG_CPU, 0);
}

u32 sceKernelIcacheInvalidateAll(void)
{
	/* Note that this doesn't actually fully invalidate all with such a large range. */
	mips_invalidate_icache(0, 0x3FFFFFFF);
	Core_ReenterDispatcher();
	return hleLogDebug(LOG_CPU, 0);
}

u32 sceKernelIcacheClearAll(void)
{
	return sceKernelIcacheInvalidateAll();
}

typedef struct
{
	u32 size;
	u32 status;
	u32 clockPart1;
	u32 clockPart2;
	u32 perfcounter1;
	u32 perfcounter2;
	u32 perfcounter3;
} SystemStatus;

static int sceKernelReferSystemStatus(u32 statusPtr)
{
	SystemStatus *status = GUEST_PTR(SystemStatus, statusPtr);

	if (status)
	{
		memset(status, 0, sizeof(*status));
		status->size = sizeof(*status);
		/* TODO: Fill in the struct! */
	}
	return hleLogDebug(LOG_sceKernel, 0);
}

/* This seems to simply has no parameter:
 * https://pspdev.github.io/pspsdk/group__ThreadMan.html#ga8fd30da51b9dc0507ac4dae04a7e4a17
 * In testing it just returns null in around 140-150 cycles.  See issue #17623. */
static u32 sceKernelReferThreadProfiler(void)
{
	hleEatCycles(140);
	return hleLogDebug(LOG_sceKernel, 0);
}

static int sceKernelReferGlobalProfiler(void)
{
	hleEatCycles(140);
	return hleLogDebug(LOG_sceKernel, 0);
}

HLE_WRAP4(HLE_RET, sceKernelCreateEventFlag, S, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelClearEventFlag, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteEventFlag, N)
HLE_WRAP2(HLE_RET, sceKernelSetEventFlag, N, N)
HLE_WRAP5(HLE_RET, sceKernelWaitEventFlag, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceKernelWaitEventFlagCB, N, N, N, N, N)
HLE_WRAP4(HLE_RET, sceKernelPollEventFlag, N, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelCancelEventFlag, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferEventFlagStatus, N, N)
HLE_WRAP3(HLE_RET, sceKernelCancelSema, N, N, N)
HLE_WRAP5(HLE_RET, sceKernelCreateSema, S, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteSema, N)
HLE_WRAP2(HLE_RET, sceKernelPollSema, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferSemaStatus, N, N)
HLE_WRAP2(HLE_RET, sceKernelSignalSema, N, N)
HLE_WRAP3(HLE_RET, sceKernelWaitSema, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelWaitSemaCB, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteLwMutex, N)
HLE_WRAP5(HLE_RET, sceKernelCreateLwMutex, N, S, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferLwMutexStatusByID, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteMutex, N)
HLE_WRAP3(HLE_RET, sceKernelLockMutex, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelLockMutexCB, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelUnlockMutex, N, N)
HLE_WRAP4(HLE_RET, sceKernelCreateMutex, S, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelTryLockMutex, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferMutexStatus, N, N)
HLE_WRAP3(HLE_RET, sceKernelCancelMutex, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelCancelWakeupThread, N)
HLE_WRAP2(HLE_RET, sceKernelChangeCurrentThreadAttr, N, N)
HLE_WRAP2(HLE_RET, sceKernelChangeThreadPriority, N, N)
HLE_WRAP6(HLE_RET, sceKernelCreateThread, S, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteThread, N)
HLE_WRAP1(HLE_RET, sceKernelDelaySysClockThread, N)
HLE_WRAP1(HLE_RET, sceKernelDelaySysClockThreadCB, N)
HLE_WRAP1(HLE_RET, sceKernelDelayThread, N)
HLE_WRAP1(HLE_RET, sceKernelDelayThreadCB, N)
HLE_WRAP1(HLE_RET, sceKernelExitThread, N)
HLE_WRAP1(HLE_RET, sceKernelExitDeleteThread, N)
HLE_WRAP0(HLE_RET, sceKernelGetThreadCurrentPriority)
HLE_WRAP0(HLE_RET, sceKernelGetThreadId)
HLE_WRAP1(HLE_RET, sceKernelGetThreadExitStatus, N)
HLE_WRAP1(HLE_RET, sceKernelGetThreadStackFreeSize, N)
HLE_WRAP2(HLE_RET, sceKernelReferThreadRunStatus, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferThreadStatus, N, N)
HLE_WRAP1(HLE_RET, sceKernelReleaseWaitThread, N)
HLE_WRAP1(HLE_RET, sceKernelResumeThread, N)
HLE_WRAP0(HLE_RET, sceKernelSuspendDispatchThread)
HLE_WRAP1(HLE_RET, sceKernelResumeDispatchThread, N)
HLE_WRAP1(HLE_RET, sceKernelRotateThreadReadyQueue, N)
HLE_WRAP0(HLE_RET, sceKernelSleepThread)
HLE_WRAP0(HLE_RET, sceKernelSleepThreadCB)
HLE_WRAP3(HLE_RET, sceKernelStartThread, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelSuspendThread, N)
HLE_WRAP1(HLE_RET, sceKernelTerminateThread, N)
HLE_WRAP1(HLE_RET, sceKernelTerminateDeleteThread, N)
HLE_WRAP2(HLE_RET, sceKernelWaitThreadEndCB, N, N)
HLE_WRAP0(HLE_RET, sceKernelCheckThreadStack)
HLE_WRAP4(HLE_RET, sceKernelGetThreadmanIdList, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelGetThreadmanIdType, N)
HLE_WRAP3(HLE_RET, sceKernelExtendThreadStack, N, N, N)
HLE_WRAP0(HLE_RET64, sceKernelGetSystemTimeWide)
HLE_WRAP1(HLE_RET, sceKernelGetSystemTime, N)
HLE_WRAP0(HLE_RET, sceKernelGetSystemTimeLow)
HLE_WRAP0(HLE_RET, sceKernelReferGlobalProfiler)
HLE_WRAP1(HLE_RET, sceKernelReferSystemStatus, N)
HLE_WRAP0(HLE_RET, sceKernelReferThreadProfiler)
HLE_WRAP3(HLE_RET, sceKernelSetAlarm, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelSetSysClockAlarm, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelCancelAlarm, N)
HLE_WRAP2(HLE_RET, sceKernelReferAlarmStatus, N, N)
HLE_WRAP3(HLE_RET, sceKernelSysClock2USec, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelUSec2SysClock, N, N)
HLE_WRAP1(HLE_RET64, sceKernelUSec2SysClockWide, N)
HLE_WRAP4(HLE_RET, sceKernelSysClock2USecWide, N, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelWaitThreadEnd, N, N)
HLE_WRAP1(HLE_RET, sceKernelWakeupThread, N)
HLE_WRAP5(HLE_RET, sceKernelRegisterThreadEventHandler, S, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelReleaseThreadEventHandler, N)
HLE_WRAP2(HLE_RET, sceKernelReferThreadEventHandlerStatus, N, N)
HLE_WRAP3(HLE_RET, sceKernelCreateCallback, S, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteCallback, N)
HLE_WRAP2(HLE_RET, sceKernelNotifyCallback, N, N)
HLE_WRAP1(HLE_RET, sceKernelCancelCallback, N)
HLE_WRAP1(HLE_RET, sceKernelGetCallbackCount, N)
HLE_WRAP2(HLE_RET, sceKernelReferCallbackStatus, N, N)
HLE_WRAP3(HLE_RET, sceKernelCreateMbx, S, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteMbx, N)
HLE_WRAP2(HLE_RET, sceKernelSendMbx, N, N)
HLE_WRAP3(HLE_RET, sceKernelReceiveMbx, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelReceiveMbxCB, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelPollMbx, N, N)
HLE_WRAP2(HLE_RET, sceKernelCancelReceiveMbx, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferMbxStatus, N, N)
HLE_WRAP5(HLE_RET, sceKernelCreateMsgPipe, S, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteMsgPipe, N)
HLE_WRAP6(HLE_RET, sceKernelSendMsgPipe, N, N, N, N, N, N)
HLE_WRAP6(HLE_RET, sceKernelSendMsgPipeCB, N, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceKernelTrySendMsgPipe, N, N, N, N, N)
HLE_WRAP6(HLE_RET, sceKernelReceiveMsgPipe, N, N, N, N, N, N)
HLE_WRAP6(HLE_RET, sceKernelReceiveMsgPipeCB, N, N, N, N, N, N)
HLE_WRAP5(HLE_RET, sceKernelTryReceiveMsgPipe, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelCancelMsgPipe, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferMsgPipeStatus, N, N)
HLE_WRAP5(HLE_RET, sceKernelCreateVpl, S, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteVpl, N)
HLE_WRAP4(HLE_RET, sceKernelAllocateVpl, N, N, N, N)
HLE_WRAP4(HLE_RET, sceKernelAllocateVplCB, N, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelTryAllocateVpl, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelFreeVpl, N, N)
HLE_WRAP2(HLE_RET, sceKernelCancelVpl, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferVplStatus, N, N)
HLE_WRAP6(HLE_RET, sceKernelCreateFpl, S, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteFpl, N)
HLE_WRAP3(HLE_RET, sceKernelAllocateFpl, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelAllocateFplCB, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelTryAllocateFpl, N, N)
HLE_WRAP2(HLE_RET, sceKernelFreeFpl, N, N)
HLE_WRAP2(HLE_RET, sceKernelCancelFpl, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferFplStatus, N, N)
HLE_WRAP2(HLE_RET, sceKernelCreateVTimer, S, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteVTimer, N)
HLE_WRAP1(HLE_RET, sceKernelStartVTimer, N)
HLE_WRAP1(HLE_RET, sceKernelStopVTimer, N)
HLE_WRAP1(HLE_RET, sceKernelCancelVTimerHandler, N)
HLE_WRAP2(HLE_RET, sceKernelGetVTimerBase, N, N)
HLE_WRAP1(HLE_RET64, sceKernelGetVTimerBaseWide, N)
HLE_WRAP2(HLE_RET, sceKernelGetVTimerTime, N, N)
HLE_WRAP1(HLE_RET64, sceKernelGetVTimerTimeWide, N)
HLE_WRAP2(HLE_RET, sceKernelReferVTimerStatus, N, N)
HLE_WRAP2(HLE_RET, sceKernelSetVTimerTime, N, N)
HLE_WRAP64_2(HLE_RET64, sceKernelSetVTimerTimeWide)
HLE_WRAP4(HLE_RET, sceKernelSetVTimerHandler, N, N, N, N)
HLE_WRAP64_4(HLE_RET, sceKernelSetVTimerHandlerWide)
HLE_WRAP6(HLE_RET, sceKernelCreateTlspl, S, N, N, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelDeleteTlspl, N)
HLE_WRAP2(HLE_RET, sceKernelReferTlsplStatus, N, N)
HLE_WRAP1(HLE_RET, sceKernelFreeTlspl, N)
HLE_WRAP1(HLE_VOID, _sceKernelExitThread, N)
HLE_WRAP2(HLE_RET, sceKernelLibcGettimeofday, N, N)
HLE_WRAP0(HLE_RET, sceKernelDcacheWritebackAll)
HLE_WRAP0(HLE_RET, sceKernelLibcClock)
HLE_WRAP0(HLE_RET, sceKernelDcacheWritebackInvalidateAll)
HLE_WRAP3(HLE_RET, _sceKernelAllocateTlspl, N, N, N)
HLE_WRAP0(HLE_RET, sceKernelGetUserLevel)
HLE_WRAP0(HLE_RET, sceKernelIsUserModeThread)
HLE_WRAP0(HLE_VOID, sceKernelExitGame)
HLE_WRAP1(HLE_RET, sceKernelRegisterExitCallback, N)
HLE_WRAP2(HLE_RET, sceKernelLoadExec, S, N)
HLE_WRAP0(HLE_VOID, sceKernelExitGameWithStatus)
HLE_WRAP0(HLE_RET, LoadExecForUser_362A956B)
HLE_WRAP1(HLE_RET, sceKernelExitVSH, N)
HLE_WRAP3(HLE_RET, sceKernelLoadExecBufferVSHUsbWlan, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelIcacheInvalidateRange, N, N)
HLE_WRAP3(HLE_RET, sceKernelUtilsSha1Digest, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelDcacheWritebackRange, N, N)
HLE_WRAP2(HLE_RET, sceKernelDcacheWritebackInvalidateRange, N, N)
HLE_WRAP2(HLE_RET, sceKernelDcacheInvalidateRange, N, N)
HLE_WRAP0(HLE_RET, sceKernelIcacheInvalidateAll)

static const HLEFunction ThreadManForUser[] =
{
	{ 0x55C20A00, &Wrap_sceKernelCreateEventFlag, "sceKernelCreateEventFlag", 'i', "sxxx" },
	{ 0x812346E4, &Wrap_sceKernelClearEventFlag, "sceKernelClearEventFlag", 'x', "ix" },
	{ 0xEF9E4C70, &Wrap_sceKernelDeleteEventFlag, "sceKernelDeleteEventFlag", 'x', "i" },
	{ 0x1FB15A32, &Wrap_sceKernelSetEventFlag, "sceKernelSetEventFlag", 'x', "ix" },
	{ 0x402FCF22, &Wrap_sceKernelWaitEventFlag, "sceKernelWaitEventFlag", 'i', "ixxpp", HLE_NOT_IN_INTERRUPT },
	{ 0x328C546A, &Wrap_sceKernelWaitEventFlagCB, "sceKernelWaitEventFlagCB", 'i', "ixxpp", HLE_NOT_IN_INTERRUPT },
	{ 0x30FD48F0, &Wrap_sceKernelPollEventFlag, "sceKernelPollEventFlag", 'i', "ixxp" },
	{ 0xCD203292, &Wrap_sceKernelCancelEventFlag, "sceKernelCancelEventFlag", 'x', "ixp" },
	{ 0xA66B0120, &Wrap_sceKernelReferEventFlagStatus, "sceKernelReferEventFlagStatus", 'x', "ix" },

	{ 0x8FFDF9A2, &Wrap_sceKernelCancelSema, "sceKernelCancelSema", 'i', "iix" },
	{ 0xD6DA4BA1, &Wrap_sceKernelCreateSema, "sceKernelCreateSema", 'i', "sxiip" },
	{ 0x28B6489C, &Wrap_sceKernelDeleteSema, "sceKernelDeleteSema", 'i', "i" },
	{ 0x58B1F937, &Wrap_sceKernelPollSema, "sceKernelPollSema", 'i', "ii" },
	{ 0xBC6FEBC5, &Wrap_sceKernelReferSemaStatus, "sceKernelReferSemaStatus", 'i', "ip" },
	{ 0x3F53E640, &Wrap_sceKernelSignalSema, "sceKernelSignalSema", 'i', "ii" },
	{ 0x4E3A1105, &Wrap_sceKernelWaitSema, "sceKernelWaitSema", 'i', "iix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x6D212BAC, &Wrap_sceKernelWaitSemaCB, "sceKernelWaitSemaCB", 'i', "iix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },

	{ 0x60107536, &Wrap_sceKernelDeleteLwMutex, "sceKernelDeleteLwMutex", 'i', "x" },
	{ 0x19CFF145, &Wrap_sceKernelCreateLwMutex, "sceKernelCreateLwMutex", 'i', "xsxix" },
	{ 0x4C145944, &Wrap_sceKernelReferLwMutexStatusByID, "sceKernelReferLwMutexStatusByID", 'i', "xp" },
	/* NOTE: LockLwMutex, UnlockLwMutex, and ReferLwMutexStatus are in Kernel_Library, see sceKernelInterrupt.c.
	 * The below should not be called directly.
	 * {0x71040D5C, nullptr,                                            "_sceKernelTryLockLwMutex",                  '?', ""        },
	 * {0x7CFF8CF3, nullptr,                                            "_sceKernelLockLwMutex",                     '?', ""        },
	 * {0x31327F19, nullptr,                                            "_sceKernelLockLwMutexCB",                   '?', ""        },
	 * {0xBEED3A47, nullptr,                                            "_sceKernelUnlockLwMutex",                   '?', ""        }, */

	{ 0xF8170FBE, &Wrap_sceKernelDeleteMutex, "sceKernelDeleteMutex", 'i', "i" },
	{ 0xB011B11F, &Wrap_sceKernelLockMutex, "sceKernelLockMutex", 'i', "iix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x5BF4DD27, &Wrap_sceKernelLockMutexCB, "sceKernelLockMutexCB", 'i', "iix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x6B30100F, &Wrap_sceKernelUnlockMutex, "sceKernelUnlockMutex", 'i', "ii" },
	{ 0xB7D098C6, &Wrap_sceKernelCreateMutex, "sceKernelCreateMutex", 'i', "sxip" },
	{ 0x0DDCD2C9, &Wrap_sceKernelTryLockMutex, "sceKernelTryLockMutex", 'i', "ii" },
	{ 0xA9C2CB9A, &Wrap_sceKernelReferMutexStatus, "sceKernelReferMutexStatus", 'i', "ip" },
	{ 0x87D9223C, &Wrap_sceKernelCancelMutex, "sceKernelCancelMutex", 'i', "iix" },

	{ 0xFCCFAD26, &Wrap_sceKernelCancelWakeupThread, "sceKernelCancelWakeupThread", 'i', "i" },
	{ 0x1AF94D03, NULL, "sceKernelDonateWakeupThread", '?', "" },
	{ 0xEA748E31, &Wrap_sceKernelChangeCurrentThreadAttr, "sceKernelChangeCurrentThreadAttr", 'i', "xx" },
	{ 0x71BC9871, &Wrap_sceKernelChangeThreadPriority, "sceKernelChangeThreadPriority", 'i', "ii" },
	{ 0x446D8DE6, &Wrap_sceKernelCreateThread, "sceKernelCreateThread", 'i', "sxxixx", HLE_NOT_IN_INTERRUPT },
	{ 0x9FA03CD3, &Wrap_sceKernelDeleteThread, "sceKernelDeleteThread", 'i', "i" },
	{ 0xBD123D9E, &Wrap_sceKernelDelaySysClockThread, "sceKernelDelaySysClockThread", 'i', "P", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x1181E963, &Wrap_sceKernelDelaySysClockThreadCB, "sceKernelDelaySysClockThreadCB", 'i', "P", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xCEADEB47, &Wrap_sceKernelDelayThread, "sceKernelDelayThread", 'i', "x", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x68DA9E36, &Wrap_sceKernelDelayThreadCB, "sceKernelDelayThreadCB", 'i', "x", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xAA73C935, &Wrap_sceKernelExitThread, "sceKernelExitThread", 'i', "i" },
	{ 0x809CE29B, &Wrap_sceKernelExitDeleteThread, "sceKernelExitDeleteThread", 'i', "i" },
	{ 0x94AA61EE, &Wrap_sceKernelGetThreadCurrentPriority, "sceKernelGetThreadCurrentPriority", 'i', "" },
	{ 0x293B45B8, &Wrap_sceKernelGetThreadId, "sceKernelGetThreadId", 'i', "", HLE_NOT_IN_INTERRUPT },
	{ 0x3B183E26, &Wrap_sceKernelGetThreadExitStatus, "sceKernelGetThreadExitStatus", 'i', "i" },
	{ 0x52089CA1, &Wrap_sceKernelGetThreadStackFreeSize, "sceKernelGetThreadStackFreeSize", 'i', "i" },
	{ 0xFFC36A14, &Wrap_sceKernelReferThreadRunStatus, "sceKernelReferThreadRunStatus", 'x', "xx" },
	{ 0x17C1684E, &Wrap_sceKernelReferThreadStatus, "sceKernelReferThreadStatus", 'i', "xp" },
	{ 0x2C34E053, &Wrap_sceKernelReleaseWaitThread, "sceKernelReleaseWaitThread", 'i', "i" },
	{ 0x75156E8F, &Wrap_sceKernelResumeThread, "sceKernelResumeThread", 'i', "i" },
	{ 0x3AD58B8C, &Wrap_sceKernelSuspendDispatchThread, "sceKernelSuspendDispatchThread", 'x', "", HLE_NOT_IN_INTERRUPT },
	{ 0x27E22EC2, &Wrap_sceKernelResumeDispatchThread, "sceKernelResumeDispatchThread", 'x', "x", HLE_NOT_IN_INTERRUPT },
	{ 0x912354A7, &Wrap_sceKernelRotateThreadReadyQueue, "sceKernelRotateThreadReadyQueue", 'i', "i" },
	{ 0x9ACE131E, &Wrap_sceKernelSleepThread, "sceKernelSleepThread", 'i', "", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x82826F70, &Wrap_sceKernelSleepThreadCB, "sceKernelSleepThreadCB", 'i', "", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xF475845D, &Wrap_sceKernelStartThread, "sceKernelStartThread", 'i', "iix", HLE_NOT_IN_INTERRUPT },
	{ 0x9944F31F, &Wrap_sceKernelSuspendThread, "sceKernelSuspendThread", 'i', "i" },
	{ 0x616403BA, &Wrap_sceKernelTerminateThread, "sceKernelTerminateThread", 'i', "i" },
	{ 0x383F7BCC, &Wrap_sceKernelTerminateDeleteThread, "sceKernelTerminateDeleteThread", 'i', "i" },
	{ 0x840E8133, &Wrap_sceKernelWaitThreadEndCB, "sceKernelWaitThreadEndCB", 'i', "ix" },
	{ 0xD13BDE95, &Wrap_sceKernelCheckThreadStack, "sceKernelCheckThreadStack", 'i', "" },

	{ 0x94416130, &Wrap_sceKernelGetThreadmanIdList, "sceKernelGetThreadmanIdList", 'x', "xxxx" },
	{ 0x57CF62DD, &Wrap_sceKernelGetThreadmanIdType, "sceKernelGetThreadmanIdType", 'x', "x" },
	{ 0xBC80EC7C, &Wrap_sceKernelExtendThreadStack, "sceKernelExtendThreadStack", 'x', "xxx" },
	/* NOTE: Takes a UID from sceKernelMemory's sceKernelAllocMemoryBlock and seems thread stack related.
	 * {0x28BFD974, nullptr,                                           "ThreadManForUser_28BFD974",                  '?', ""        }, */

	{ 0x82BC5777, &Wrap_sceKernelGetSystemTimeWide, "sceKernelGetSystemTimeWide", 'X', "" },
	{ 0xDB738F35, &Wrap_sceKernelGetSystemTime, "sceKernelGetSystemTime", 'i', "x" },
	{ 0x369ED59D, &Wrap_sceKernelGetSystemTimeLow, "sceKernelGetSystemTimeLow", 'x', "" },

	{ 0x8218B4DD, &Wrap_sceKernelReferGlobalProfiler, "sceKernelReferGlobalProfiler", 'i', "" },
	{ 0x627E6F3A, &Wrap_sceKernelReferSystemStatus, "sceKernelReferSystemStatus", 'i', "x" },
	{ 0x64D4540E, &Wrap_sceKernelReferThreadProfiler, "sceKernelReferThreadProfiler", 'x', "" },

	/* Fifa Street 2 uses alarms */
	{ 0x6652B8CA, &Wrap_sceKernelSetAlarm, "sceKernelSetAlarm", 'i', "xxx" },
	{ 0xB2C25152, &Wrap_sceKernelSetSysClockAlarm, "sceKernelSetSysClockAlarm", 'i', "xxx" },
	{ 0x7E65B999, &Wrap_sceKernelCancelAlarm, "sceKernelCancelAlarm", 'i', "i" },
	{ 0xDAA3F564, &Wrap_sceKernelReferAlarmStatus, "sceKernelReferAlarmStatus", 'i', "ix" },

	{ 0xBA6B92E2, &Wrap_sceKernelSysClock2USec, "sceKernelSysClock2USec", 'i', "xxx" },
	{ 0x110DEC9A, &Wrap_sceKernelUSec2SysClock, "sceKernelUSec2SysClock", 'i', "xx" },
	{ 0xC8CD158C, &Wrap_sceKernelUSec2SysClockWide, "sceKernelUSec2SysClockWide", 'X', "x" },
	{ 0xE1619D7C, &Wrap_sceKernelSysClock2USecWide, "sceKernelSysClock2USecWide", 'i', "xxxx" },

	{ 0x278C0DF5, &Wrap_sceKernelWaitThreadEnd, "sceKernelWaitThreadEnd", 'i', "ix" },
	{ 0xD59EAD2F, &Wrap_sceKernelWakeupThread, "sceKernelWakeupThread", 'i', "i" }, /* AI Go, audio? */

	{ 0x0C106E53, &Wrap_sceKernelRegisterThreadEventHandler, "sceKernelRegisterThreadEventHandler", 'i', "sixxx" },
	{ 0x72F3C145, &Wrap_sceKernelReleaseThreadEventHandler, "sceKernelReleaseThreadEventHandler", 'i', "i" },
	{ 0x369EEB6B, &Wrap_sceKernelReferThreadEventHandlerStatus, "sceKernelReferThreadEventHandlerStatus", 'i', "ip" },

	{ 0x349D6D6C, &sceKernelCheckCallback, "sceKernelCheckCallback", 'i', "" },
	{ 0xE81CAF8F, &Wrap_sceKernelCreateCallback, "sceKernelCreateCallback", 'i', "sxx" },
	{ 0xEDBA5844, &Wrap_sceKernelDeleteCallback, "sceKernelDeleteCallback", 'i', "i" },
	{ 0xC11BA8C4, &Wrap_sceKernelNotifyCallback, "sceKernelNotifyCallback", 'i', "ii" },
	{ 0xBA4051D6, &Wrap_sceKernelCancelCallback, "sceKernelCancelCallback", 'i', "i" },
	{ 0x2A3D44FF, &Wrap_sceKernelGetCallbackCount, "sceKernelGetCallbackCount", 'i', "i" },
	{ 0x730ED8BC, &Wrap_sceKernelReferCallbackStatus, "sceKernelReferCallbackStatus", 'i', "ip" },

	{ 0x8125221D, &Wrap_sceKernelCreateMbx, "sceKernelCreateMbx", 'i', "sxx" },
	{ 0x86255ADA, &Wrap_sceKernelDeleteMbx, "sceKernelDeleteMbx", 'i', "i" },
	{ 0xE9B3061E, &Wrap_sceKernelSendMbx, "sceKernelSendMbx", 'i', "ix" },
	{ 0x18260574, &Wrap_sceKernelReceiveMbx, "sceKernelReceiveMbx", 'i', "ixx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xF3986382, &Wrap_sceKernelReceiveMbxCB, "sceKernelReceiveMbxCB", 'i', "ixx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x0D81716A, &Wrap_sceKernelPollMbx, "sceKernelPollMbx", 'i', "ix" },
	{ 0x87D4DD36, &Wrap_sceKernelCancelReceiveMbx, "sceKernelCancelReceiveMbx", 'i', "ix" },
	{ 0xA8E8C846, &Wrap_sceKernelReferMbxStatus, "sceKernelReferMbxStatus", 'i', "ip" },

	{ 0x7C0DC2A0, &Wrap_sceKernelCreateMsgPipe, "sceKernelCreateMsgPipe", 'i', "sixxp" },
	{ 0xF0B7DA1C, &Wrap_sceKernelDeleteMsgPipe, "sceKernelDeleteMsgPipe", 'i', "i" },
	{ 0x876DBFAD, &Wrap_sceKernelSendMsgPipe, "sceKernelSendMsgPipe", 'i', "ixxxxx" },
	{ 0x7C41F2C2, &Wrap_sceKernelSendMsgPipeCB, "sceKernelSendMsgPipeCB", 'i', "ixxxxx" },
	{ 0x884C9F90, &Wrap_sceKernelTrySendMsgPipe, "sceKernelTrySendMsgPipe", 'i', "ixxxx" },
	{ 0x74829B76, &Wrap_sceKernelReceiveMsgPipe, "sceKernelReceiveMsgPipe", 'i', "ixxxxx" },
	{ 0xFBFA697D, &Wrap_sceKernelReceiveMsgPipeCB, "sceKernelReceiveMsgPipeCB", 'i', "ixxxxx" },
	{ 0xDF52098F, &Wrap_sceKernelTryReceiveMsgPipe, "sceKernelTryReceiveMsgPipe", 'i', "ixxxx" },
	{ 0x349B864D, &Wrap_sceKernelCancelMsgPipe, "sceKernelCancelMsgPipe", 'i', "ixx" },
	{ 0x33BE4024, &Wrap_sceKernelReferMsgPipeStatus, "sceKernelReferMsgPipeStatus", 'i', "ip" },

	{ 0x56C039B5, &Wrap_sceKernelCreateVpl, "sceKernelCreateVpl", 'i', "sixxp" },
	{ 0x89B3D48C, &Wrap_sceKernelDeleteVpl, "sceKernelDeleteVpl", 'i', "i" },
	{ 0xBED27435, &Wrap_sceKernelAllocateVpl, "sceKernelAllocateVpl", 'i', "ixxx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xEC0A693F, &Wrap_sceKernelAllocateVplCB, "sceKernelAllocateVplCB", 'i', "ixxx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xAF36D708, &Wrap_sceKernelTryAllocateVpl, "sceKernelTryAllocateVpl", 'i', "ixx" },
	{ 0xB736E9FF, &Wrap_sceKernelFreeVpl, "sceKernelFreeVpl", 'i', "ix" },
	{ 0x1D371B8A, &Wrap_sceKernelCancelVpl, "sceKernelCancelVpl", 'i', "ix" },
	{ 0x39810265, &Wrap_sceKernelReferVplStatus, "sceKernelReferVplStatus", 'i', "ip" },

	{ 0xC07BB470, &Wrap_sceKernelCreateFpl, "sceKernelCreateFpl", 'i', "sixxxp" },
	{ 0xED1410E0, &Wrap_sceKernelDeleteFpl, "sceKernelDeleteFpl", 'i', "i" },
	{ 0xD979E9BF, &Wrap_sceKernelAllocateFpl, "sceKernelAllocateFpl", 'i', "ixx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xE7282CB6, &Wrap_sceKernelAllocateFplCB, "sceKernelAllocateFplCB", 'i', "ixx", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x623AE665, &Wrap_sceKernelTryAllocateFpl, "sceKernelTryAllocateFpl", 'i', "ix" },
	{ 0xF6414A71, &Wrap_sceKernelFreeFpl, "sceKernelFreeFpl", 'i', "ix" },
	{ 0xA8AA591F, &Wrap_sceKernelCancelFpl, "sceKernelCancelFpl", 'i', "ix" },
	{ 0xD8199E4C, &Wrap_sceKernelReferFplStatus, "sceKernelReferFplStatus", 'i', "ip" },

	{ 0x20FFF560, &Wrap_sceKernelCreateVTimer, "sceKernelCreateVTimer", 'x', "sx", HLE_NOT_IN_INTERRUPT },
	{ 0x328F9E52, &Wrap_sceKernelDeleteVTimer, "sceKernelDeleteVTimer", 'x', "i", HLE_NOT_IN_INTERRUPT },
	{ 0xC68D9437, &Wrap_sceKernelStartVTimer, "sceKernelStartVTimer", 'x', "i" },
	{ 0xD0AEEE87, &Wrap_sceKernelStopVTimer, "sceKernelStopVTimer", 'x', "i" },
	{ 0xD2D615EF, &Wrap_sceKernelCancelVTimerHandler, "sceKernelCancelVTimerHandler", 'x', "i" },
	{ 0xB3A59970, &Wrap_sceKernelGetVTimerBase, "sceKernelGetVTimerBase", 'x', "ix" },
	{ 0xB7C18B77, &Wrap_sceKernelGetVTimerBaseWide, "sceKernelGetVTimerBaseWide", 'X', "i" },
	{ 0x034A921F, &Wrap_sceKernelGetVTimerTime, "sceKernelGetVTimerTime", 'x', "ix" },
	{ 0xC0B3FFD2, &Wrap_sceKernelGetVTimerTimeWide, "sceKernelGetVTimerTimeWide", 'X', "i" },
	{ 0x5F32BEAA, &Wrap_sceKernelReferVTimerStatus, "sceKernelReferVTimerStatus", 'x', "ix" },
	{ 0x542AD630, &Wrap_sceKernelSetVTimerTime, "sceKernelSetVTimerTime", 'x', "ix" },
	{ 0xFB6425C3, &Wrap_sceKernelSetVTimerTimeWide, "sceKernelSetVTimerTimeWide", 'X', "iX" },
	{ 0xD8B299AE, &Wrap_sceKernelSetVTimerHandler, "sceKernelSetVTimerHandler", 'x', "ixxx" },
	{ 0x53B00E9A, &Wrap_sceKernelSetVTimerHandlerWide, "sceKernelSetVTimerHandlerWide", 'x', "iXxx" },

	{ 0x8DAFF657, &Wrap_sceKernelCreateTlspl, "sceKernelCreateTlspl", 'i', "sixxxp" },
	{ 0x32BF938E, &Wrap_sceKernelDeleteTlspl, "sceKernelDeleteTlspl", 'i', "i" },
	{ 0x721067F3, &Wrap_sceKernelReferTlsplStatus, "sceKernelReferTlsplStatus", 'i', "xp" },
	/* Not completely certain about args. */
	{ 0x4A719FB2, &Wrap_sceKernelFreeTlspl, "sceKernelFreeTlspl", 'i', "i" },
	/* _sceKernelAllocateTlspl is added at the end of the table.
	 * NOTE: sceKernelGetTlsAddr is in Kernel_Library, see sceKernelInterrupt.c. */

	/* Not sure if these should be hooked up. See below. */
	{ 0x0E927AED, &_sceKernelReturnFromTimerHandler, "_sceKernelReturnFromTimerHandler", 'v', "" },
	{ 0x532A522E, &Wrap__sceKernelExitThread, "_sceKernelExitThread", 'v', "i" },

	/* Shouldn't hook this up. No games should import this function manually and call it.
	 * {0x6E9EA350, _sceKernelReturnFromCallback,"_sceKernelReturnFromCallback"}, */
	{ 0x71EC4271, &Wrap_sceKernelLibcGettimeofday, "sceKernelLibcGettimeofday", 'x', "xx" },
	{ 0x79D1C3FA, &Wrap_sceKernelDcacheWritebackAll, "sceKernelDcacheWritebackAll", 'i', "" },
	{ 0x91E4F6A7, &Wrap_sceKernelLibcClock, "sceKernelLibcClock", 'x', "" },
	{ 0xB435DEC5, &Wrap_sceKernelDcacheWritebackInvalidateAll, "sceKernelDcacheWritebackInvalidateAll", 'i', "" },

	/* Internal, the syscall behind sceKernelGetTlsAddr in usersystemlib. */
	{ 0x65F54FFB, &Wrap__sceKernelAllocateTlspl, "_sceKernelAllocateTlspl", 'i', "ixp" }
};

static const HLEFunction ThreadManForKernel[] =
{
	{ 0xCEADEB47, &Wrap_sceKernelDelayThread, "sceKernelDelayThread", 'i', "x", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED | HLE_KERNEL_SYSCALL },
	{ 0x446D8DE6, &Wrap_sceKernelCreateThread, "sceKernelCreateThread", 'i', "sxxixx", HLE_NOT_IN_INTERRUPT | HLE_KERNEL_SYSCALL },
	{ 0xF475845D, &Wrap_sceKernelStartThread, "sceKernelStartThread", 'i', "iix", HLE_NOT_IN_INTERRUPT | HLE_KERNEL_SYSCALL },
	{ 0x9FA03CD3, &Wrap_sceKernelDeleteThread, "sceKernelDeleteThread", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0xAA73C935, &Wrap_sceKernelExitThread, "sceKernelExitThread", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x809CE29B, &Wrap_sceKernelExitDeleteThread, "sceKernelExitDeleteThread", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x9944F31F, &Wrap_sceKernelSuspendThread, "sceKernelSuspendThread", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x75156E8F, &Wrap_sceKernelResumeThread, "sceKernelResumeThread", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x94416130, &Wrap_sceKernelGetThreadmanIdList, "sceKernelGetThreadmanIdList", 'x', "xxxx", HLE_KERNEL_SYSCALL },
	{ 0x278C0DF5, &Wrap_sceKernelWaitThreadEnd, "sceKernelWaitThreadEnd", 'i', "ix", HLE_KERNEL_SYSCALL },
	{ 0xD6DA4BA1, &Wrap_sceKernelCreateSema, "sceKernelCreateSema", 'i', "sxiip", HLE_KERNEL_SYSCALL },
	{ 0x28B6489C, &Wrap_sceKernelDeleteSema, "sceKernelDeleteSema", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x3F53E640, &Wrap_sceKernelSignalSema, "sceKernelSignalSema", 'i', "ii", HLE_KERNEL_SYSCALL },
	{ 0x4E3A1105, &Wrap_sceKernelWaitSema, "sceKernelWaitSema", 'i', "iix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED | HLE_KERNEL_SYSCALL },
	{ 0x58B1F937, &Wrap_sceKernelPollSema, "sceKernelPollSema", 'i', "ii", HLE_KERNEL_SYSCALL },
	{ 0x55C20A00, &Wrap_sceKernelCreateEventFlag, "sceKernelCreateEventFlag", 'i', "sxxx", HLE_KERNEL_SYSCALL },
	{ 0xEF9E4C70, &Wrap_sceKernelDeleteEventFlag, "sceKernelDeleteEventFlag", 'x', "i", HLE_KERNEL_SYSCALL },
	{ 0x1FB15A32, &Wrap_sceKernelSetEventFlag, "sceKernelSetEventFlag", 'x', "ix", HLE_KERNEL_SYSCALL },
	{ 0x812346E4, &Wrap_sceKernelClearEventFlag, "sceKernelClearEventFlag", 'x', "ix", HLE_KERNEL_SYSCALL },
	{ 0x402FCF22, &Wrap_sceKernelWaitEventFlag, "sceKernelWaitEventFlag", 'i', "ixxpp", HLE_NOT_IN_INTERRUPT | HLE_KERNEL_SYSCALL },
	{ 0xC07BB470, &Wrap_sceKernelCreateFpl, "sceKernelCreateFpl", 'i', "sixxxp", HLE_KERNEL_SYSCALL },
	{ 0xED1410E0, &Wrap_sceKernelDeleteFpl, "sceKernelDeleteFpl", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x623AE665, &Wrap_sceKernelTryAllocateFpl, "sceKernelTryAllocateFpl", 'i', "ix", HLE_KERNEL_SYSCALL },
	{ 0x616403BA, &Wrap_sceKernelTerminateThread, "sceKernelTerminateThread", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x383F7BCC, &Wrap_sceKernelTerminateDeleteThread, "sceKernelTerminateDeleteThread", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x57CF62DD, &Wrap_sceKernelGetThreadmanIdType, "sceKernelGetThreadmanIdType", 'x', "x", HLE_KERNEL_SYSCALL },
	{ 0x94AA61EE, &Wrap_sceKernelGetThreadCurrentPriority, "sceKernelGetThreadCurrentPriority", 'i', "", HLE_KERNEL_SYSCALL },
	{ 0x293B45B8, &Wrap_sceKernelGetThreadId, "sceKernelGetThreadId", 'i', "", HLE_KERNEL_SYSCALL | HLE_NOT_IN_INTERRUPT },
	{ 0x3B183E26, &Wrap_sceKernelGetThreadExitStatus, "sceKernelGetThreadExitStatus", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0x82BC5777, &Wrap_sceKernelGetSystemTimeWide, "sceKernelGetSystemTimeWide", 'X', "", HLE_KERNEL_SYSCALL },
	{ 0xDB738F35, &Wrap_sceKernelGetSystemTime, "sceKernelGetSystemTime", 'i', "x", HLE_KERNEL_SYSCALL },
	{ 0x369ED59D, &Wrap_sceKernelGetSystemTimeLow, "sceKernelGetSystemTimeLow", 'x', "", HLE_KERNEL_SYSCALL },
	{ 0x6652B8CA, &Wrap_sceKernelSetAlarm, "sceKernelSetAlarm", 'i', "xxx", HLE_KERNEL_SYSCALL },
	{ 0xB2C25152, &Wrap_sceKernelSetSysClockAlarm, "sceKernelSetSysClockAlarm", 'i', "xxx", HLE_KERNEL_SYSCALL },
	{ 0x7E65B999, &Wrap_sceKernelCancelAlarm, "sceKernelCancelAlarm", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0xDAA3F564, &Wrap_sceKernelReferAlarmStatus, "sceKernelReferAlarmStatus", 'i', "ix", HLE_KERNEL_SYSCALL },
	{ 0x8125221D, &Wrap_sceKernelCreateMbx, "sceKernelCreateMbx", 'i', "sxx", HLE_KERNEL_SYSCALL },
	{ 0x86255ADA, &Wrap_sceKernelDeleteMbx, "sceKernelDeleteMbx", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0xE9B3061E, &Wrap_sceKernelSendMbx, "sceKernelSendMbx", 'i', "ix", HLE_KERNEL_SYSCALL },
	{ 0x18260574, &Wrap_sceKernelReceiveMbx, "sceKernelReceiveMbx", 'i', "ixx", HLE_KERNEL_SYSCALL | HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xF3986382, &Wrap_sceKernelReceiveMbxCB, "sceKernelReceiveMbxCB", 'i', "ixx", HLE_KERNEL_SYSCALL | HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0x0D81716A, &Wrap_sceKernelPollMbx, "sceKernelPollMbx", 'i', "ix", HLE_KERNEL_SYSCALL },
	{ 0x87D4DD36, &Wrap_sceKernelCancelReceiveMbx, "sceKernelCancelReceiveMbx", 'i', "ix", HLE_KERNEL_SYSCALL },
	{ 0xA8E8C846, &Wrap_sceKernelReferMbxStatus, "sceKernelReferMbxStatus", 'i', "ip", HLE_KERNEL_SYSCALL },
	{ 0x56C039B5, &Wrap_sceKernelCreateVpl, "sceKernelCreateVpl", 'i', "sixxp", HLE_KERNEL_SYSCALL },
	{ 0x89B3D48C, &Wrap_sceKernelDeleteVpl, "sceKernelDeleteVpl", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0xBED27435, &Wrap_sceKernelAllocateVpl, "sceKernelAllocateVpl", 'i', "ixxx", HLE_KERNEL_SYSCALL | HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xEC0A693F, &Wrap_sceKernelAllocateVplCB, "sceKernelAllocateVplCB", 'i', "ixxx", HLE_KERNEL_SYSCALL | HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{ 0xAF36D708, &Wrap_sceKernelTryAllocateVpl, "sceKernelTryAllocateVpl", 'i', "ixx", HLE_KERNEL_SYSCALL },
	{ 0xB736E9FF, &Wrap_sceKernelFreeVpl, "sceKernelFreeVpl", 'i', "ix", HLE_KERNEL_SYSCALL },
	{ 0x1D371B8A, &Wrap_sceKernelCancelVpl, "sceKernelCancelVpl", 'i', "ix", HLE_KERNEL_SYSCALL },
	{ 0x39810265, &Wrap_sceKernelReferVplStatus, "sceKernelReferVplStatus", 'i', "ip", HLE_KERNEL_SYSCALL },
	{ 0xBC31C1B9, NULL, "sceKernelExtendKernelStack", '?', "" },
	/* New entries must go here at the end, not inserted earlier in this table - the funcindex
	 * (this array position) gets baked directly into resolved-import syscall opcodes written
	 * into guest RAM (see SYSCALL_OP in HLE.c), which savestates capture verbatim. Inserting
	 * a new entry before an existing one shifts every later entry's index, silently corrupting
	 * any savestate taken after that entry was already resolved (see AGENTS.md). */
	{ 0x3AD58B8C, &Wrap_sceKernelSuspendDispatchThread, "sceKernelSuspendDispatchThread", 'x', "", HLE_NOT_IN_INTERRUPT | HLE_KERNEL_SYSCALL },
	{ 0x27E22EC2, &Wrap_sceKernelResumeDispatchThread, "sceKernelResumeDispatchThread", 'x', "x", HLE_NOT_IN_INTERRUPT | HLE_KERNEL_SYSCALL },
	{ 0xC11BA8C4, &Wrap_sceKernelNotifyCallback, "sceKernelNotifyCallback", 'i', "ii", HLE_KERNEL_SYSCALL },
	{ 0xF6427665, &Wrap_sceKernelGetUserLevel, "sceKernelGetUserLevel", 'i', "", HLE_KERNEL_SYSCALL },
	{ 0x85A2A5BF, &Wrap_sceKernelIsUserModeThread, "sceKernelIsUserModeThread", 'i', "", HLE_KERNEL_SYSCALL }
	/* NOT added on purpose, even though we implement all four for user mode already:
	 * sceKernelCreateMutex (0xB7D098C6), sceKernelLockMutex (0xB011B11F), sceKernelUnlockMutex
	 * (0x6B30100F) and sceKernelAllocateFpl (0xD979E9BF). They are what the real flash0 NAND and
	 * ID storage drivers use to set themselves up while booting the VSH, and leaving them
	 * unresolved is load-bearing: the drivers fail their init early and the boot moves on. Resolve
	 * them and the drivers instead get all the way through to talking to the NAND controller, which
	 * we don't emulate - sceIdStorage_Service then polls 0xbd101300 forever, no plugin module ever
	 * starts, and the boot is dead where it used to reach the shell. Adding these needs NAND MMIO
	 * (or HLE'ing sceIdStorage/sceNand above the driver) to land first. */
};

static const HLEFunction LoadExecForUser[] =
{
	{ 0x05572A5F, &Wrap_sceKernelExitGame, "sceKernelExitGame", 'v', "" },
	{ 0x4AC57943, &Wrap_sceKernelRegisterExitCallback, "sceKernelRegisterExitCallback", 'i', "i" },
	{ 0xBD2F1094, &Wrap_sceKernelLoadExec, "sceKernelLoadExec", 'i', "sx" },
	{ 0x2AC9954B, &Wrap_sceKernelExitGameWithStatus, "sceKernelExitGameWithStatus", 'v', "" },
	{ 0x362A956B, &Wrap_LoadExecForUser_362A956B, "LoadExecForUser_362A956B", 'i', "" },
	{ 0x8ADA38D3, NULL, "sceKernelLoadExecNpDrm", '?', "" }
};

static const HLEFunction LoadExecForKernel[] =
{
	{ 0x4AC57943, &Wrap_sceKernelRegisterExitCallback, "sceKernelRegisterExitCallback", 'i', "i", HLE_KERNEL_SYSCALL },
	{ 0xA3D5E142, &Wrap_sceKernelExitVSH, "sceKernelExitVSHVSH", 'i', "x", HLE_KERNEL_SYSCALL },
	{ 0x28D0D249, &Wrap_sceKernelLoadExec, "sceKernelLoadExecVSHMs2", 'i', "sx" },
	{ 0x6D302D3D, &Wrap_sceKernelExitVSH, "sceKernelExitVSHKernel", 'i', "x", HLE_KERNEL_SYSCALL }, /* when called in game mode it will have the same effect that sceKernelExitGame */
	{ 0x05572A5F, &Wrap_sceKernelExitGame, "sceKernelExitGame", 'v', "", HLE_KERNEL_SYSCALL },
	{ 0x08F7166C, &Wrap_sceKernelExitVSH, "sceKernelExitVSHVSH", 'i', "x", HLE_KERNEL_SYSCALL },
	{ 0xD940C83C, &Wrap_sceKernelLoadExec, "sceKernelLoadExecVSHMs2", 'i', "sx" },
	{ 0xF9CFCF2F, &Wrap_sceKernelLoadExec, "sceKernelLoadExec_F9CFCF2F", 'i', "sx" },
	{ 0xD8320A28, &Wrap_sceKernelLoadExec, "sceKernelLoadExecVSHDisc", 'i', "sx" },
	{ 0xC3474C2A, &Wrap_sceKernelExitVSH, "sceKernelExitVSHKernel", 'i', "x", HLE_KERNEL_SYSCALL },
	{ 0xBEF585EC, &Wrap_sceKernelLoadExecBufferVSHUsbWlan, "sceKernelLoadExecBufferVSHUsbWlan", 'i', "ixx" },
	/* Everything below here is only known by NID - even JPCSP, which is further along in VSH
	 * support, only knows them by name/NID (or not even that) and stubs them all out. */
	{ 0x11412288, NULL, "sceKernelLoadExec_11412288", '?', "" },
	{ 0xA5ECA6E3, NULL, "sceKernelLoadExec_11412288", '?', "" },
	{ 0x00745486, NULL, "sceKernelLoadExecVSHMs4", '?', "" },
	{ 0x4FB44D27, NULL, "sceKernelLoadExecVSHMs1", '?', "" },
	{ 0xCC6A47D2, NULL, "sceKernelLoadExecVSHMs3", '?', "" },
	{ 0x7CABED9B, NULL, "sceKernelLoadExecVSHMs5", '?', "" },
	{ 0x1B305B09, NULL, "sceKernelLoadExecVSHDiscDebug", '?', "" },
	{ 0xD4B49C4B, NULL, "sceKernelLoadExecVSHDiscUpdater", '?', "" },
	{ 0x2B8813AF, NULL, "sceKernelLoadExecBufferVSHUsbWlanDebug", '?', "" },
	{ 0x1F08547A, NULL, "sceKernelInvokeExitCallback", '?', "" },
	{ 0x1F88A490, NULL, "sceKernelRegisterExitCallback", '?', "" },
	{ 0x24114598, NULL, "sceKernelUnregisterExitCallback", '?', "" },
	{ 0xB57D0DEC, NULL, "sceKernelCheckExitCallback", '?', "" },
	{ 0x032A7938, NULL, "LoadExecForKernel_032A7938", '?', "" },
	{ 0x077BA314, NULL, "LoadExecForKernel_077BA314", '?', "" },
	{ 0x16A68007, NULL, "LoadExecForKernel_16A68007", '?', "" },
	{ 0x1B8AB02E, NULL, "LoadExecForKernel_1B8AB02E", '?', "" },
	{ 0x40564748, NULL, "LoadExecForKernel_40564748", '?', "" },
	{ 0x47A5A49C, NULL, "LoadExecForKernel_47A5A49C", '?', "" },
	{ 0x7CAFE77F, NULL, "LoadExecForKernel_7CAFE77F", '?', "" },
	{ 0x87C3589C, NULL, "LoadExecForKernel_87C3589C", '?', "" },
	{ 0x8C4679D3, NULL, "LoadExecForKernel_8C4679D3", '?', "" },
	{ 0x9BD32619, NULL, "LoadExecForKernel_9BD32619", '?', "" },
	{ 0xA6658F10, NULL, "LoadExecForKernel_A6658F10", '?', "" },
	{ 0xB343FDAB, NULL, "LoadExecForKernel_B343FDAB", '?', "" },
	{ 0xBC26BEEF, NULL, "LoadExecForKernel_BC26BEEF", '?', "" },
	{ 0xC11E6DF1, NULL, "LoadExecForKernel_C11E6DF1", '?', "" },
	{ 0xC540E3B3, NULL, "LoadExecForKernel_C540E3B3", '?', "" },
	{ 0xC7C83B1E, NULL, "LoadExecForKernel_C7C83B1E", '?', "" },
	{ 0xDBD0CF1B, NULL, "LoadExecForKernel_DBD0CF1B", '?', "" },
	{ 0xE1972A24, NULL, "LoadExecForKernel_E1972A24", '?', "" },
	{ 0xE704ECC3, NULL, "LoadExecForKernel_E704ECC3", '?', "" },
	{ 0xAE9EFC0D, NULL, "LoadExecForKernel_AE9EFC0D", '?', "" }
};

static const HLEFunction UtilsForKernel[] =
{
	{ 0xC2DF770E, &Wrap_sceKernelIcacheInvalidateRange, "sceKernelIcacheInvalidateRange", 'i', "xi", HLE_KERNEL_SYSCALL },
	{ 0x78934841, NULL, "sceKernelGzipDecompress", '?', "" },
	{ 0xE8DB3CE6, NULL, "sceKernelDeflateDecompress", '?', "" },
	{ 0x840259F1, &Wrap_sceKernelUtilsSha1Digest, "sceKernelUtilsSha1Digest", '?', "" },
	{ 0x9E5C5086, NULL, "sceKernelUtilsMd5BlockInit", '?', "" },
	{ 0x61E1E525, NULL, "sceKernelUtilsMd5BlockUpdate", '?', "" },
	{ 0xB8D24E78, NULL, "sceKernelUtilsMd5BlockResult", '?', "" },
	{ 0xC8186A58, NULL, "sceKernelUtilsMd5Digest", '?', "" },
	{ 0x6C6887EE, NULL, "UtilsForKernel_6C6887EE", '?', "" },
	{ 0x91E4F6A7, NULL, "sceKernelLibcClock", '?', "" },
	{ 0x27CC57F0, NULL, "sceKernelLibcTime", '?', "" },
	{ 0x79D1C3FA, &Wrap_sceKernelDcacheWritebackAll, "sceKernelDcacheWritebackAll", '?', "" },
	{ 0x3EE30821, &Wrap_sceKernelDcacheWritebackRange, "sceKernelDcacheWritebackRange", '?', "" },
	{ 0x34B9FA9E, &Wrap_sceKernelDcacheWritebackInvalidateRange, "sceKernelDcacheWritebackInvalidateRange", '?', "" },
	{ 0xB435DEC5, &Wrap_sceKernelDcacheWritebackInvalidateAll, "sceKernelDcacheWritebackInvalidateAll", '?', "" },
	{ 0xBFA98062, &Wrap_sceKernelDcacheInvalidateRange, "sceKernelDcacheInvalidateRange", '?', "" },
	{ 0x920F104A, &Wrap_sceKernelIcacheInvalidateAll, "sceKernelIcacheInvalidateAll", 'i', "xi" },
	{ 0xE860E75E, NULL, "sceKernelUtilsMt19937Init", '?', "" },
	{ 0x06FB8A63, NULL, "sceKernelUtilsMt19937UInt", '?', "" }
};

void Register_ThreadManForUser(void)
{
	RegisterHLEModule("ThreadManForUser", ARRAY_SIZE(ThreadManForUser), ThreadManForUser);
}

void Register_ThreadManForKernel(void)
{
	RegisterHLEModule("ThreadManForKernel", ARRAY_SIZE(ThreadManForKernel), ThreadManForKernel);
}

void Register_LoadExecForUser(void)
{
	RegisterHLEModule("LoadExecForUser", ARRAY_SIZE(LoadExecForUser), LoadExecForUser);
}

void Register_LoadExecForKernel(void)
{
	RegisterHLEModule("LoadExecForKernel", ARRAY_SIZE(LoadExecForKernel), LoadExecForKernel);
}

void Register_UtilsForKernel(void)
{
	RegisterHLEModule("UtilsForKernel", ARRAY_SIZE(UtilsForKernel), UtilsForKernel);
}

const char *KernelErrorToString(u32 err)
{
	switch (err)
	{
	case 0x00000000: return "ERROR_OK";
	case SCE_KERNEL_ERROR_BAD_ARGUMENT: return "BAD_ARGUMENT";
	case 0x80000020: return "ALREADY";
	case 0x80000021: return "BUSY";
	case 0x80000022: return "OUT_OF_MEMORY";
	case 0x80000023: return "PRIV_REQUIRED";
	case 0x80000100: return "INVALID_ID";
	case 0x80000101: return "INVALID_NAME";
	case 0x80000102: return "INVALID_INDEX";
	case 0x80000103: return "INVALID_POINTER";
	case 0x80000104: return "INVALID_SIZE";
	case 0x80000105: return "INVALID_FLAG";
	case 0x80000106: return "INVALID_COMMAND";
	case 0x80000107: return "INVALID_MODE";
	case 0x80000108: return "INVALID_FORMAT";
	case 0x800001FE: return "INVALID_VALUE";
	case 0x800001FF: return "INVALID_ARGUMENT";
	case 0x80000209: return "BAD_FILE";
	case 0x8000020D: return "ACCESS_ERROR";
	case 0x80010002: return "ERRNO_FILE_NOT_FOUND";
	case 0x80010005: return "ERRNO_IO_ERROR";
	case 0x80010007: return "ERRNO_ARG_LIST_TOO_LONG";
	case 0x80010009: return "ERRNO_INVALID_FILE_DESCRIPTOR";
	case 0x8001000B: return "ERRNO_RESOURCE_UNAVAILABLE";
	case 0x8001000C: return "ERRNO_NO_MEMORY";
	case 0x8001000D: return "ERRNO_NO_PERM";
	case 0x8001000E: return "ERRNO_FILE_INVALID_ADDR";
	case 0x80010010: return "ERRNO_DEVICE_BUSY";
	case 0x80010011: return "ERRNO_FILE_ALREADY_EXISTS";
	case 0x80010012: return "ERRNO_CROSS_DEV_LINK";
	case 0x80010013: return "ERRNO_DEVICE_NOT_FOUND";
	case 0x80010014: return "ERRNO_NOT_A_DIRECTORY";
	case 0x80010015: return "ERRNO_IS_DIRECTORY";
	case 0x80010016: return "ERRNO_INVALID_ARGUMENT";
	case 0x80010018: return "ERRNO_TOO_MANY_OPEN_SYSTEM_FILES";
	case 0x8001001B: return "ERRNO_FILE_IS_TOO_BIG";
	case 0x8001001C: return "ERRNO_DEVICE_NO_FREE_SPACE";
	case 0x8001001E: return "ERRNO_READ_ONLY";
	case 0x80010020: return "ERRNO_CLOSED";
	case 0x80010024: return "ERRNO_FILE_PATH_TOO_LONG";
	case 0x80010047: return "ERRNO_FILE_PROTOCOL";
	case 0x8001005A: return "ERRNO_DIRECTORY_IS_NOT_EMPTY";
	case 0x8001005C: return "ERRNO_TOO_MANY_SYMBOLIC_LINKS";
	case 0x80010062: return "ERRNO_FILE_ADDR_IN_USE";
	case 0x80010067: return "ERRNO_CONNECTION_ABORTED";
	case 0x80010068: return "ERRNO_CONNECTION_RESET";
	case 0x80010069: return "ERRNO_NO_FREE_BUF_SPACE";
	case 0x8001006E: return "ERRNO_FILE_TIMEOUT";
	case 0x80010077: return "ERRNO_IN_PROGRESS";
	case 0x80010078: return "ERRNO_ALREADY";
	case 0x8001007B: return "ERRNO_NO_MEDIA";
	case 0x8001007C: return "ERRNO_INVALID_MEDIUM";
	case 0x8001007D: return "ERRNO_ADDRESS_NOT_AVAILABLE";
	case 0x8001007F: return "ERRNO_IS_ALREADY_CONNECTED";
	case 0x80010080: return "ERRNO_NOT_CONNECTED";
	case 0x80010084: return "ERRNO_FILE_QUOTA_EXCEEDED";
	case 0x8001B000: return "ERRNO_FUNCTION_NOT_SUPPORTED";
	case 0x8001B001: return "ERRNO_ADDR_OUT_OF_MAIN_MEM";
	case 0x8001B002: return "ERRNO_INVALID_UNIT_NUM";
	case 0x8001B003: return "ERRNO_INVALID_FILE_SIZE";
	case 0x8001B004: return "ERRNO_INVALID_FLAG";
	case 0x80020001: return "ERROR";
	case 0x80020002: return "NOTIMP";
	case 0x80020032: return "ILLEGAL_EXPCODE";
	case 0x80020033: return "EXPHANDLER_NOUSE";
	case 0x80020034: return "EXPHANDLER_USED";
	case 0x80020035: return "SYCALLTABLE_NOUSED";
	case 0x80020036: return "SYCALLTABLE_USED";
	case 0x80020037: return "ILLEGAL_SYSCALLTABLE";
	case 0x80020038: return "ILLEGAL_PRIMARY_SYSCALL_NUMBER";
	case 0x80020039: return "PRIMARY_SYSCALL_NUMBER_INUSE";
	case 0x80020064: return "ILLEGAL_CONTEXT";
	case 0x80020065: return "ILLEGAL_INTRCODE";
	case 0x80020066: return "CPUDI";
	case 0x80020067: return "FOUND_HANDLER";
	case 0x80020068: return "NOTFOUND_HANDLER";
	case 0x80020069: return "ILLEGAL_INTRLEVEL";
	case 0x8002006a: return "ILLEGAL_ADDRESS";
	case 0x8002006b: return "ILLEGAL_INTRPARAM";
	case 0x8002006c: return "ILLEGAL_STACK_ADDRESS";
	case 0x8002006d: return "ALREADY_STACK_SET";
	case 0x80020096: return "NO_TIMER";
	case 0x80020097: return "ILLEGAL_TIMERID";
	case 0x80020098: return "ILLEGAL_SOURCE";
	case 0x80020099: return "ILLEGAL_PRESCALE";
	case 0x8002009a: return "TIMER_BUSY";
	case 0x8002009b: return "TIMER_NOT_SETUP";
	case 0x8002009c: return "TIMER_NOT_INUSE";
	case 0x800200a0: return "UNIT_USED";
	case 0x800200a1: return "UNIT_NOUSE";
	case 0x800200a2: return "NO_ROMDIR";
	case 0x800200c8: return "IDTYPE_EXIST";
	case 0x800200c9: return "IDTYPE_NOT_EXIST";
	case 0x800200ca: return "IDTYPE_NOT_EMPTY";
	case 0x800200cb: return "UNKNOWN_UID";
	case 0x800200cc: return "UNMATCH_UID_TYPE";
	case 0x800200cd: return "ID_NOT_EXIST";
	case 0x800200ce: return "NOT_FOUND_UIDFUNC";
	case 0x800200cf: return "UID_ALREADY_HOLDER";
	case 0x800200d0: return "UID_NOT_HOLDER";
	case 0x800200d1: return "ILLEGAL_PERM";
	case 0x800200d2: return "ILLEGAL_ARGUMENT";
	case 0x800200d3: return "ILLEGAL_ADDR";
	case 0x800200d4: return "OUT_OF_RANGE";
	case 0x800200d5: return "MEM_RANGE_OVERLAP";
	case 0x800200d6: return "ILLEGAL_PARTITION";
	case 0x800200d7: return "PARTITION_INUSE";
	case 0x800200d8: return "ILLEGAL_MEMBLOCKTYPE";
	case 0x800200d9: return "MEMBLOCK_ALLOC_FAILED";
	case 0x800200da: return "MEMBLOCK_RESIZE_LOCKED";
	case 0x800200db: return "MEMBLOCK_RESIZE_FAILED";
	case 0x800200dc: return "HEAPBLOCK_ALLOC_FAILED";
	case 0x800200dd: return "HEAP_ALLOC_FAILED";
	case 0x800200de: return "ILLEGAL_CHUNK_ID";
	case 0x800200df: return "NOCHUNK";
	case 0x800200e0: return "NO_FREECHUNK";
	case 0x800200e1: return "MEMBLOCK_FRAGMENTED";
	case 0x800200e2: return "MEMBLOCK_CANNOT_JOINT";
	case 0x800200e3: return "MEMBLOCK_CANNOT_SEPARATE";
	case 0x800200e4: return "ILLEGAL_ALIGNMENT_SIZE";
	case 0x800200e5: return "ILLEGAL_DEVKIT_VER";
	case 0x8002012c: return "LINKERR";
	case 0x8002012d: return "ILLEGAL_OBJECT";
	case 0x8002012e: return "UNKNOWN_MODULE";
	case 0x8002012f: return "NOFILE";
	case 0x80020130: return "FILEERR";
	case 0x80020131: return "MEMINUSE";
	case 0x80020132: return "PARTITION_MISMATCH";
	case 0x80020133: return "ALREADY_STARTED";
	case 0x80020134: return "NOT_STARTED";
	case 0x80020135: return "ALREADY_STOPPED";
	case 0x80020136: return "CAN_NOT_STOP";
	case 0x80020137: return "NOT_STOPPED";
	case 0x80020138: return "NOT_REMOVABLE";
	case 0x80020139: return "EXCLUSIVE_LOAD";
	case 0x8002013a: return "LIBRARY_NOT_YET_LINKED";
	case 0x8002013b: return "LIBRARY_FOUND";
	case 0x8002013c: return "LIBRARY_NOTFOUND";
	case 0x8002013d: return "ILLEGAL_LIBRARY";
	case 0x8002013e: return "LIBRARY_INUSE";
	case 0x8002013f: return "ALREADY_STOPPING";
	case 0x80020140: return "ILLEGAL_OFFSET";
	case 0x80020141: return "ILLEGAL_POSITION";
	case 0x80020142: return "ILLEGAL_ACCESS";
	case 0x80020143: return "MODULE_MGR_BUSY";
	case 0x80020144: return "ILLEGAL_FLAG";
	case 0x80020145: return "CANNOT_GET_MODULELIST";
	case 0x80020146: return "PROHIBIT_LOADMODULE_DEVICE";
	case 0x80020147: return "PROHIBIT_LOADEXEC_DEVICE";
	case 0x80020148: return "UNSUPPORTED_PRX_TYPE";
	case 0x80020149: return "ILLEGAL_PERM_CALL";
	case 0x8002014a: return "CANNOT_GET_MODULE_INFORMATION";
	case 0x8002014b: return "ILLEGAL_LOADEXEC_BUFFER";
	case 0x8002014c: return "ILLEGAL_LOADEXEC_FILENAME";
	case 0x8002014d: return "NO_EXIT_CALLBACK";
	case 0x8002014e: return "MEDIA_CHANGED";
	case 0x8002014f: return "CANNOT_USE_BETA_VER_MODULE";
	case 0x80020190: return "NO_MEMORY";
	case 0x80020191: return "ILLEGAL_ATTR";
	case 0x80020192: return "ILLEGAL_ENTRY";
	case 0x80020193: return "ILLEGAL_PRIORITY";
	case 0x80020194: return "ILLEGAL_STACK_SIZE";
	case 0x80020195: return "ILLEGAL_MODE";
	case 0x80020196: return "ILLEGAL_MASK";
	case 0x80020197: return "ILLEGAL_THID";
	case 0x80020198: return "UNKNOWN_THID";
	case 0x80020199: return "UNKNOWN_SEMID";
	case 0x8002019a: return "UNKNOWN_EVFID";
	case 0x8002019b: return "UNKNOWN_MBXID";
	case 0x8002019c: return "UNKNOWN_VPLID";
	case 0x8002019d: return "UNKNOWN_FPLID";
	case 0x8002019e: return "UNKNOWN_MPPID";
	case 0x8002019f: return "UNKNOWN_ALMID";
	case 0x800201a0: return "UNKNOWN_TEID";
	case 0x800201a1: return "UNKNOWN_CBID";
	case 0x800201a2: return "DORMANT";
	case 0x800201a3: return "SUSPEND";
	case 0x800201a4: return "NOT_DORMANT";
	case 0x800201a5: return "NOT_SUSPEND";
	case 0x800201a6: return "NOT_WAIT";
	case 0x800201a7: return "CAN_NOT_WAIT";
	case 0x800201a8: return "WAIT_TIMEOUT";
	case 0x800201a9: return "WAIT_CANCEL";
	case 0x800201aa: return "RELEASE_WAIT";
	case 0x800201ab: return "NOTIFY_CALLBACK";
	case 0x800201ac: return "THREAD_TERMINATED";
	case 0x800201ad: return "SEMA_ZERO";
	case 0x800201ae: return "SEMA_OVF";
	case 0x800201af: return "EVF_COND";
	case 0x800201b0: return "EVF_MULTI";
	case 0x800201b1: return "EVF_ILPAT";
	case 0x800201b2: return "MBOX_NOMSG";
	case 0x800201b3: return "MPP_FULL";
	case 0x800201b4: return "MPP_EMPTY";
	case 0x800201b5: return "WAIT_DELETE";
	case 0x800201b6: return "ILLEGAL_MEMBLOCK";
	case 0x800201b7: return "ILLEGAL_MEMSIZE";
	case 0x800201b8: return "ILLEGAL_SPADADDR";
	case 0x800201b9: return "SPAD_INUSE";
	case 0x800201ba: return "SPAD_NOT_INUSE";
	case 0x800201bb: return "ILLEGAL_TYPE";
	case 0x800201bc: return "ILLEGAL_SIZE";
	case 0x800201bd: return "ILLEGAL_COUNT";
	case 0x800201be: return "UNKNOWN_VTID";
	case 0x800201bf: return "ILLEGAL_VTID";
	case 0x800201c0: return "ILLEGAL_KTLSID";
	case 0x800201c1: return "KTLS_FULL";
	case 0x800201c2: return "KTLS_BUSY";
	case 0x800201c9: return "MESSAGEBOX_DUPLICATE_MESSAGE";
	case SCE_KERNEL_ERROR_UNKNOWN_TLSPL_ID: return "UNKNOWN_TLSPL_ID";
	case SCE_KERNEL_ERROR_TOO_MANY_TLSPL: return "TOO_MANY_TLSPL";
	case SCE_KERNEL_ERROR_TLSPL_IN_USE: return "TLSPL_IN_USE";
	case 0x80020258: return "PM_INVALID_PRIORITY";
	case 0x80020259: return "PM_INVALID_DEVNAME";
	case 0x8002025a: return "PM_UNKNOWN_DEVNAME";
	case 0x8002025b: return "PM_PMINFO_REGISTERED";
	case 0x8002025c: return "PM_PMINFO_UNREGISTERED";
	case 0x8002025d: return "PM_INVALID_MAJOR_STATE";
	case 0x8002025e: return "PM_INVALID_REQUEST";
	case 0x8002025f: return "PM_UNKNOWN_REQUEST";
	case 0x80020260: return "PM_INVALID_UNIT";
	case 0x80020261: return "PM_CANNOT_CANCEL";
	case 0x80020262: return "PM_INVALID_PMINFO";
	case 0x80020263: return "PM_INVALID_ARGUMENT";
	case 0x80020264: return "PM_ALREADY_TARGET_PWRSTATE";
	case 0x80020265: return "PM_CHANGE_PWRSTATE_FAILED";
	case 0x80020266: return "PM_CANNOT_CHANGE_DEVPWR_STATE";
	case 0x80020267: return "PM_NO_SUPPORT_DEVPWR_STATE";
	case 0x800202bc: return "DMAC_REQUEST_FAILED";
	case 0x800202bd: return "DMAC_REQUEST_DENIED";
	case 0x800202be: return "DMAC_OP_QUEUED";
	case 0x800202bf: return "DMAC_OP_NOT_QUEUED";
	case 0x800202c0: return "DMAC_OP_RUNNING";
	case 0x800202c1: return "DMAC_OP_NOT_ASSIGNED";
	case 0x800202c2: return "DMAC_OP_TIMEOUT";
	case 0x800202c3: return "DMAC_OP_FREED";
	case 0x800202c4: return "DMAC_OP_USED";
	case 0x800202c5: return "DMAC_OP_EMPTY";
	case 0x800202c6: return "DMAC_OP_ABORTED";
	case 0x800202c7: return "DMAC_OP_ERROR";
	case 0x800202c8: return "DMAC_CHANNEL_RESERVED";
	case 0x800202c9: return "DMAC_CHANNEL_EXCLUDED";
	case 0x800202ca: return "DMAC_PRIVILEGE_ADDRESS";
	case 0x800202cb: return "DMAC_NO_ENOUGHSPACE";
	case 0x800202cc: return "DMAC_CHANNEL_NOT_ASSIGNED";
	case 0x800202cd: return "DMAC_CHILD_OPERATION";
	case 0x800202ce: return "DMAC_TOO_MUCH_SIZE";
	case 0x800202cf: return "DMAC_INVALID_ARGUMENT";
	case 0x80020320: return "MFILE";
	case 0x80020321: return "NODEV";
	case 0x80020322: return "XDEV";
	case 0x80020323: return "BADF";
	case 0x80020324: return "INVAL";
	case 0x80020325: return "UNSUP";
	case 0x80020326: return "ALIAS_USED";
	case 0x80020327: return "CANNOT_MOUNT";
	case 0x80020328: return "DRIVER_DELETED";
	case 0x80020329: return "ASYNC_BUSY";
	case 0x8002032a: return "NOASYNC";
	case 0x8002032b: return "REGDEV";
	case 0x8002032c: return "NOCWD";
	case 0x8002032d: return "NAMETOOLONG";
	case 0x800203e8: return "NXIO";
	case 0x800203e9: return "IO";
	case 0x800203ea: return "NOMEM";
	case 0x800203eb: return "STDIO_NOT_OPENED";
	case 0x8002044c: return "CACHE_ALIGNMENT";
	case 0x8002044d: return "ERRORMAX";

 /* TODO: Change the above to use the enum. */

	case SCE_KERNEL_ERROR_POWER_VMEM_IN_USE: return "POWER_VMEM_IN_USE";

	case SCE_ERROR_NETPARAM_BAD_NETCONF:  return "NETPARAM_BAD_NETCONF";
	case SCE_ERROR_NETPARAM_BAD_PARAM:    return "NETPARAM_BAD_PARAM";
	case SCE_ERROR_MODULE_BAD_ID:         return "MODULE_BAD_ID";
	case SCE_ERROR_MODULE_ALREADY_LOADED: return "MODULE_ALREADY_LOADED";
	case SCE_ERROR_MODULE_NOT_LOADED:     return "MODULE_NOT_LOADED";
	case SCE_ERROR_AV_MODULE_BAD_ID:      return "AV_MODULE_BAD_ID";
	case SCE_ERROR_AV_MODULE_ALREADY_LOADED: return "AV_MODULE_ALREADY_LOADED";
	case SCE_ERROR_AV_MODULE_NOT_LOADED: return "AV_MODULE_NOT_LOADED";

	case SCE_ERROR_UTILITY_INVALID_STATUS:     return "UTILITY_INVALID_STATUS";
	case SCE_ERROR_UTILITY_INVALID_PARAM_SIZE: return "UTILITY_INVALID_PARAM_SIZE";
	case SCE_ERROR_UTILITY_WRONG_TYPE:         return "UTILITY_WRONG_TYPE";
	case SCE_ERROR_UTILITY_STRING_TOO_LONG:    return "UTILITY_STRING_TOO_LONG";
	case SCE_ERROR_UTILITY_INVALID_ADHOC_CHANNEL: return "UTILITY_INVALID_ADHOC_CHANNEL";
	case SCE_ERROR_UTILITY_INVALID_SYSTEM_PARAM_ID: return "UTILITY_INVALID_SYSTEM_PARAM_ID";

	case SCE_ERROR_UTILITY_MSGDIALOG_BADOPTION: return "UTILITY_MSGDIALOG_BADOPTION";
	case SCE_ERROR_UTILITY_MSGDIALOG_ERRORCODEINVALID: return "UTILITY_MSGDIALOG_ERRORCODEINVALID";

	case SCE_UTILITY_SAVEDATA_ERROR_TYPE: return "SAVEDATA_TYPE";
	case SCE_UTILITY_SAVEDATA_ERROR_LOAD_NO_MS: return "SAVEDATA_LOAD_NO_MS";
	case SCE_UTILITY_SAVEDATA_ERROR_LOAD_EJECT_MS: return "SAVEDATA_LOAD_EJECT_MS";
	case SCE_UTILITY_SAVEDATA_ERROR_LOAD_ACCESS_ERROR: return "SAVEDATA_LOAD_ACCESS_ERROR";
	case SCE_UTILITY_SAVEDATA_ERROR_LOAD_DATA_BROKEN: return "SAVEDATA_LOAD_DATA_BROKEN";
	case SCE_UTILITY_SAVEDATA_ERROR_LOAD_NO_DATA: return "SAVEDATA_LOAD_NO_DATA";
	case SCE_UTILITY_SAVEDATA_ERROR_LOAD_PARAM: return "SAVEDATA_LOAD_PARAM";
	case SCE_UTILITY_SAVEDATA_ERROR_LOAD_FILE_NOT_FOUND: return "SAVEDATA_LOAD_FILE_NOT_FOUND";
	case SCE_UTILITY_SAVEDATA_ERROR_LOAD_INTERNAL: return "SAVEDATA_LOAD_INTERNAL";
	case SCE_UTILITY_SAVEDATA_ERROR_RW_NO_MEMSTICK: return "SAVEDATA_RW_NO_MEMSTICK";
	case SCE_UTILITY_SAVEDATA_ERROR_RW_MEMSTICK_FULL: return "SAVEDATA_RW_MEMSTICK_FULL";
	case SCE_UTILITY_SAVEDATA_ERROR_RW_DATA_BROKEN: return "SAVEDATA_RW_DATA_BROKEN";
	case SCE_UTILITY_SAVEDATA_ERROR_RW_NO_DATA: return "SAVEDATA_RW_NO_DATA";
	case SCE_UTILITY_SAVEDATA_ERROR_RW_BAD_PARAMS: return "SAVEDATA_RW_BAD_PARAMS";
	case SCE_UTILITY_SAVEDATA_ERROR_RW_FILE_NOT_FOUND: return "SAVEDATA_RW_FILE_NOT_FOUND";
	case SCE_UTILITY_SAVEDATA_ERROR_RW_BAD_STATUS: return "SAVEDATA_RW_BAD_STATUS";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_NO_MS: return "SAVEDATA_SAVE_NO_MS";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_EJECT_MS: return "SAVEDATA_SAVE_EJECT_MS";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_MS_NOSPACE: return "SAVEDATA_SAVE_MS_NOSPACE";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_MS_PROTECTED: return "SAVEDATA_SAVE_MS_PROTECTED";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_ACCESS_ERROR: return "SAVEDATA_SAVE_ACCESS_ERROR";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_PARAM: return "SAVEDATA_SAVE_PARAM";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_NO_UMD: return "SAVEDATA_SAVE_NO_UMD";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_WRONG_UMD: return "SAVEDATA_SAVE_WRONG_UMD";
	case SCE_UTILITY_SAVEDATA_ERROR_SAVE_INTERNAL: return "SAVEDATA_SAVE_INTERNAL";
	case SCE_UTILITY_SAVEDATA_ERROR_DELETE_NO_MS: return "SAVEDATA_DELETE_NO_MS";
	case SCE_UTILITY_SAVEDATA_ERROR_DELETE_EJECT_MS: return "SAVEDATA_DELETE_EJECT_MS";
	case SCE_UTILITY_SAVEDATA_ERROR_DELETE_MS_PROTECTED: return "SAVEDATA_DELETE_MS_PROTECTED";
	case SCE_UTILITY_SAVEDATA_ERROR_DELETE_ACCESS_ERROR: return "SAVEDATA_DELETE_ACCESS_ERROR";
	case SCE_UTILITY_SAVEDATA_ERROR_DELETE_NO_DATA: return "SAVEDATA_DELETE_NO_DATA";
	case SCE_UTILITY_SAVEDATA_ERROR_DELETE_PARAM: return "SAVEDATA_DELETE_PARAM";
	case SCE_UTILITY_SAVEDATA_ERROR_DELETE_INTERNAL: return "SAVEDATA_DELETE_INTERNAL";
	case SCE_UTILITY_SAVEDATA_ERROR_SIZES_NO_MS: return "SAVEDATA_SIZES_NO_MS";
	case SCE_UTILITY_SAVEDATA_ERROR_SIZES_EJECT_MS: return "SAVEDATA_SIZES_EJECT_MS";
	case SCE_UTILITY_SAVEDATA_ERROR_SIZES_ACCESS_ERROR: return "SAVEDATA_SIZES_ACCESS_ERROR";
	case SCE_UTILITY_SAVEDATA_ERROR_SIZES_NO_DATA: return "SAVEDATA_SIZES_NO_DATA";
	case SCE_UTILITY_SAVEDATA_ERROR_SIZES_PARAM: return "SAVEDATA_SIZES_PARAM";
	case SCE_UTILITY_SAVEDATA_ERROR_SIZES_NO_UMD: return "SAVEDATA_SIZES_NO_UMD";
	case SCE_UTILITY_SAVEDATA_ERROR_SIZES_WRONG_UMD: return "SAVEDATA_SIZES_WRONG_UMD";
	case SCE_UTILITY_SAVEDATA_ERROR_SIZES_INTERNAL: return "SAVEDATA_SIZES_INTERNAL";

	case SCE_ERROR_UTILITY_GAMEDATA_MEMSTICK_REMOVED: return "UTILITY_GAMEDATA_MEMSTICK_REMOVED";
	case SCE_ERROR_UTILITY_GAMEDATA_MEMSTICK_WRITE_PROTECTED: return "UTILITY_GAMEDATA_MEMSTICK_WRITE_PROTECTED";
	case SCE_ERROR_UTILITY_GAMEDATA_INVALID_MODE: return "UTILITY_GAMEDATA_INVALID_MODE";

	case SCE_ERROR_AUDIO_CHANNEL_NOT_INIT: return "AUDIO_CHANNEL_NOT_INIT";
	case SCE_ERROR_AUDIO_CHANNEL_BUSY: return "AUDIO_CHANNEL_BUSY";
	case SCE_ERROR_AUDIO_INVALID_CHANNEL: return "AUDIO_INVALID_CHANNEL";
	case SCE_ERROR_AUDIO_PRIV_REQUIRED: return "AUDIO_PRIV_REQUIRED";
	case SCE_ERROR_AUDIO_NO_CHANNELS_AVAILABLE: return "AUDIO_NO_CHANNELS_AVAILABLE";
	case SCE_ERROR_AUDIO_OUTPUT_SAMPLE_DATA_SIZE_NOT_ALIGNED: return "AUDIO_OUTPUT_SAMPLE_DATA_SIZE_NOT_ALIGNED";
	case SCE_ERROR_AUDIO_INVALID_FORMAT: return "AUDIO_INVALID_FORMAT";
	case SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED: return "AUDIO_CHANNEL_NOT_RESERVED";
	case SCE_ERROR_AUDIO_NOT_OUTPUT: return "AUDIO_NOT_OUTPUT";
	case SCE_ERROR_AUDIO_INVALID_FREQUENCY: return "AUDIO_INVALID_FREQUENCY";
	case SCE_ERROR_AUDIO_INVALID_VOLUME: return "AUDIO_INVALID_VOLUME";
	case SCE_ERROR_AUDIO_CHANNEL_ALREADY_RESERVED: return "AUDIO_CHANNEL_ALREADY_RESERVED";

	case SCE_ERROR_USBMIC_INVALID_MAX_SAMPLES: return "USBMIC_INVALID_MAX_SAMPLES";
	case SCE_ERROR_USBMIC_INVALID_SAMPLERATE: return "USBMIC_INVALID_SAMPLERATE";
	case SCE_ERROR_USB_WAIT_TIMEOUT: return "USB_WAIT_TIMEOUT";
	case SCE_ERROR_UMD_NOT_READY: return "UMD_NOT_READY";

	case SCE_ERROR_MEMSTICK_DEVCTL_BAD_PARAMS: return "MEMSTICK_DEVCTL_BAD_PARAMS";
	case SCE_ERROR_MEMSTICK_DEVCTL_TOO_MANY_CALLBACKS: return "MEMSTICK_DEVCTL_TOO_MANY_CALLBACKS";

	case SCE_ERROR_PGD_INVALID_HEADER: return "PGD_INVALID_HEADER";

	case SCE_ERROR_ATRAC_API_FAIL: return "SCE_ERROR_ATRAC_API_FAIL";
	case SCE_ERROR_ATRAC_NO_ATRACID: return "SCE_ERROR_ATRAC_NO_ATRACID";
	case SCE_ERROR_ATRAC_INVALID_CODECTYPE: return "SCE_ERROR_ATRAC_INVALID_CODECTYPE";
	case SCE_ERROR_ATRAC_BAD_ATRACID: return "SCE_ERROR_ATRAC_BAD_ATRACID";
	case SCE_ERROR_ATRAC_UNKNOWN_FORMAT: return "SCE_ERROR_ATRAC_UNKNOWN_FORMAT";
	case SCE_ERROR_ATRAC_WRONG_CODECTYPE: return "SCE_ERROR_ATRAC_WRONG_CODECTYPE";
	case SCE_ERROR_ATRAC_BAD_CODEC_PARAMS: return "SCE_ERROR_ATRAC_BAD_CODEC_PARAMS";
	case SCE_ERROR_ATRAC_ALL_DATA_LOADED: return "SCE_ERROR_ATRAC_ALL_DATA_LOADED";
	case SCE_ERROR_ATRAC_NO_DATA: return "SCE_ERROR_ATRAC_NO_DATA";
	case SCE_ERROR_ATRAC_SIZE_TOO_SMALL: return "SCE_ERROR_ATRAC_SIZE_TOO_SMALL";
	case SCE_ERROR_ATRAC_SECOND_BUFFER_NEEDED: return "SCE_ERROR_ATRAC_SECOND_BUFFER_NEEDED";
	case SCE_ERROR_ATRAC_INCORRECT_READ_SIZE: return "SCE_ERROR_ATRAC_INCORRECT_READ_SIZE";
	case SCE_ERROR_ATRAC_BAD_SAMPLE: return "SCE_ERROR_ATRAC_BAD_SAMPLE";
	case SCE_ERROR_ATRAC_BAD_FIRST_RESET_SIZE: return "SCE_ERROR_ATRAC_BAD_FIRST_RESET_SIZE";
	case SCE_ERROR_ATRAC_BAD_SECOND_RESET_SIZE: return "SCE_ERROR_ATRAC_BAD_SECOND_RESET_SIZE";
	case SCE_ERROR_ATRAC_ADD_DATA_IS_TOO_BIG: return "SCE_ERROR_ATRAC_ADD_DATA_IS_TOO_BIG";
	case SCE_ERROR_ATRAC_NOT_MONO: return "SCE_ERROR_ATRAC_NOT_MONO";
	case SCE_ERROR_ATRAC_NO_LOOP_INFORMATION: return "SCE_ERROR_ATRAC_NO_LOOP_INFORMATION";
	case SCE_ERROR_ATRAC_SECOND_BUFFER_NOT_NEEDED: return "SCE_ERROR_ATRAC_SECOND_BUFFER_NOT_NEEDED";
	case SCE_ERROR_ATRAC_BUFFER_IS_EMPTY: return "SCE_ERROR_ATRAC_BUFFER_IS_EMPTY";
	case SCE_ERROR_ATRAC_ALL_DATA_DECODED: return "SCE_ERROR_ATRAC_ALL_DATA_DECODED";
	case SCE_ERROR_ATRAC_IS_LOW_LEVEL: return "SCE_ERROR_ATRAC_IS_LOW_LEVEL";
	case SCE_ERROR_ATRAC_IS_FOR_SCESAS: return "SCE_ERROR_ATRAC_IS_FOR_SCESAS";
	case SCE_ERROR_ATRAC_AA3_INVALID_DATA: return "SCE_ERROR_ATRAC_AA3_INVALID_DATA";
	case SCE_ERROR_ATRAC_AA3_SIZE_TOO_SMALL: return "SCE_ERROR_ATRAC_AA3_SIZE_TOO_SMALL";
	case SCE_ERROR_ATRAC_AA3_BAD_CODEC_PARAMS: return "SCE_ERROR_ATRAC_AA3_BAD_CODEC_PARAMS";
	case SCE_ERROR_ATRAC_BAD_ALIGNMENT: return "SCE_ERROR_ATRAC_BAD_ALIGNMENT";

	case SCE_MPEG_ERROR_BAD_VERSION: return "SCE_MPEG_ERROR_BAD_VERSION";
	case SCE_MPEG_ERROR_NO_MEMORY: return "SCE_MPEG_ERROR_NO_MEMORY";
	case SCE_MPEG_ERROR_INVALID_ADDR: return "SCE_MPEG_ERROR_INVALID_ADDR";
	case SCE_MPEG_ERROR_INVALID_VALUE: return "SCE_MPEG_ERROR_INVALID_VALUE";
	case SCE_MPEG_ERROR_NO_DATA: return "SCE_MPEG_ERROR_NO_DATA";
	case SCE_MPEG_ERROR_ALREADY_INIT: return "SCE_MPEG_ERROR_ALREADY_INIT";
	case SCE_MPEG_ERROR_NOT_YET_INIT: return "SCE_MPEG_ERROR_NOT_YET_INIT";
	case SCE_MPEG_ERROR_AVC_INVALID_VALUE: return "SCE_MPEG_ERROR_AVC_INVALID_VALUE";
	case SCE_MPEG_ERROR_AVC_DECODE_FATAL: return "SCE_MPEG_ERROR_AVC_DECODE_FATAL";

	case SCE_PSMF_ERROR_NOT_INITIALIZED: return "SCE_PSMF_ERROR_NOT_INITIALIZED";
	case SCE_PSMF_ERROR_BAD_VERSION: return "SCE_PSMF_ERROR_BAD_VERSION";
	case SCE_PSMF_ERROR_NOT_FOUND: return "SCE_PSMF_ERROR_NOT_FOUND";
	case SCE_PSMF_ERROR_INVALID_ID: return "SCE_PSMF_ERROR_INVALID_ID";
	case SCE_PSMF_ERROR_INVALID_VALUE: return "SCE_PSMF_ERROR_INVALID_VALUE";
	case SCE_PSMF_ERROR_INVALID_TIMESTAMP: return "SCE_PSMF_ERROR_INVALID_TIMESTAMP";
	case SCE_PSMF_ERROR_INVALID_PSMF: return "SCE_PSMF_ERROR_INVALID_PSMF";

	case SCE_PSMFPLAYER_ERROR_INVALID_STATUS: return "SCE_PSMFPLAYER_ERROR_INVALID_STATUS";
	case SCE_PSMFPLAYER_ERROR_INVALID_STREAM: return "SCE_PSMFPLAYER_ERROR_INVALID_STREAM";
	case SCE_PSMFPLAYER_ERROR_BUFFER_SIZE: return "SCE_PSMFPLAYER_ERROR_BUFFER_SIZE";
	case SCE_PSMFPLAYER_ERROR_INVALID_CONFIG: return "SCE_PSMFPLAYER_ERROR_INVALID_CONFIG";
	case SCE_PSMFPLAYER_ERROR_INVALID_PARAM: return "SCE_PSMFPLAYER_ERROR_INVALID_PARAM";
	case SCE_PSMFPLAYER_ERROR_NO_MORE_DATA: return "SCE_PSMFPLAYER_ERROR_NO_MORE_DATA";

	case SCE_FONT_ERROR_OUT_OF_MEMORY: return "SCE_FONT_ERROR_OUT_OF_MEMORY";
	case SCE_FONT_ERROR_INVALID_LIBID: return "SCE_FONT_ERROR_INVALID_LIBID";
	case SCE_FONT_ERROR_INVALID_PARAMETER: return "SCE_FONT_ERROR_INVALID_PARAMETER";
	case SCE_FONT_ERROR_HANDLER_OPEN_FAILED: return "SCE_FONT_ERROR_HANDLER_OPEN_FAILED";
	case SCE_FONT_ERROR_TOO_MANY_OPEN_FONTS: return "SCE_FONT_ERROR_TOO_MANY_OPEN_FONTS";
	case SCE_FONT_ERROR_INVALID_FONT_DATA: return "SCE_FONT_ERROR_INVALID_FONT_DATA";

	case SCE_MUTEX_ERROR_NO_SUCH_MUTEX: return "SCE_MUTEX_ERROR_NO_SUCH_MUTEX";
	case SCE_MUTEX_ERROR_TRYLOCK_FAILED: return "SCE_MUTEX_ERROR_TRYLOCK_FAILED";
	case SCE_MUTEX_ERROR_NOT_LOCKED: return "SCE_MUTEX_ERROR_NOT_LOCKED";
	case SCE_MUTEX_ERROR_LOCK_OVERFLOW: return "SCE_MUTEX_ERROR_LOCK_OVERFLOW";
	case SCE_MUTEX_ERROR_UNLOCK_UNDERFLOW: return "SCE_MUTEX_ERROR_UNLOCK_UNDERFLOW";
	case SCE_MUTEX_ERROR_ALREADY_LOCKED: return "SCE_MUTEX_ERROR_ALREADY_LOCKED";

	case SCE_LWMUTEX_ERROR_NO_SUCH_LWMUTEX: return "SCE_LWMUTEX_ERROR_NO_SUCH_LWMUTEX";
	case SCE_LWMUTEX_ERROR_TRYLOCK_FAILED: return "SCE_LWMUTEX_ERROR_TRYLOCK_FAILED";
	case SCE_LWMUTEX_ERROR_NOT_LOCKED: return "SCE_LWMUTEX_ERROR_NOT_LOCKED";
	case SCE_LWMUTEX_ERROR_LOCK_OVERFLOW: return "SCE_LWMUTEX_ERROR_LOCK_OVERFLOW";
	case SCE_LWMUTEX_ERROR_UNLOCK_UNDERFLOW: return "SCE_LWMUTEX_ERROR_UNLOCK_UNDERFLOW";
	case SCE_LWMUTEX_ERROR_ALREADY_LOCKED: return "SCE_LWMUTEX_ERROR_ALREADY_LOCKED";

	case SCE_SSL_ERROR_NOT_INIT: return "SCE_SSL_ERROR_NOT_INIT";
	case SCE_SSL_ERROR_ALREADY_INIT: return "SCE_SSL_ERROR_ALREADY_INIT";
	case SCE_SSL_ERROR_OUT_OF_MEMORY: return "SCE_SSL_ERROR_OUT_OF_MEMORY";
	case SCE_SSL_ERROR_INVALID_PARAMETER: return "SCE_SSL_ERROR_INVALID_PARAMETER";

	case SCE_SAS_ERROR_INVALID_GRAIN: return "SCE_SAS_ERROR_INVALID_GRAIN";
	case SCE_SAS_ERROR_INVALID_MAX_VOICES: return "SCE_SAS_ERROR_INVALID_MAX_VOICES";
	case SCE_SAS_ERROR_INVALID_OUTPUT_MODE: return "SCE_SAS_ERROR_INVALID_OUTPUT_MODE";
	case SCE_SAS_ERROR_INVALID_SAMPLE_RATE: return "SCE_SAS_ERROR_INVALID_SAMPLE_RATE";
	case SCE_SAS_ERROR_BAD_ADDRESS: return "SCE_SAS_ERROR_BAD_ADDRESS";
	case SCE_SAS_ERROR_INVALID_VOICE: return "SCE_SAS_ERROR_INVALID_VOICE";
	case SCE_SAS_ERROR_INVALID_NOISE_FREQ: return "SCE_SAS_ERROR_INVALID_NOISE_FREQ";
	case SCE_SAS_ERROR_INVALID_PITCH: return "SCE_SAS_ERROR_INVALID_PITCH";
	case SCE_SAS_ERROR_INVALID_ADSR_CURVE_MODE: return "SCE_SAS_ERROR_INVALID_ADSR_CURVE_MODE";
	case SCE_SAS_ERROR_INVALID_PARAMETER: return "SCE_SAS_ERROR_INVALID_PARAMETER";
	case SCE_SAS_ERROR_INVALID_LOOP_POS: return "SCE_SAS_ERROR_INVALID_LOOP_POS";
	case SCE_SAS_ERROR_VOICE_PAUSED: return "SCE_SAS_ERROR_VOICE_PAUSED";
	case SCE_SAS_ERROR_INVALID_VOLUME: return "SCE_SAS_ERROR_INVALID_VOLUME";
	case SCE_SAS_ERROR_INVALID_ADSR_RATE: return "SCE_SAS_ERROR_INVALID_ADSR_RATE";
	case SCE_SAS_ERROR_INVALID_PCM_SIZE: return "SCE_SAS_ERROR_INVALID_PCM_SIZE";
	case SCE_SAS_ERROR_REV_INVALID_TYPE: return "SCE_SAS_ERROR_REV_INVALID_TYPE";
	case SCE_SAS_ERROR_REV_INVALID_FEEDBACK: return "SCE_SAS_ERROR_REV_INVALID_FEEDBACK";
	case SCE_SAS_ERROR_REV_INVALID_DELAY: return "SCE_SAS_ERROR_REV_INVALID_DELAY";
	case SCE_SAS_ERROR_REV_INVALID_VOLUME: return "SCE_SAS_ERROR_REV_INVALID_VOLUME";
	case SCE_SAS_ERROR_BUSY: return "SCE_SAS_ERROR_BUSY";
	case SCE_SAS_ERROR_ATRAC3_ALREADY_SET: return "SCE_SAS_ERROR_ATRAC3_ALREADY_SET";
	case SCE_SAS_ERROR_ATRAC3_NOT_SET: return "SCE_SAS_ERROR_ATRAC3_NOT_SET";
	case SCE_SAS_ERROR_NOT_INIT: return "SCE_SAS_ERROR_NOT_INIT";

	case SCE_AVCODEC_ERROR_INVALID_DATA: return "SCE_AVCODEC_ERROR_INVALID_DATA";

	case SCE_REG_ERROR_MALLOC_FAILURE: return "SCE_REG_ERROR_MALLOC_FAILURE";
	case SCE_REG_ERROR_CATEGORY_NOT_FOUND: return "SCE_REG_ERROR_CATEGORY_NOT_FOUND";
	case SCE_REG_ERROR_REGISTRY_NOT_FOUND: return "SCE_REG_ERROR_REGISTRY_NOT_FOUND";
	case SCE_REG_ERROR_INVALID_PATH: return "SCE_REG_ERROR_INVALID_PATH";
	case SCE_REG_ERROR_INVALID_NAME: return "SCE_REG_ERROR_INVALID_NAME";
	case SCE_REG_ERROR_PERMISSION_FAILURE: return "SCE_REG_ERROR_PERMISSION_FAILURE";

	case SCE_MP3_ERROR_INVALID_HANDLE: return "SCE_MP3_ERROR_INVALID_HANDLE";
	case SCE_MP3_ERROR_UNRESERVED_HANDLE: return "SCE_MP3_ERROR_UNRESERVED_HANDLE";
	case SCE_MP3_ERROR_NOT_YET_INIT_HANDLE: return "SCE_MP3_ERROR_NOT_YET_INIT_HANDLE";
	case SCE_MP3_ERROR_NO_RESOURCE_AVAIL: return "SCE_MP3_ERROR_NO_RESOURCE_AVAIL";
	case SCE_MP3_ERROR_BAD_SAMPLE_RATE: return "SCE_MP3_ERROR_BAD_SAMPLE_RATE";
	case SCE_MP3_ERROR_BAD_RESET_FRAME: return "SCE_MP3_ERROR_BAD_RESET_FRAME";
	case SCE_MP3_ERROR_BAD_ADDR: return "SCE_MP3_ERROR_BAD_ADDR";
	case SCE_MP3_ERROR_BAD_SIZE: return "SCE_MP3_ERROR_BAD_SIZE";

	case SCE_NET_INET_ERROR_ALREADY_INITIALIZED: return "SCE_NET_INET_ERROR_ALREADY_INITIALIZED";

	case SCE_NET_RESOLVER_ERROR_NOT_TERMINATED: return "SCE_NET_RESOLVER_ERROR_NOT_TERMINATED";
	case SCE_NET_RESOLVER_ERROR_NO_DNS_SERVER: return "SCE_NET_RESOLVER_ERROR_NO_DNS_SERVER";
	case SCE_NET_RESOLVER_ERROR_INVALID_PTR: return "SCE_NET_RESOLVER_ERROR_INVALID_PTR";
	case SCE_NET_RESOLVER_ERROR_INVALID_BUFLEN: return "SCE_NET_RESOLVER_ERROR_INVALID_BUFLEN";
	case SCE_NET_RESOLVER_ERROR_INVALID_ID: return "SCE_NET_RESOLVER_ERROR_INVALID_ID";
	case SCE_NET_RESOLVER_ERROR_ID_MAX: return "SCE_NET_RESOLVER_ERROR_ID_MAX";
	case SCE_NET_RESOLVER_ERROR_NO_MEM: return "SCE_NET_RESOLVER_ERROR_NO_MEM";
	case SCE_NET_RESOLVER_ERROR_BAD_ID: return "SCE_NET_RESOLVER_ERROR_BAD_ID";
	case SCE_NET_RESOLVER_ERROR_CTX_BUSY: return "SCE_NET_RESOLVER_ERROR_CTX_BUSY";
	case SCE_NET_RESOLVER_ERROR_ALREADY_STOPPED: return "SCE_NET_RESOLVER_ERROR_ALREADY_STOPPED";
	case SCE_NET_RESOLVER_ERROR_NOT_SUPPORTED: return "SCE_NET_RESOLVER_ERROR_NOT_SUPPORTED";
	case SCE_NET_RESOLVER_ERROR_BUF_NO_SPACE: return "SCE_NET_RESOLVER_ERROR_BUF_NO_SPACE";
	case SCE_NET_RESOLVER_ERROR_INVALID_PACKET: return "SCE_NET_RESOLVER_ERROR_INVALID_PACKET";
	case SCE_NET_RESOLVER_ERROR_STOPPED: return "SCE_NET_RESOLVER_ERROR_STOPPED";
	case SCE_NET_RESOLVER_ERROR_SOCKET: return "SCE_NET_RESOLVER_ERROR_SOCKET";
	case SCE_NET_RESOLVER_ERROR_TIMEOUT: return "SCE_NET_RESOLVER_ERROR_TIMEOUT";
	case SCE_NET_RESOLVER_ERROR_NO_RECORD: return "SCE_NET_RESOLVER_ERROR_NO_RECORD";
	case SCE_NET_RESOLVER_ERROR_RES_PACKET_FORMAT: return "SCE_NET_RESOLVER_ERROR_RES_PACKET_FORMAT";
	case SCE_NET_RESOLVER_ERROR_RES_SERVER_FAILURE: return "SCE_NET_RESOLVER_ERROR_RES_SERVER_FAILURE";
	case SCE_NET_RESOLVER_ERROR_INVALID_HOST: return "SCE_NET_RESOLVER_ERROR_INVALID_HOST";
	case SCE_NET_RESOLVER_ERROR_RES_NOT_IMPLEMENTED: return "SCE_NET_RESOLVER_ERROR_RES_NOT_IMPLEMENTED";
	case SCE_NET_RESOLVER_ERROR_RES_SERVER_REFUSED: return "SCE_NET_RESOLVER_ERROR_RES_SERVER_REFUSED";
	case SCE_NET_RESOLVER_ERROR_INTERNAL: return "SCE_NET_RESOLVER_ERROR_INTERNAL";

	case SCE_NET_APCTL_ERROR_ALREADY_INITIALIZED: return "SCE_NET_APCTL_ERROR_ALREADY_INITIALIZED";
	case SCE_NET_APCTL_ERROR_INVALID_CODE: return "SCE_NET_APCTL_ERROR_INVALID_CODE";
	case SCE_NET_APCTL_ERROR_INVALID_IP: return "SCE_NET_APCTL_ERROR_INVALID_IP";
	case SCE_NET_APCTL_ERROR_NOT_DISCONNECTED: return "SCE_NET_APCTL_ERROR_NOT_DISCONNECTED";
	case SCE_NET_APCTL_ERROR_NOT_IN_BSS: return "SCE_NET_APCTL_ERROR_NOT_IN_BSS";
	case SCE_NET_APCTL_ERROR_WLAN_SWITCH_OFF: return "SCE_NET_APCTL_ERROR_WLAN_SWITCH_OFF";
	case SCE_NET_APCTL_ERROR_WLAN_BEACON_LOST: return "SCE_NET_APCTL_ERROR_WLAN_BEACON_LOST";
	case SCE_NET_APCTL_ERROR_WLAN_DISASSOCIATION: return "SCE_NET_APCTL_ERROR_WLAN_DISASSOCIATION";
	case SCE_NET_APCTL_ERROR_INVALID_ID: return "SCE_NET_APCTL_ERROR_INVALID_ID";
	case SCE_NET_APCTL_ERROR_WLAN_SUSPENDED: return "SCE_NET_APCTL_ERROR_WLAN_SUSPENDED";
	case SCE_NET_APCTL_ERROR_TIMEOUT: return "SCE_NET_APCTL_ERROR_TIMEOUT";

 /* pspnet_adhoc_auth */
	case SCE_NET_ADHOC_ERROR_AUTH_ALREADY_INITIALIZED: return "SCE_NET_ADHOC_ERROR_AUTH_ALREADY_INITIALIZED";

 /* pspnet_adhoc */
	case SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID: return "SCE_NET_ADHOC_ERROR_INVALID_SOCKET_ID";
	case SCE_NET_ADHOC_ERROR_INVALID_ADDR: return "SCE_NET_ADHOC_ERROR_INVALID_ADDR";
	case SCE_NET_ADHOC_ERROR_INVALID_PORT: return "SCE_NET_ADHOC_ERROR_INVALID_PORT";
	case SCE_NET_ADHOC_ERROR_INVALID_BUFLEN: return "SCE_NET_ADHOC_ERROR_INVALID_BUFLEN";
	case SCE_NET_ADHOC_ERROR_INVALID_DATALEN: return "SCE_NET_ADHOC_ERROR_INVALID_DATALEN";
	case SCE_NET_ADHOC_ERROR_NOT_ENOUGH_SPACE: return "SCE_NET_ADHOC_ERROR_NOT_ENOUGH_SPACE";
	case SCE_NET_ADHOC_ERROR_SOCKET_DELETED: return "SCE_NET_ADHOC_ERROR_SOCKET_DELETED";
	case SCE_NET_ADHOC_ERROR_SOCKET_ALERTED: return "SCE_NET_ADHOC_ERROR_SOCKET_ALERTED";
	case SCE_NET_ADHOC_ERROR_WOULD_BLOCK: return "SCE_NET_ADHOC_ERROR_WOULD_BLOCK";
	case SCE_NET_ADHOC_ERROR_PORT_IN_USE: return "SCE_NET_ADHOC_ERROR_PORT_IN_USE";
	case SCE_NET_ADHOC_ERROR_NOT_CONNECTED: return "SCE_NET_ADHOC_ERROR_NOT_CONNECTED";
	case SCE_NET_ADHOC_ERROR_DISCONNECTED: return "SCE_NET_ADHOC_ERROR_DISCONNECTED";
	case SCE_NET_ADHOC_ERROR_NOT_OPENED: return "SCE_NET_ADHOC_ERROR_NOT_OPENED";
	case SCE_NET_ADHOC_ERROR_NOT_LISTENED: return "SCE_NET_ADHOC_ERROR_NOT_LISTENED";
	case SCE_NET_ADHOC_ERROR_SOCKET_ID_NOT_AVAIL: return "SCE_NET_ADHOC_ERROR_SOCKET_ID_NOT_AVAIL";
	case SCE_NET_ADHOC_ERROR_PORT_NOT_AVAIL: return "SCE_NET_ADHOC_ERROR_PORT_NOT_AVAIL";
	case SCE_NET_ADHOC_ERROR_INVALID_ARG: return "SCE_NET_ADHOC_ERROR_INVALID_ARG";
	case SCE_NET_ADHOC_ERROR_NOT_INITIALIZED: return "SCE_NET_ADHOC_ERROR_NOT_INITIALIZED";
	case SCE_NET_ADHOC_ERROR_ALREADY_INITIALIZED: return "SCE_NET_ADHOC_ERROR_ALREADY_INITIALIZED";
	case SCE_NET_ADHOC_ERROR_BUSY: return "SCE_NET_ADHOC_ERROR_BUSY";
	case SCE_NET_ADHOC_ERROR_TIMEOUT: return "SCE_NET_ADHOC_ERROR_TIMEOUT";
	case SCE_NET_ADHOC_ERROR_NO_ENTRY: return "SCE_NET_ADHOC_ERROR_NO_ENTRY";
	case SCE_NET_ADHOC_ERROR_EXCEPTION_EVENT: return "SCE_NET_ADHOC_ERROR_EXCEPTION_EVENT";
	case SCE_NET_ADHOC_ERROR_CONNECTION_REFUSED: return "SCE_NET_ADHOC_ERROR_CONNECTION_REFUSED";
	case SCE_NET_ADHOC_ERROR_THREAD_ABORTED: return "SCE_NET_ADHOC_ERROR_THREAD_ABORTED";
	case SCE_NET_ADHOC_ERROR_ALREADY_CREATED: return "SCE_NET_ADHOC_ERROR_ALREADY_CREATED";
	case SCE_NET_ADHOC_ERROR_NOT_IN_GAMEMODE: return "SCE_NET_ADHOC_ERROR_NOT_IN_GAMEMODE";
	case SCE_NET_ADHOC_ERROR_NOT_CREATED: return "SCE_NET_ADHOC_ERROR_NOT_CREATED";

 /* pspnet_adhoc_matching */
	case SCE_NET_ADHOC_MATCHING_ERROR_INVALID_MODE: return "SCE_NET_ADHOC_MATCHING_ERROR_INVALID_MODE";
	case SCE_NET_ADHOC_MATCHING_ERROR_INVALID_PORT: return "SCE_NET_ADHOC_MATCHING_ERROR_INVALID_PORT";
	case SCE_NET_ADHOC_MATCHING_ERROR_INVALID_MAXNUM: return "SCE_NET_ADHOC_MATCHING_ERROR_INVALID_MAXNUM";
	case SCE_NET_ADHOC_MATCHING_ERROR_RXBUF_TOO_SHORT: return "SCE_NET_ADHOC_MATCHING_ERROR_RXBUF_TOO_SHORT";
	case SCE_NET_ADHOC_MATCHING_ERROR_INVALID_OPTLEN: return "SCE_NET_ADHOC_MATCHING_ERROR_INVALID_OPTLEN";
	case SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG: return "SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ARG";
	case SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ID: return "SCE_NET_ADHOC_MATCHING_ERROR_INVALID_ID";
	case SCE_NET_ADHOC_MATCHING_ERROR_ID_NOT_AVAIL: return "SCE_NET_ADHOC_MATCHING_ERROR_ID_NOT_AVAIL";
	case SCE_NET_ADHOC_MATCHING_ERROR_NO_SPACE: return "SCE_NET_ADHOC_MATCHING_ERROR_NO_SPACE";
	case SCE_NET_ADHOC_MATCHING_ERROR_IS_RUNNING: return "SCE_NET_ADHOC_MATCHING_ERROR_IS_RUNNING";
	case SCE_NET_ADHOC_MATCHING_ERROR_NOT_RUNNING: return "SCE_NET_ADHOC_MATCHING_ERROR_NOT_RUNNING";
	case SCE_NET_ADHOC_MATCHING_ERROR_UNKNOWN_TARGET: return "SCE_NET_ADHOC_MATCHING_ERROR_UNKNOWN_TARGET";
	case SCE_NET_ADHOC_MATCHING_ERROR_TARGET_NOT_READY: return "SCE_NET_ADHOC_MATCHING_ERROR_TARGET_NOT_READY";
	case SCE_NET_ADHOC_MATCHING_ERROR_EXCEED_MAXNUM: return "SCE_NET_ADHOC_MATCHING_ERROR_EXCEED_MAXNUM";
	case SCE_NET_ADHOC_MATCHING_ERROR_REQUEST_IN_PROGRESS: return "SCE_NET_ADHOC_MATCHING_ERROR_REQUEST_IN_PROGRESS";
	case SCE_NET_ADHOC_MATCHING_ERROR_ALREADY_ESTABLISHED: return "SCE_NET_ADHOC_MATCHING_ERROR_ALREADY_ESTABLISHED";
	case SCE_NET_ADHOC_MATCHING_ERROR_BUSY: return "SCE_NET_ADHOC_MATCHING_ERROR_BUSY";
	case SCE_NET_ADHOC_MATCHING_ERROR_ALREADY_INITIALIZED: return "SCE_NET_ADHOC_MATCHING_ERROR_ALREADY_INITIALIZED";
	case SCE_NET_ADHOC_MATCHING_ERROR_NOT_INITIALIZED: return "SCE_NET_ADHOC_MATCHING_ERROR_NOT_INITIALIZED";
	case SCE_NET_ADHOC_MATCHING_ERROR_PORT_IN_USE: return "SCE_NET_ADHOC_MATCHING_ERROR_PORT_IN_USE";
	case SCE_NET_ADHOC_MATCHING_ERROR_STACKSIZE_TOO_SHORT: return "SCE_NET_ADHOC_MATCHING_ERROR_STACKSIZE_TOO_SHORT";
	case SCE_NET_ADHOC_MATCHING_ERROR_INVALID_DATALEN: return "SCE_NET_ADHOC_MATCHING_ERROR_INVALID_DATALEN";
	case SCE_NET_ADHOC_MATCHING_ERROR_NOT_ESTABLISHED: return "SCE_NET_ADHOC_MATCHING_ERROR_NOT_ESTABLISHED";
	case SCE_NET_ADHOC_MATCHING_ERROR_DATA_BUSY: return "SCE_NET_ADHOC_MATCHING_ERROR_DATA_BUSY";

 /* pspnet_adhocctl */
	case SCE_NET_ADHOCCTL_ERROR_NOT_LEFT_IBSS: return "SCE_NET_ADHOCCTL_ERROR_NOT_LEFT_IBSS";
	case SCE_NET_ADHOCCTL_ERROR_ALREADY_CONNECTED: return "SCE_NET_ADHOCCTL_ERROR_ALREADY_CONNECTED";
	case SCE_NET_ADHOCCTL_ERROR_WLAN_SWITCH_OFF: return "SCE_NET_ADHOCCTL_ERROR_WLAN_SWITCH_OFF";
	case SCE_NET_ADHOCCTL_ERROR_INVALID_ARG: return "SCE_NET_ADHOCCTL_ERROR_INVALID_ARG";
	case SCE_NET_ADHOCCTL_ERROR_TIMEOUT: return "SCE_NET_ADHOCCTL_ERROR_TIMEOUT";
	case SCE_NET_ADHOCCTL_ERROR_ID_NOT_FOUND: return "SCE_NET_ADHOCCTL_ERROR_ID_NOT_FOUND";
	case SCE_NET_ADHOCCTL_ERROR_ALREADY_INITIALIZED: return "SCE_NET_ADHOCCTL_ERROR_ALREADY_INITIALIZED";
	case SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED: return "SCE_NET_ADHOCCTL_ERROR_NOT_INITIALIZED";
	case SCE_NET_ADHOCCTL_ERROR_DISCONNECTED: return "SCE_NET_ADHOCCTL_ERROR_DISCONNECTED";
	case SCE_NET_ADHOCCTL_ERROR_NO_SCAN_INFO: return "SCE_NET_ADHOCCTL_ERROR_NO_SCAN_INFO";
	case SCE_NET_ADHOCCTL_ERROR_INVALID_IBSS: return "SCE_NET_ADHOCCTL_ERROR_INVALID_IBSS";
	case SCE_NET_ADHOCCTL_ERROR_NOT_ENTER_GAMEMODE: return "SCE_NET_ADHOCCTL_ERROR_NOT_ENTER_GAMEMODE";
	case SCE_NET_ADHOCCTL_ERROR_CHANNEL_NOT_AVAILABLE: return "SCE_NET_ADHOCCTL_ERROR_CHANNEL_NOT_AVAILABLE";
	case SCE_NET_ADHOCCTL_ERROR_WLAN_BEACON_LOST: return "SCE_NET_ADHOCCTL_ERROR_WLAN_BEACON_LOST";
	case SCE_NET_ADHOCCTL_ERROR_WLAN_SUSPENDED: return "SCE_NET_ADHOCCTL_ERROR_WLAN_SUSPENDED";
	case SCE_NET_ADHOCCTL_ERROR_BUSY: return "SCE_NET_ADHOCCTL_ERROR_BUSY";
	case SCE_NET_ADHOCCTL_ERROR_CHANNEL_NOT_MATCH: return "SCE_NET_ADHOCCTL_ERROR_CHANNEL_NOT_MATCH";
	case SCE_NET_ADHOCCTL_ERROR_TOO_MANY_HANDLERS: return "SCE_NET_ADHOCCTL_ERROR_TOO_MANY_HANDLERS";
	case SCE_NET_ADHOCCTL_ERROR_STACKSIZE_TOO_SHORT: return "SCE_NET_ADHOCCTL_ERROR_STACKSIZE_TOO_SHORT";

 /* NPDRM */
	case SCE_NPDRM_ERROR_NO_K_LICENSEE_SET: return "SCE_NPDRM_ERROR_NO_K_LICENSEE_SET";
	case SCE_NPDRM_ERROR_INVALID_FILE: return "SCE_NPDRM_ERROR_INVALID_FILE";

	default:
		return NULL;
	}
}
