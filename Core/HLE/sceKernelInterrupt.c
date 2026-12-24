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

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/sceKernelInterrupt.h"
#include "Core/HLE/sceKernelMutex.h"
#include "GPU/GPUC.h"

/* Seems like some > 16 are taken but not available.  Probably kernel only? */
#define PSP_NUMBER_SUBINTERRUPTS 32

typedef struct
{
	const intr_ops_t *ops;    /* NULL for one that only calls the guest */
	u32 present;              /* a bit for each of the subs that there is */
	SubIntrHandler subs[PSP_NUMBER_SUBINTERRUPTS];
	int entry_cycles;
	int exit_cycles;
} intr_t;

typedef struct
{
	int intr;
	int subintr;
} pending_t;

static PSPThreadContext saved_cpu;
static intr_t intrs[PSP_NUMBER_INTERRUPTS];
/* The one that is being handled stays in front until its handler returns. */
static pending_t *pending;
static int pending_count;
static int pending_capacity;

/* Yeah, this bit is a bit silly. */
static int interruptsEnabled = 1;
static bool inInterrupt;
static SceUID threadBeforeInterrupt;

static bool pending_reserve(int count)
{
	int capacity = pending_capacity ? pending_capacity : 64;
	pending_t *more;

	if (count <= pending_capacity)
		return true;
	while (capacity < count)
		capacity *= 2;
	more = (pending_t *)realloc(pending, capacity * sizeof(*more));
	if (!more)
		return false;
	pending          = more;
	pending_capacity = capacity;
	return true;
}

static void pending_add(int intr, int subintr)
{
	if (!pending_reserve(pending_count + 1))
		return;
	pending[pending_count].intr    = intr;
	pending[pending_count].subintr = subintr;
	pending_count++;
}

static void pending_remove(int i)
{
	pending_count--;
	memmove(&pending[i], &pending[i + 1], (pending_count - i) * sizeof(*pending));
}

static bool has_sub(u32 intrNumber, u32 subIntrNumber)
{
	return subIntrNumber < PSP_NUMBER_SUBINTERRUPTS && (intrs[intrNumber].present & (1u << subIntrNumber)) != 0;
}

const SubIntrHandler *__GetSubIntrHandler(PSPInterrupt intno, int subIntrNumber)
{
	return has_sub(intno, subIntrNumber) ? &intrs[intno].subs[subIntrNumber] : NULL;
}

void __InterruptsInit(void)
{
	interruptsEnabled = 1;
	inInterrupt       = false;
	memset(intrs, 0, sizeof(intrs));
	__KernelResetContext(&saved_cpu);
	threadBeforeInterrupt = 0;
}

void __InterruptsDoState(PointerWrap *p)
{
	int numInterrupts = PSP_NUMBER_INTERRUPTS;
	int i;

	if (!state_section(p, "sceKernelInterrupt", 1, 1))
		return;

	STATE_DO(p, numInterrupts);
	if (numInterrupts != PSP_NUMBER_INTERRUPTS)
	{
		state_fail(p);
		ERROR_LOG(LOG_sceIntc, "Savestate failure: wrong number of interrupts, can't load.");
		return;
	}

	if (state_section(p, "InterruptState", 1, 1))
	{
		STATE_DO(p, saved_cpu);
		state_section_end(p, "InterruptState");
	}
	pending_count = state_count(p, pending_count, sizeof(*pending));
	if (!pending_reserve(pending_count))
	{
		pending_count = 0;
		state_fail(p);
		return;
	}
	for (i = 0; i < pending_count; i++)
	{
		if (!state_section(p, "PendingInterrupt", 1, 1))
			break;
		STATE_DO(p, pending[i].intr);
		STATE_DO(p, pending[i].subintr);
		state_section_end(p, "PendingInterrupt");
		if (pending[i].intr < 0 || pending[i].intr >= PSP_NUMBER_INTERRUPTS)
		{
			pending[i].intr = 0;
			state_fail(p);
		}
	}
	STATE_DO(p, interruptsEnabled);
	STATE_DO(p, inInterrupt);
	STATE_DO(p, threadBeforeInterrupt);
	state_section_end(p, "sceKernelInterrupt");
}

static void do_state_subs(PointerWrap *p, intr_t *intr, int number)
{
	int count = 0;
	int i;

	if (!state_section(p, "IntrHandler", 1, 1))
		return;
	STATE_DO(p, number);
	for (i = 0; i < PSP_NUMBER_SUBINTERRUPTS; i++)
		count += (intr->present >> i) & 1;
	count = state_count(p, count, sizeof(int) + sizeof(SubIntrHandler));
	if (state_loading(p))
	{
		intr->present = 0;
		for (; count > 0; count--)
		{
			int sub = 0;

			STATE_DO(p, sub);
			if (sub < 0 || sub >= PSP_NUMBER_SUBINTERRUPTS)
			{
				state_fail(p);
				return;
			}
			STATE_DO(p, intr->subs[sub]);
			intr->present |= 1u << sub;
		}
	}
	else
	{
		for (i = 0; i < PSP_NUMBER_SUBINTERRUPTS; i++)
		{
			if (!((intr->present >> i) & 1))
				continue;
			STATE_DO(p, i);
			STATE_DO(p, intr->subs[i]);
		}
	}
	state_section_end(p, "IntrHandler");
}

void __InterruptsDoStateLate(PointerWrap *p)
{
	int i;

	/* We do these later to ensure the handlers have been registered. */
	for (i = 0; i < PSP_NUMBER_INTERRUPTS && !state_failed(p); i++)
		do_state_subs(p, &intrs[i], i);
	state_section_end(p, "sceKernelInterrupt Late");
}

void __InterruptsShutdown(void)
{
	memset(intrs, 0, sizeof(intrs));
	free(pending);
	pending          = NULL;
	pending_count    = 0;
	pending_capacity = 0;
}

void __DisableInterrupts(void)
{
	interruptsEnabled = 0;
}

void __EnableInterrupts(void)
{
	interruptsEnabled = 1;
}

bool __InterruptsEnabled(void)
{
	return interruptsEnabled != 0;
}

bool __IsInInterrupt(void)
{
	return inInterrupt;
}

/* Sets the registers up for the handler. */
static bool enter_sub(int intrNumber, int subintr)
{
	const SubIntrHandler *handler = __GetSubIntrHandler((PSPInterrupt)intrNumber, subintr);

	if (!handler)
	{
		WARN_LOG(LOG_sceIntc, "Ignoring interrupt, already been released.");
		return false;
	}
	DEBUG_LOG(LOG_CPU, "Entering interrupt handler %08x", handler->handlerAddress);
	mips_set_pc(handler->handlerAddress);
	currentMIPS->r[MIPS_REG_A0] = handler->subIntrNumber;
	currentMIPS->r[MIPS_REG_A1] = handler->handlerArg;
	/* RA is already taken care of */
	return true;
}

/* http://forums.ps2dev.org/viewtopic.php?t=5687 */

bool __RunOnePendingInterrupt(void)
{
	bool needsThreadReturn = false;

	/* Already in an interrupt! We'll keep going when it's done. */
	if (inInterrupt || !interruptsEnabled)
		return false;

	/* Can easily prioritize between different kinds of interrupts if necessary. */
	while (pending_count > 0)
	{
		const pending_t pend     = pending[0];
		const intr_t *intr       = &intrs[pend.intr];
		/* If we came from CoreTiming::Advance(), we might've come from a waiting thread's callback.
		 * To avoid "injecting" return values into our saved state, we context switch here. */
		const SceUID savedThread = __KernelGetCurThread();

		if (__KernelSwitchOffThread("interrupt"))
		{
			threadBeforeInterrupt = savedThread;
			needsThreadReturn     = true;
		}

		__KernelSaveContext(&saved_cpu, true);
		inInterrupt = true;

		if (intr->ops ? intr->ops->run(pend.subintr) : enter_sub(pend.intr, pend.subintr))
		{
			mips_eat_cycles(intr->entry_cycles);
			currentMIPS->r[MIPS_REG_RA] = __KernelInterruptReturnAddress();
			return true;
		}
		pending_remove(0);
		inInterrupt = false;
	}
	if (needsThreadReturn)
		__KernelSwitchToThread(threadBeforeInterrupt, "left interrupt");
	return false;
}

static void run_interrupts(int type)
{
	/* If interrupts aren't enabled, we run them later. */
	if (!interruptsEnabled || inInterrupt)
		return;

	if ((type & PSP_INTR_HLE) != 0)
		hleRunInterrupts();
	else if (!__RunOnePendingInterrupt() && (type & PSP_INTR_ALWAYS_RESCHED) != 0)
	{
		/* With no handler to run and return from, just pick a thread again. This used to
		 * switch to idle, and the interrupted thread sat there until some later event
		 * rescheduled: ~775us of every frame at a vblank with no handler registered.
		 * "Always" only means if dispatch is enabled. */
		if (__KernelIsDispatchEnabled())
			__KernelReSchedule("interrupt");
	}
}

/* Returns how many handlers were queued. */
static int queue_up(int intno, int subintr)
{
	const intr_t *intr = &intrs[intno];
	int count          = 0;
	int i;

	if (subintr == PSP_INTR_SUB_NONE)
	{
		pending_add(intno, subintr);
		return 1;
	}
	/* Just queue up all the subintr handlers for this interrupt. */
	for (i = 0; i < PSP_NUMBER_SUBINTERRUPTS; i++)
	{
		if ((subintr == PSP_INTR_SUB_ALL || i == subintr) && has_sub(intno, i) && intr->subs[i].enabled && intr->subs[i].handlerAddress != 0)
		{
			pending_add(intno, i);
			count++;
		}
	}
	return count;
}

int __TriggerInterrupt(int type, PSPInterrupt intno, int subintr)
{
	int queued;

	if (!interruptsEnabled && (type & PSP_INTR_ONLY_IF_ENABLED) != 0)
		return 0;

	/* Returning from an interrupt clears the ll bit, handler or not (pspautotests cpu/lsu/llsc). */
	mips_clear_ll();
	queued = queue_up(intno, subintr);
	VERBOSE_LOG(LOG_sceIntc, "Triggering subinterrupts for interrupt %i sub %i (%i in queue)", intno, subintr, pending_count);
	run_interrupts(type);
	return queued;
}

int __CancelRaisedInterrupts(PSPInterrupt intno)
{
	int count = 0;
	/* The one at the front is what's running, if anything is, and gets popped when it returns. */
	int i     = inInterrupt ? 1 : 0;

	while (i < pending_count)
	{
		if (pending[i].intr == (int)intno)
		{
			pending_remove(i);
			count++;
		}
		else
			i++;
	}
	return count;
}

void __KernelReturnFromInterrupt(void)
{
	VERBOSE_LOG(LOG_sceIntc, "Left interrupt handler at %08x", mips_pc());

	hleSkipDeadbeef();

	if (pending_count > 0)
	{
		/* This is what we just ran. */
		const pending_t pend = pending[0];
		const intr_t *intr   = &intrs[pend.intr];
		int i;

		pending_remove(0);
		if (intr->ops)
			intr->ops->done(pend.subintr);
		/* Charged once the last queued handler for this interrupt is done. */
		for (i = 0; i < pending_count && pending[i].intr != pend.intr; i++)
			;
		if (i == pending_count)
			mips_eat_cycles(intr->exit_cycles);
	}
	inInterrupt = false;

	/* Restore context after running the interrupt. */
	__KernelLoadContext(&saved_cpu, true);
	/* All should now be back to normal, including PC. */

	/* Alright, let's see if there's any more interrupts queued... */
	if (!__RunOnePendingInterrupt())
	{
		/* Otherwise, we reschedule when dispatch was enabled, or switch back otherwise. */
		if (__KernelIsDispatchEnabled())
			__KernelReSchedule("left interrupt");
		else
			__KernelSwitchToThread(threadBeforeInterrupt, "left interrupt");
	}
	hleNoLogVoid();
}

void __SetIntrHandlerCosts(PSPInterrupt intno, int entryCycles, int exitCycles)
{
	intrs[intno].entry_cycles = entryCycles;
	intrs[intno].exit_cycles  = exitCycles;
}

void __RegisterIntrHandler(PSPInterrupt intno, const intr_ops_t *ops)
{
	memset(&intrs[intno], 0, sizeof(intrs[intno]));
	intrs[intno].ops = ops;
}

static u32 register_sub(u32 intrNumber, u32 subIntrNumber, u32 handler, u32 handlerArg)
{
	intr_t *intr        = &intrs[intrNumber];
	SubIntrHandler *sub = &intr->subs[subIntrNumber];

	if (!has_sub(intrNumber, subIntrNumber))
	{
		memset(sub, 0, sizeof(*sub));
		sub->subIntrNumber = subIntrNumber;
		sub->intrNumber    = intrNumber;
		intr->present     |= 1u << subIntrNumber;
	}
	else if (sub->handlerAddress != 0)
		return SCE_KERNEL_ERROR_FOUND_HANDLER;

	sub->handlerAddress = handler;
	sub->handlerArg     = handlerArg;
	return SCE_KERNEL_ERROR_OK;
}

static u32 release_sub(u32 intrNumber, u32 subIntrNumber)
{
	/* What's running still has to return. */
	int i = inInterrupt ? 1 : 0;

	if (!has_sub(intrNumber, subIntrNumber) || intrs[intrNumber].subs[subIntrNumber].handlerAddress == 0)
		return SCE_KERNEL_ERROR_NOTFOUND_HANDLER;

	while (i < pending_count)
	{
		if (pending[i].intr == (int)intrNumber && pending[i].subintr == (int)subIntrNumber)
			pending_remove(i);
		else
			i++;
	}

	/* This also implicitly disables it, which is correct. */
	intrs[intrNumber].present &= ~(1u << subIntrNumber);
	return 0;
}

static int sceKernelCpuSuspendIntr(void)
{
	const int returnValue = __InterruptsEnabled() ? 1 : 0;

	VERBOSE_LOG(LOG_sceIntc, "sceKernelCpuSuspendIntr");
	__DisableInterrupts();
	hleEatCycles(15);
	return hleNoLog(returnValue);
}

static void sceKernelCpuResumeIntr(u32 enable)
{
	VERBOSE_LOG(LOG_sceIntc, "sceKernelCpuResumeIntr(%i)", enable);
	/* This is mtic a0, $0, which only looks at bit 0 (tests/intr/mfic). */
	if (enable & 1)
	{
		__EnableInterrupts();
		hleRunInterrupts();
		hleReSchedule("interrupts resumed");
	}
	else
		__DisableInterrupts();
	hleEatCycles(15);
	hleNoLogVoid();
}

static int sceKernelIsCpuIntrEnable(void)
{
	return hleLogVerbose(LOG_sceIntc, __InterruptsEnabled());
}

static int sceKernelIsCpuIntrSuspended(int flag)
{
	return hleLogDebug(LOG_sceIntc, flag == 0 ? 1 : 0);
}

static void sceKernelCpuResumeIntrWithSync(u32 enable)
{
	sceKernelCpuResumeIntr(enable);
}

/* What a user mode caller finds on each interrupt, as interruptman.prx checks it: whether a driver
 * has installed a handler for the interrupt at all, whether it has sub-interrupt slots, and whether
 * user handlers are allowed in them. This is system state rather than a rule, read back from
 * intr/registersub and intr/releasesub on a 6.61 PSP (running PSPLink, whose USB drivers may count.)
 * Interrupt 8 had a handler in an older recording and doesn't now, so treat this as approximate. */
typedef enum
{
	INTR_NO_HANDLER,     /* SCE_KERNEL_ERROR_NOTFOUND_HANDLER */
	INTR_NO_SUBS,        /* SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, the sub number is always out of range */
	INTR_KERNEL_SUBS,    /* SCE_KERNEL_ERROR_ILLEGAL_INTRCODE to register, empty slots to release */
	INTR_USER
} intr_access_t;

static intr_access_t intr_user_access(u32 intrNumber)
{
	switch (intrNumber)
	{
	case PSP_GE_INTR:
	case PSP_VBLANK_INTR:
		return INTR_USER;
	case 4: case 6: case 21:
		return INTR_KERNEL_SUBS;
	case 7: case 10: case 12: case 15: case 16: case 17: case 18: case 19: case 20: case 22:
	case 23: case 24: case 26: case 31: case 36: case 50: case 56: case 57: case 58: case 59:
	case 60: case 61: case 65:
		return INTR_NO_SUBS;
	default:
		return INTR_NO_HANDLER;
	}
}

/* The vblank slots a user handler may take (the rest are the kernel's), and those the display
 * driver already holds. */
static bool is_user_vblank_sub(u32 subIntrNumber)
{
	return subIntrNumber < 16;
}

static bool is_held_vblank_sub(u32 subIntrNumber)
{
	return (subIntrNumber >= 18 && subIntrNumber <= 20) || (subIntrNumber >= 24 && subIntrNumber <= 26);
}

u32 sceKernelRegisterSubIntrHandler(u32 intrNumber, u32 subIntrNumber, u32 handler, u32 handlerArg)
{
	u32 error;

	if (intrNumber >= PSP_NUMBER_INTERRUPTS)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "invalid interrupt");
	switch (intr_user_access(intrNumber))
	{
	case INTR_NO_HANDLER:
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_NOTFOUND_HANDLER, "no handler for this interrupt");
	case INTR_NO_SUBS:
	case INTR_KERNEL_SUBS:
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "no user subinterrupts");
	case INTR_USER:
		break;
	}
	if (subIntrNumber >= PSP_NUMBER_SUBINTERRUPTS)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "invalid subinterrupt");
	if (intrNumber == PSP_VBLANK_INTR)
	{
		if (is_held_vblank_sub(subIntrNumber))
			return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_FOUND_HANDLER, "held by the kernel");
		if (!is_user_vblank_sub(subIntrNumber))
			return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "kernel only subinterrupt");
	}

	error = register_sub(intrNumber, subIntrNumber, handler, handlerArg);
	/* Pretty common. Used to report here, but not useful. */
	if (error)
		return hleLogError(LOG_sceIntc, error, "duplicate handler");
	if (handler == 0)
		return hleLogWarning(LOG_sceIntc, error, "ignored NULL handler");
	return hleLogDebug(LOG_sceIntc, error);
}

u32 sceKernelReleaseSubIntrHandler(u32 intrNumber, u32 subIntrNumber)
{
	intr_access_t access;

	if (intrNumber >= PSP_NUMBER_INTERRUPTS)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "invalid interrupt");
	access = intr_user_access(intrNumber);
	if (access == INTR_NO_HANDLER)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_NOTFOUND_HANDLER, "no handler for this interrupt");
	if (access == INTR_NO_SUBS || subIntrNumber >= PSP_NUMBER_SUBINTERRUPTS)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "invalid subinterrupt");
	/* User code can't have put anything in the kernel's slots, and can't release what's there. */
	if (access == INTR_KERNEL_SUBS || (intrNumber == PSP_VBLANK_INTR && !is_user_vblank_sub(subIntrNumber)))
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_NOTFOUND_HANDLER, "not a user subinterrupt");

	return hleLogDebugOrError(LOG_sceIntc, release_sub(intrNumber, subIntrNumber));
}

u32 sceKernelEnableSubIntr(u32 intrNumber, u32 subIntrNumber)
{
	if (intrNumber >= PSP_NUMBER_INTERRUPTS)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "invalid interrupt");
	if (subIntrNumber >= PSP_NUMBER_SUBINTERRUPTS)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "invalid subinterrupt");

	/* Enabling a handler before registering it works fine. */
	if (!has_sub(intrNumber, subIntrNumber))
		register_sub(intrNumber, subIntrNumber, 0, 0);

	intrs[intrNumber].subs[subIntrNumber].enabled = true;
	return hleLogDebug(LOG_sceIntc, 0);
}

static u32 sceKernelDisableSubIntr(u32 intrNumber, u32 subIntrNumber)
{
	if (intrNumber >= PSP_NUMBER_INTERRUPTS)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "invalid interrupt");
	if (subIntrNumber >= PSP_NUMBER_SUBINTERRUPTS)
		return hleLogError(LOG_sceIntc, SCE_KERNEL_ERROR_ILLEGAL_INTRCODE, "invalid subinterrupt");

	/* Disabling when not registered is not an error. */
	if (!has_sub(intrNumber, subIntrNumber))
		return hleNoLog(0);

	intrs[intrNumber].subs[subIntrNumber].enabled = false;
	return hleLogDebug(LOG_sceIntc, 0);
}

static int QueryIntrHandlerInfo(void)
{
	ERROR_LOG(LOG_sceIntc, "QueryIntrHandlerInfo()");
	return 0;
}

static int sceKernelIsIntrContext(void)
{
	return hleLogDebug(LOG_sceKernel, __IsInInterrupt() ? 1 : 0);
}

static u32 sceKernelMemset(u32 addr, u32 fillc, u32 n)
{
	if (n != 0 && !(IsVRAMAddress(addr) && gpu_memory_set(addr, (u8)fillc, n)) && IsValidRange(addr, n))
	{
		memset(GetPointerWriteUnchecked(addr), fillc & 0xff, n);
	}
	return hleLogDebug(LOG_sceKernel, addr);
}

static u32 sceKernelMemcpy(u32 dst, u32 src, u32 size)
{
	bool done = false;

	/* Some games copy from executable code.  We need to flush emuhack ops. */
	if (size != 0)
		mips_invalidate_icache(src, size);

	if (IsVRAMAddress(src) || IsVRAMAddress(dst))
		done = gpu_memory_copy(dst, src, size);
	gpu_notify_video_copy(dst, src, size);

	/* Technically should crash if these are invalid and size > 0... */
	if (!done && IsValidAddress(dst) && IsValidAddress(src) && IsValidAddress(dst + size - 1) && IsValidAddress(src + size - 1))
	{
		u8 *dstp       = GetPointerWriteUnchecked(dst);
		const u8 *srcp = GetPointerUnchecked(src);

		/* If it's non-overlapping, just do it in one go. */
		if (dst + size < src || src + size < dst)
			memcpy(dstp, srcp, size);
		else
		{
			/* Try to handle overlapped copies with similar properties to hardware, just in case.
			 * Not that anyone ought to rely on it. */
			u32 n;

			for (n = size / 8; n > 0; n--)
			{
				memmove(dstp, srcp, 8);
				dstp += 8;
				srcp += 8;
			}
			for (n = size % 8; n > 0; n--)
				*dstp++ = *srcp++;
		}
	}
	return hleLogDebug(LOG_sceKernel, dst);
}

static u32 sysclib_memcpy(u32 dst, u32 src, u32 size)
{
	if (IsValidRange(dst, size) && IsValidRange(src, size))
		memcpy(GetPointerWriteUnchecked(dst), GetPointerUnchecked(src), size);
	return hleNoLog(dst);
}

/* NULL if there is no end to it. */
static const char *guest_string(u32 addr)
{
	return IsValidNullTerminatedString(addr) ? GetCharPointerUnchecked(addr) : NULL;
}

static u32 sysclib_strcat(u32 dst, u32 src)
{
	const char *dstp = guest_string(dst);
	const char *srcp = guest_string(src);

	if (dstp && srcp)
	{
		/* The string checks above only cover the strings as they are - the concatenation is longer,
		 * and has to fit too, or we'd write past the end of guest memory. */
		const u32 dstLen  = (u32)strlen(dstp);
		const u32 srcSize = (u32)strlen(srcp) + 1;

		if (!IsValidRange(dst, dstLen + srcSize))
			return hleLogError(LOG_sceKernel, dst, "result doesn't fit at %08x", dst);
		memmove(GetPointerWriteUnchecked(dst) + dstLen, srcp, srcSize);
	}
	return hleLogVerbose(LOG_sceKernel, dst);
}

/* Where these get an address that is no good: what to do? Crash, probably. */
static int sysclib_strcmp(u32 dst, u32 src)
{
	const char *a = guest_string(dst);
	const char *b = guest_string(src);

	if (!a || !b)
		return hleLogError(LOG_sceKernel, 0);
	return hleLogVerbose(LOG_sceKernel, strcmp(a, b));
}

static u32 sysclib_strcpy(u32 dst, u32 src)
{
	const char *srcp = guest_string(src);

	ERROR_LOG(LOG_sceKernel, "Untested sysclib_strcpy(dest=%08x, src=%08x)", dst, src);
	if (srcp)
	{
		/* Note: the destination has to fit the whole string. IsValidAddress would only check one byte. */
		const u32 size = (u32)strlen(srcp) + 1;

		if (!IsValidRange(dst, size))
			return hleLogError(LOG_sceKernel, dst, "string doesn't fit at %08x", dst);
		memmove(GetPointerWriteUnchecked(dst), srcp, size);
	}
	return hleLogVerbose(LOG_sceKernel, dst);
}

static u32 sysclib_strlen(u32 src)
{
	const char *srcp = guest_string(src);

	if (!srcp)
		return hleLogError(LOG_sceKernel, 0);
	return hleLogVerbose(LOG_sceKernel, (u32)strlen(srcp));
}

static int sysclib_memcmp(u32 dst, u32 src, u32 size)
{
	if (!IsValidRange(dst, size) || !IsValidRange(src, size))
		return hleLogError(LOG_sceKernel, 0);
	return hleLogVerbose(LOG_sceKernel, memcmp(GetPointerUnchecked(dst), GetPointerUnchecked(src), size));
}

static int sysclib_sprintf(u32 dst, u32 fmt)
{
	DEBUG_LOG(LOG_sceKernel, "Not fully implemented: sysclib_sprintf(dst=%08x, fmt=%08x)", dst, fmt);
	/* dst is a0 and fmt a1, so the varargs start at a2. */
	return hleLogDebug(LOG_sceKernel, hle_sprintf(dst, 0, fmt, 2));
}

static int sysclib_snprintf(u32 dst, int size, u32 fmt)
{
	DEBUG_LOG(LOG_sceKernel, "Not fully implemented: sysclib_snprintf(dst=%08x, fmt=%08x)", dst, fmt);
	return hleLogDebug(LOG_sceKernel, hle_sprintf(dst, size, fmt, 3));
}

static u32 sysclib_memset(u32 destAddr, int data, int size)
{
	if (IsValidRange(destAddr, size))
		memset(GetPointerWriteUnchecked(destAddr), data, size);
	return hleLogVerbose(LOG_sceKernel, 0);
}

static int sysclib_strstr(u32 s1, u32 s2)
{
	const char *a     = guest_string(s1);
	const char *b     = guest_string(s2);
	const char *found = a && b ? strstr(a, b) : NULL;

	return hleLogVerbose(LOG_sceKernel, found ? s1 + (u32)(found - a) : 0);
}

static int sysclib_strncmp(u32 s1, u32 s2, u32 size)
{
	if (!IsValidRange(s1, size) || !IsValidRange(s2, size))
		return hleLogError(LOG_sceKernel, 0, "Bad addresses");
	return hleLogVerbose(LOG_sceKernel, strncmp(GetCharPointerUnchecked(s1), GetCharPointerUnchecked(s2), size));
}

static u32 sysclib_memmove(u32 dst, u32 src, u32 size)
{
	if (IsValidRange(dst, size) && IsValidRange(src, size))
		memmove(GetPointerWriteUnchecked(dst), GetPointerUnchecked(src), size);
	return hleLogVerbose(LOG_sceKernel, 0);
}

static u32 sysclib_strncpy(u32 dest, u32 src, u32 size)
{
	const u8 *srcp;
	u8 *destp;
	u32 srcSize;
	u32 destSize;
	u32 i;

	if (!IsValidAddress(dest) || !IsValidAddress(src))
		return hleLogError(LOG_sceKernel, 0, "invalid address");

	srcSize  = ClampValidSizeAt(src, size);
	destSize = ClampValidSizeAt(dest, size);
	srcp     = GetPointerUnchecked(src);
	destp    = GetPointerWriteUnchecked(dest);
	for (i = 0; i < srcSize && i < destSize && srcp[i] != 0; i++)
		destp[i] = srcp[i];
	for (; i < destSize; i++)
		destp[i] = 0;
	return hleLogVerbose(LOG_sceKernel, dest);
}

static u32 sysclib_strtol(u32 strPtr, u32 endPtrPtr, int base)
{
	const char *str = guest_string(strPtr);
	char *end       = NULL;
	int result;

	if (!str)
		return hleLogError(LOG_sceKernel, 0, "invalid address");
	result = (int)strtol(str, &end, base);
	if (IsValidRange(endPtrPtr, 4))
		WriteUnchecked_U32(strPtr + (u32)(end ? end - str : 0), endPtrPtr);
	return hleLogVerbose(LOG_sceKernel, result);
}

static u32 sysclib_strchr(u32 src, int c)
{
	const char *str = guest_string(src);
	const char *found;

	if (!str)
		return hleLogError(LOG_sceKernel, 0, "invalid address");
	found = strchr(str, c);
	return hleLogVerbose(LOG_sceKernel, found ? src + (u32)(found - str) : 0);
}

static u32 sysclib_strrchr(u32 src, int c)
{
	const char *str = guest_string(src);
	const char *found;

	if (!str)
		return hleLogError(LOG_sceKernel, 0, "invalid address");
	found = strrchr(str, c);
	return hleLogVerbose(LOG_sceKernel, found ? src + (u32)(found - str) : 0);
}

static u32 sysclib_toupper(u32 c)
{
	return hleLogVerbose(LOG_sceKernel, c < 256 ? toupper((int)c) : (int)c);
}

HLE_WRAP0(HLE_RET, sceKernelCpuSuspendIntr)
HLE_WRAP1(HLE_VOID, sceKernelCpuResumeIntr, N)
HLE_WRAP1(HLE_VOID, sceKernelCpuResumeIntrWithSync, N)
HLE_WRAP1(HLE_RET, sceKernelIsCpuIntrSuspended, N)
HLE_WRAP0(HLE_RET, sceKernelIsCpuIntrEnable)
HLE_WRAP3(HLE_RET, sceKernelMemset, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelTryLockLwMutex, N, N)
HLE_WRAP2(HLE_RET, sceKernelTryLockLwMutex_600, N, N)
HLE_WRAP3(HLE_RET, sceKernelLockLwMutex, N, N, N)
HLE_WRAP3(HLE_RET, sceKernelLockLwMutexCB, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelUnlockLwMutex, N, N)
HLE_WRAP2(HLE_RET, sceKernelReferLwMutexStatus, N, N)
HLE_WRAP0(HLE_RET, sceKernelGetThreadId)
HLE_WRAP0(HLE_RET, sceKernelCheckThreadStack)
HLE_WRAP3(HLE_RET, sceKernelMemcpy, N, N, N)
HLE_WRAP1(HLE_RET, sceKernelGetTlsAddr, N)
HLE_WRAP0(HLE_VOID, sceKernelExitGame)
HLE_WRAP1(HLE_RET, sceKernelRegisterExitCallback, N)
HLE_WRAP3(HLE_RET, sysclib_memcpy, N, N, N)
HLE_WRAP2(HLE_RET, sysclib_strcat, N, N)
HLE_WRAP2(HLE_RET, sysclib_strcmp, N, N)
HLE_WRAP2(HLE_RET, sysclib_strcpy, N, N)
HLE_WRAP1(HLE_RET, sysclib_strlen, N)
HLE_WRAP3(HLE_RET, sysclib_memcmp, N, N, N)
HLE_WRAP2(HLE_RET, sysclib_sprintf, N, N)
HLE_WRAP3(HLE_RET, sysclib_memset, N, N, N)
HLE_WRAP2(HLE_RET, sysclib_strstr, N, N)
HLE_WRAP3(HLE_RET, sysclib_strncmp, N, N, N)
HLE_WRAP3(HLE_RET, sysclib_memmove, N, N, N)
HLE_WRAP3(HLE_RET, sysclib_strncpy, N, N, N)
HLE_WRAP3(HLE_RET, sysclib_strtol, N, N, N)
HLE_WRAP2(HLE_RET, sysclib_strchr, N, N)
HLE_WRAP2(HLE_RET, sysclib_strrchr, N, N)
HLE_WRAP1(HLE_RET, sysclib_toupper, N)
HLE_WRAP3(HLE_RET, sysclib_snprintf, N, N, N)
HLE_WRAP4(HLE_RET, sceKernelRegisterSubIntrHandler, N, N, N, N)
HLE_WRAP2(HLE_RET, sceKernelReleaseSubIntrHandler, N, N)
HLE_WRAP2(HLE_RET, sceKernelEnableSubIntr, N, N)
HLE_WRAP2(HLE_RET, sceKernelDisableSubIntr, N, N)
HLE_WRAP0(HLE_RET, QueryIntrHandlerInfo)
HLE_WRAP0(HLE_RET, sceKernelIsIntrContext)

static const HLEFunction Kernel_Library[] = {
	{0x092968F4, &Wrap_sceKernelCpuSuspendIntr,            "sceKernelCpuSuspendIntr",             'i', ""     },
	{0X5F10D406, &Wrap_sceKernelCpuResumeIntr,             "sceKernelCpuResumeIntr",              'v', "x"    },
	{0X3B84732D, &Wrap_sceKernelCpuResumeIntrWithSync,     "sceKernelCpuResumeIntrWithSync",      'v', "x"    },
	{0X47A0B729, &Wrap_sceKernelIsCpuIntrSuspended,        "sceKernelIsCpuIntrSuspended",         'i', "i"    },
	{0xb55249d2, &Wrap_sceKernelIsCpuIntrEnable,           "sceKernelIsCpuIntrEnable",            'i', "",    },
	{0XA089ECA4, &Wrap_sceKernelMemset,                  "sceKernelMemset",                     'x', "xxx"  },
	{0XDC692EE3, &Wrap_sceKernelTryLockLwMutex,           "sceKernelTryLockLwMutex",             'i', "xi"   },
	{0X37431849, &Wrap_sceKernelTryLockLwMutex_600,       "sceKernelTryLockLwMutex_600",         'i', "xi"   },
	{0XBEA46419, &Wrap_sceKernelLockLwMutex,             "sceKernelLockLwMutex",                'i', "xix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{0X1FC64E09, &Wrap_sceKernelLockLwMutexCB,           "sceKernelLockLwMutexCB",              'i', "xix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED },
	{0X15B6446B, &Wrap_sceKernelUnlockLwMutex,            "sceKernelUnlockLwMutex",              'i', "xi"   },
	{0XC1734599, &Wrap_sceKernelReferLwMutexStatus,       "sceKernelReferLwMutexStatus",         'i', "xp"   },
	{0X293B45B8, &Wrap_sceKernelGetThreadId,               "sceKernelGetThreadId",                'i', ""     },
	{0XD13BDE95, &Wrap_sceKernelCheckThreadStack,          "sceKernelCheckThreadStack",           'i', ""     },
	{0X1839852A, &Wrap_sceKernelMemcpy,                  "sceKernelMemcpy",                     'x', "xxx"  },
	{0XFA835CDE, &Wrap_sceKernelGetTlsAddr,                "sceKernelGetTlsAddr",                 'i', "i"    },
	{0X05572A5F, &Wrap_sceKernelExitGame,                  "sceKernelExitGame",                   'v', ""     },
	{0X4AC57943, &Wrap_sceKernelRegisterExitCallback,      "sceKernelRegisterExitCallback",       'i', "i"    },
};

static const HLEFunction SysclibForKernel[] = {
	{0xAB7592FF, &Wrap_sysclib_memcpy,                   "memcpy",                              'x', "xxx",    HLE_KERNEL_SYSCALL },
	{0x476FD94A, &Wrap_sysclib_strcat,                    "strcat",                              'x', "xx",     HLE_KERNEL_SYSCALL },
	{0xC0AB8932, &Wrap_sysclib_strcmp,                    "strcmp",                              'i', "xx",     HLE_KERNEL_SYSCALL },
	{0xEC6F1CF2, &Wrap_sysclib_strcpy,                    "strcpy",                              'x', "xx",     HLE_KERNEL_SYSCALL },
	{0x52DF196C, &Wrap_sysclib_strlen,                     "strlen",                              'x', "x",      HLE_KERNEL_SYSCALL },
	{0x81D0D1F7, &Wrap_sysclib_memcmp,                   "memcmp",                              'i', "xxx",    HLE_KERNEL_SYSCALL },
	{0x7661E728, &Wrap_sysclib_sprintf,                   "sprintf",                             'i', "xx",     HLE_KERNEL_SYSCALL },
	{0x10F3BB61, &Wrap_sysclib_memset,                   "memset",                              'x', "xii",    HLE_KERNEL_SYSCALL },
	{0x0D188658, &Wrap_sysclib_strstr,                    "strstr",                              'i', "xx",     HLE_KERNEL_SYSCALL },
	{0x7AB35214, &Wrap_sysclib_strncmp,                  "strncmp",                             'i', "xxx",    HLE_KERNEL_SYSCALL },
	{0xA48D2592, &Wrap_sysclib_memmove,                  "memmove",                             'x', "xxx",    HLE_KERNEL_SYSCALL },
	{0xB49A7697, &Wrap_sysclib_strncpy,                  "strncpy",                             'x', "xxi",    HLE_KERNEL_SYSCALL },
	{0x47DD934D, &Wrap_sysclib_strtol,                   "strtol",                              'x', "xxi",    HLE_KERNEL_SYSCALL },
	{0xB1DC2AE8, &Wrap_sysclib_strchr,                    "strchr",                              'x', "xx",    HLE_KERNEL_SYSCALL },
	{0x4C0E0274, &Wrap_sysclib_strrchr,                   "strrchr",                             'x', "xx",    HLE_KERNEL_SYSCALL },
	{0xCE2F7487, &Wrap_sysclib_toupper,                    "toupper",                             'x', "x",     HLE_KERNEL_SYSCALL },
	{0XC2145E80, &Wrap_sysclib_snprintf,                 "snprintf",                            'i', "xx",     HLE_KERNEL_SYSCALL },
};

static const HLEFunction InterruptManager[] = {
	{0XCA04A2B9, &Wrap_sceKernelRegisterSubIntrHandler, "sceKernelRegisterSubIntrHandler",     'x', "xxxx" },
	{0XD61E6961, &Wrap_sceKernelReleaseSubIntrHandler,    "sceKernelReleaseSubIntrHandler",      'x', "xx"   },
	{0XFB8E22EC, &Wrap_sceKernelEnableSubIntr,            "sceKernelEnableSubIntr",              'x', "xx"   },
	{0X8A389411, &Wrap_sceKernelDisableSubIntr,           "sceKernelDisableSubIntr",             'x', "xx"   },
	{0X5CB5A78B, NULL,                                      "sceKernelSuspendSubIntr",             '?', ""     },
	{0X7860E0DC, NULL,                                      "sceKernelResumeSubIntr",              '?', ""     },
	{0XFC4374B8, NULL,                                      "sceKernelIsSubInterruptOccurred",     '?', ""     },
	{0xD2E8363F, &Wrap_QueryIntrHandlerInfo,               "QueryIntrHandlerInfo",                'i', ""     },  /* No sce prefix for some reason */
	{0XEEE43F47, NULL,                                      "sceKernelRegisterUserSpaceIntrStack", '?', ""     },
};

static const HLEFunction InterruptManagerForKernel[] = {
	{0x092968F4, &Wrap_sceKernelCpuSuspendIntr,            "sceKernelCpuSuspendIntr",             'i', ""    ,HLE_KERNEL_SYSCALL },
	{0X5F10D406, &Wrap_sceKernelCpuResumeIntr,             "sceKernelCpuResumeIntr",              'v', "x"   ,HLE_KERNEL_SYSCALL },
	{0X3B84732D, &Wrap_sceKernelCpuResumeIntrWithSync,     "sceKernelCpuResumeIntrWithSync",      'v', "x"   ,HLE_KERNEL_SYSCALL },
	{0X47A0B729, &Wrap_sceKernelIsCpuIntrSuspended,        "sceKernelIsCpuIntrSuspended",         'i', "i"   ,HLE_KERNEL_SYSCALL },
	{0xb55249d2, &Wrap_sceKernelIsCpuIntrEnable,           "sceKernelIsCpuIntrEnable",            'i', "",    HLE_KERNEL_SYSCALL },
	{0XA089ECA4, &Wrap_sceKernelMemset,                  "sceKernelMemset",                     'x', "xxx" ,HLE_KERNEL_SYSCALL },
	{0XDC692EE3, &Wrap_sceKernelTryLockLwMutex,           "sceKernelTryLockLwMutex",             'i', "xi"  ,HLE_KERNEL_SYSCALL },
	{0X37431849, &Wrap_sceKernelTryLockLwMutex_600,       "sceKernelTryLockLwMutex_600",         'i', "xi"  ,HLE_KERNEL_SYSCALL },
	{0XBEA46419, &Wrap_sceKernelLockLwMutex,             "sceKernelLockLwMutex",                'i', "xix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED | HLE_KERNEL_SYSCALL},
	{0X1FC64E09, &Wrap_sceKernelLockLwMutexCB,           "sceKernelLockLwMutexCB",              'i', "xix", HLE_NOT_IN_INTERRUPT | HLE_NOT_DISPATCH_SUSPENDED | HLE_KERNEL_SYSCALL},
	{0X15B6446B, &Wrap_sceKernelUnlockLwMutex,            "sceKernelUnlockLwMutex",              'i', "xi"  ,HLE_KERNEL_SYSCALL },
	{0XC1734599, &Wrap_sceKernelReferLwMutexStatus,       "sceKernelReferLwMutexStatus",         'i', "xp"  ,HLE_KERNEL_SYSCALL },
	{0X293B45B8, &Wrap_sceKernelGetThreadId,               "sceKernelGetThreadId",                'i', ""    ,HLE_KERNEL_SYSCALL },
	{0XD13BDE95, &Wrap_sceKernelCheckThreadStack,          "sceKernelCheckThreadStack",           'i', ""    ,HLE_KERNEL_SYSCALL },
	{0X1839852A, &Wrap_sceKernelMemcpy,                  "sceKernelMemcpy",                     'x', "xxx" ,HLE_KERNEL_SYSCALL },
	{0XFA835CDE, &Wrap_sceKernelGetTlsAddr,                "sceKernelGetTlsAddr",                 'i', "i"   ,HLE_KERNEL_SYSCALL },
	{0X05572A5F, &Wrap_sceKernelExitGame,                  "sceKernelExitGame",                   'v', ""    ,HLE_KERNEL_SYSCALL },
	{0X4AC57943, &Wrap_sceKernelRegisterExitCallback,      "sceKernelRegisterExitCallback",       'i', "i"   ,HLE_KERNEL_SYSCALL },
	{0XFE28C6D9, &Wrap_sceKernelIsIntrContext,             "sceKernelIsIntrContext",              'i', ""    ,HLE_KERNEL_SYSCALL },
	/* NOT added on purpose, even though JPCSP implements all four: sceKernelRegisterIntrHandler
	 * (0x58DD8978), sceKernelReleaseIntrHandler (0xF987B1F0), sceKernelEnableIntr (0x4D6E7305)
	 * and sceKernelDisableIntr (0xD774BA45). JPCSP can honour them because it emulates the
	 * interrupt controller as MMIO; we dispatch the few interrupts we emulate ourselves (see
	 * __RegisterIntrHandler and its callers in sceGe/sceKernelAlarm/sceKernelVTimer) and have no
	 * way to run a guest handler for one. Stubbing them to return success is therefore a lie the
	 * real flash0 drivers act on - measured while booting the VSH, they make 31 such calls
	 * (interrupts 4, 12, 15-18, 20-24, 31), and the boot then stalls in GE list execution without
	 * ever starting a plugin module, where leaving them unresolved reaches the shell. */
};

void Register_Kernel_Library(void)
{
	RegisterHLEModule("Kernel_Library", ARRAY_SIZE(Kernel_Library), Kernel_Library);
}

void Register_SysclibForKernel(void)
{
	RegisterHLEModule("SysclibForKernel", ARRAY_SIZE(SysclibForKernel), SysclibForKernel);
}

void Register_InterruptManager(void)
{
	RegisterHLEModule("InterruptManager", ARRAY_SIZE(InterruptManager), InterruptManager);
}

void Register_InterruptManagerForKernel(void)
{
	RegisterHLEModule("InterruptManagerForKernel", ARRAY_SIZE(InterruptManagerForKernel), InterruptManagerForKernel);
}
