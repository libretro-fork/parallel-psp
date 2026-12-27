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

/* sceGe_user: the graphics engine's display lists, and its interrupt. */

#pragma once

#include <boolean.h>

#include "Core/HLE/KernelC.h"

typedef struct PspGeListArgs
{
	u32 size;
	u32 context;
	/* If size is all of it */
	u32 numStacks;
	u32 stackAddr;
} PspGeListArgs;

#ifdef __cplusplus
extern "C" {
#endif

/* type is GPU_SYNC_*, and id of a list. Wakes those that wait for it once the ticks are there. */
void __GeTriggerSync(int type, int id, u64 atTicks);
void __GeTriggerInterrupt(int listid, u32 pc, u64 atTicks);
/* Forgets the GE interrupts that have been raised but not taken, as resetting the GE does. */
void __GeCancelRaisedInterrupts(bool interruptRunning);
void __GeWaitCurrentThread(int type, int id, const char *reason);
/* Whether any thread waited. */
bool __GeTriggerWait(int type, int id);

/* For the core's own drawing */
u32 sceGeListEnQueue(u32 listAddress, u32 stallAddress, int callbackId, u32 optParamAddr);

#ifdef __cplusplus
}
#endif
