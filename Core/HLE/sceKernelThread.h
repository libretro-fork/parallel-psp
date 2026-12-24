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

#pragma once

#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelObject.h"
#include "Core/HLE/KernelThreadC.h"

/* There's a good description of the thread scheduling rules in:
 * http://code.google.com/p/jpcsp/source/browse/trunk/src/jpcsp/HLE/modules150/ThreadManForUser.java */

#define PSP_THREAD_ATTR_KERNEL       0x00001000u
#define PSP_THREAD_ATTR_VFPU         0x00004000u
#define PSP_THREAD_ATTR_SCRATCH_SRAM 0x00008000u /* Save/restore scratch as part of context??? */
#define PSP_THREAD_ATTR_NO_FILLSTACK 0x00100000u /* No filling of 0xff. */
#define PSP_THREAD_ATTR_CLEAR_STACK  0x00200000u /* Clear thread stack when deleted. */
#define PSP_THREAD_ATTR_LOW_STACK    0x00400000u /* Allocate stack from bottom not top. */
#define PSP_THREAD_ATTR_USER         0x80000000u
#define PSP_THREAD_ATTR_USBWLAN      0xa0000000u
#define PSP_THREAD_ATTR_VSH          0xc0000000u

#ifdef __cplusplus
extern "C" {
#endif

SceUID sceKernelCreateThread(const char *threadName, u32 entry, u32 prio, int stacksize, u32 attr, u32 optionAddr);
int sceKernelDeleteThread(SceUID threadID);
int sceKernelStartThread(SceUID threadID, int argSize, u32 argBlockPtr);
int sceKernelExitThread(int exitStatus);
void _sceKernelExitThread(int exitStatus);
int sceKernelExitDeleteThread(int exitStatus);
int sceKernelTerminateThread(SceUID threadID);
int sceKernelTerminateDeleteThread(SceUID threadID);
u32 sceKernelSuspendDispatchThread(void);
u32 sceKernelResumeDispatchThread(u32 enabled);
int sceKernelGetUserLevel(void);
int sceKernelIsUserModeThread(void);
int sceKernelGetThreadCurrentPriority(void);
int sceKernelGetThreadExitStatus(SceUID threadID);
int sceKernelGetThreadStackFreeSize(SceUID threadID);
int sceKernelChangeCurrentThreadAttr(u32 clearAttr, u32 setAttr);
int sceKernelChangeThreadPriority(SceUID threadID, int priority);
int sceKernelRotateThreadReadyQueue(int priority);
u32 sceKernelReferThreadStatus(u32 threadID, u32 statusPtr);
u32 sceKernelReferThreadRunStatus(u32 threadID, u32 statusPtr);
u32 sceKernelGetThreadmanIdType(u32 uid);
u32 sceKernelGetThreadmanIdList(u32 type, u32 readBufPtr, u32 readBufSize, u32 idCountPtr);
u32 sceKernelExtendThreadStack(u32 size, u32 entryAddr, u32 entryParameter);

int sceKernelDelayThread(u32 usec);
int sceKernelDelayThreadCB(u32 usec);
int sceKernelDelaySysClockThread(u32 sysclockAddr);
int sceKernelDelaySysClockThreadCB(u32 sysclockAddr);
int sceKernelSleepThread(void);
int sceKernelSleepThreadCB(void);
int sceKernelWakeupThread(SceUID threadID);
int sceKernelCancelWakeupThread(SceUID threadID);
int sceKernelWaitThreadEnd(SceUID threadID, u32 timeoutPtr);
int sceKernelWaitThreadEndCB(SceUID threadID, u32 timeoutPtr);
int sceKernelReleaseWaitThread(SceUID threadID);
int sceKernelSuspendThread(SceUID threadID);
int sceKernelResumeThread(SceUID threadID);

SceUID sceKernelCreateCallback(const char *name, u32 entrypoint, u32 signalArg);
int sceKernelDeleteCallback(SceUID cbId);
int sceKernelNotifyCallback(SceUID cbId, int notifyArg);
int sceKernelCancelCallback(SceUID cbId);
int sceKernelGetCallbackCount(SceUID cbId);
int sceKernelReferCallbackStatus(SceUID cbId, u32 statusAddr);
/* Sets the result itself, it isn't wrapped. */
void sceKernelCheckCallback(void);
int LoadExecForUser_362A956B(void);

SceUID sceKernelRegisterThreadEventHandler(const char *name, SceUID threadID, u32 mask, u32 handlerPtr, u32 commonArg);
int sceKernelReleaseThreadEventHandler(SceUID uid);
int sceKernelReferThreadEventHandlerStatus(SceUID uid, u32 infoPtr);

/* Internal API, used by implementations of kernel functions */

void __KernelThreadingInit(void);
void __KernelThreadingDoState(PointerWrap *p);
void __KernelThreadingDoStateLate(PointerWrap *p);
void __KernelThreadingShutdown(void);

/* Without a stackAllocator, the partition for the stack follows the thread's attr. */
SceUID __KernelCreateThreadInternal(const char *threadName, SceUID moduleID, u32 entry, u32 prio, int stacksize, u32 attr, BlockAllocator *stackAllocator);
/* With busyCyclesOut, the cost of filling the stack is left for the caller to take (see
 * __KernelBusyDelayResult) instead of being eaten here. */
SceUID __KernelCreateThread(const char *threadName, SceUID moduleID, u32 entry, u32 prio, int stacksize, u32 attr, u32 optionAddr, bool allowKernel, int *busyCyclesOut, BlockAllocator *stackAllocator);
/* Represents the real PSP elf loader, run before execution. */
SceUID __KernelSetupRootThread(SceUID moduleID, int args, const char *argp, int prio, int stacksize, int attr);
void __KernelStartIdleThreads(SceUID moduleId);
/* Warning: will alter v0 in current MIPS state. With forceArgs, the arguments are what a0 and a1
 * will be. */
int __KernelStartThread(SceUID threadID, int argSize, u32 argBlockPtr, bool forceArgs);
int __KernelStartThreadValidate(SceUID threadID, int argSize, u32 argBlockPtr);
void __KernelStopThread(SceUID threadID, int exitStatus, const char *reason);
u32 __KernelDeleteThread(SceUID threadID, int exitStatus, const char *reason);
/* Set a thread's return address to a specific FakeSyscall nid.
 * Discards old RA.  Only useful for special threads that do special things on exit. */
u32 __KernelSetThreadRA(SceUID threadID, u32 nid);

/* For a syscall that keeps the CPU busy for a long time. The caller gets the result after the
 * given cycles, but better threads that wake meanwhile run first, and worse ones don't run. */
u32 __KernelBusyDelayResult(u32 result, int cycles, const char *reason);

int KernelCurThreadPriority(void);
bool KernelChangeThreadPriority(SceUID threadID, int priority);
int KernelRotateThreadReadyQueue(int priority);
u32 __KernelGetCurThreadStackStart(void);
/* 0 without a thread. */
SceUID __KernelGetCurThreadModuleId(void);
/* False if there is no such thread. */
bool __KernelGetThreadModuleId(SceUID threadID, SceUID *moduleID);
/* A register of a thread that doesn't run now. 0 if there is no such thread. */
u32 __KernelGetThreadReg(SceUID threadID, int reg);
/* Before it has run: where it starts. */
void __KernelSetThreadEntry(SceUID threadID, u32 entry);
const char *__KernelGetThreadName(SceUID threadID);
int __KernelGetThreadExitStatus(SceUID threadID);
bool KernelIsThreadDormant(SceUID threadID);
bool KernelIsThreadWaiting(SceUID threadID);

/* These should be called by (nearly) all ...CB functions. */
bool __KernelForceCallbacks(void);

/* Called as HLE functions */
void __KernelReturnFromThread(void);
void __KernelReturnFromExtendStack(void);
void __KernelReturnFromMipsCall(void);
void __KernelIdle(void);

#ifdef __cplusplus
}
#endif
