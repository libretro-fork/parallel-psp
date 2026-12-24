/* Copyright (c) 2014- PPSSPP Project.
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

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/HLEHelperThread.h"
#include "Core/HLE/KernelC.h"
#include "Core/HLE/KernelWait.h"
#include "Core/HLE/sceKernelThread.h"

/* The code, and two instructions after it. False if there is no memory for it. */
static bool create(helper_thread_t *t, const char *name, const u32 *code, int count, u32 last, u32 delay_slot, u32 prio, int stacksize)
{
	const u32 bytes = count * (u32)sizeof(u32);
	u32 size        = bytes + 2 * (u32)sizeof(u32);

	t->id    = 0;
	t->entry = block_alloc(&kernelMemory, &size, false, "HLEHelper");
	if (t->entry == (u32)-1)
	{
		ERROR_LOG(LOG_HLE, "No memory for helper thread %s", name);
		t->entry = 0;
		return false;
	}
	MemsetGuest(t->entry, 0, size);
	mips_invalidate_icache(t->entry, size);
	if (bytes > 0)
		MemcpyToGuest(t->entry, code, bytes);
	WriteUnchecked_U32(last, t->entry + bytes);
	WriteUnchecked_U32(delay_slot, t->entry + bytes + 4);

	t->id = __KernelCreateThreadInternal(name, __KernelGetCurThreadModuleId(), t->entry, prio, stacksize, 0x00001000, NULL);
	return true;
}

bool helper_thread_create(helper_thread_t *t, const char *name, const u32 *code, int count, u32 prio, int stacksize)
{
	return create(t, name, code, count, MIPS_MAKE_JR_RA(), MIPS_MAKE_NOP(), prio, stacksize);
}

bool helper_thread_create_call(helper_thread_t *t, const char *name, const char *module, const char *func, u32 prio, int stacksize)
{
	return create(t, name, NULL, 0, MIPS_MAKE_JR_RA(), hle_syscall_op_by_name(module, func), prio, stacksize);
}

void helper_thread_destroy(helper_thread_t *t)
{
	if (t->id > 0)
		__KernelDeleteThread(t->id, SCE_KERNEL_ERROR_THREAD_TERMINATED, "helper deleted");
	if (t->entry)
		block_free(&kernelMemory, t->entry);
	helper_thread_forget(t);
}

void helper_thread_forget(helper_thread_t *t)
{
	t->id    = 0;
	t->entry = 0;
}

void helper_thread_do_state(PointerWrap *p, helper_thread_t *t)
{
	if (!state_section(p, "HLEHelperThread", 1, 1))
		return;
	STATE_DO(p, t->id);
	STATE_DO(p, t->entry);
	state_section_end(p, "HLEHelperThread");
}

void helper_thread_start(const helper_thread_t *t, u32 a0, u32 a1)
{
	__KernelStartThread(t->id, a0, a1, true);
}

void helper_thread_terminate(const helper_thread_t *t)
{
	__KernelStopThread(t->id, SCE_KERNEL_ERROR_THREAD_TERMINATED, "helper terminated");
}

bool helper_thread_is_running(const helper_thread_t *t)
{
	return t->entry != 0 && !KernelIsThreadDormant(t->id);
}

void helper_thread_set_priority(const helper_thread_t *t, u32 prio)
{
	KernelChangeThreadPriority(t->id, prio);
}

void helper_thread_resume(const helper_thread_t *t, WaitType type, SceUID object, int result)
{
	if (!wait_finish(t->id, type, object, result))
		ERROR_LOG(LOG_HLE, "Failed to wake helper thread from wait");
}
