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

#include <stdlib.h>
#include <string.h>

#include "Core/CoreC.h"
#include "Core/HLE/HLECalls.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"

#define MAX_ARGS 8

typedef struct
{
	int type;
	u32 data[MIPS_ACTION_DATA];
} action_t;

typedef struct
{
	u32 func;
	int argc;
	u32 args[MAX_ARGS];
	action_t action;
} call_t;

/* On the guest's stack for each call, with the arguments behind it, and for the return from the
 * system call at the end. */
typedef struct
{
	u32 next_off;
	u32 func;         /* or ra */
	u32 action;       /* or v0 */
	u32 argc;         /* or v1 */
} frame_t;

#define LAST_CALL 0xFFFFFFFF

static const mips_action_type_t **types;
static int type_count;
static int type_capacity;

/* No need to save state, always flushed at a syscall end. */
static call_t *enqueued;
static int enqueued_count;
static int enqueued_capacity;

/* Does need to be saved, referenced by the stack. */
static action_t *actions;
static int action_count;
static int action_capacity;

/* False, with nothing changed, if there is no memory. */
static bool reserve(void **items, int *capacity, int count, size_t size)
{
	int more = *capacity ? *capacity : 16;
	void *grown;

	if (count <= *capacity)
		return true;
	while (more < count)
		more *= 2;
	grown = realloc(*items, more * size);
	if (!grown)
		return false;
	*items    = grown;
	*capacity = more;
	return true;
}

int mips_action_register(const mips_action_type_t *type)
{
	mips_action_restore(type_count, type);
	return type_count - 1;
}

void mips_action_restore(int id, const mips_action_type_t *type)
{
	if (id < 0 || id >= 0x10000 || !reserve((void **)&types, &type_capacity, id + 1, sizeof(*types)))
		return;
	while (type_count <= id)
		types[type_count++] = NULL;
	types[id] = type;
}

void mips_action_clear(void)
{
	free((void *)types);
	types         = NULL;
	type_count    = 0;
	type_capacity = 0;
}

static const mips_action_type_t *type_of(const action_t *action)
{
	return action->type >= 0 && action->type < type_count ? types[action->type] : NULL;
}

void hleEnqueueCall(u32 func, int argc, const u32 *argv, int action, const u32 *data)
{
	call_t *call;

	if (!reserve((void **)&enqueued, &enqueued_capacity, enqueued_count + 1, sizeof(*enqueued)))
		return;
	call = &enqueued[enqueued_count++];
	memset(call, 0, sizeof(*call));
	call->func = func;
	call->argc = argc < MAX_ARGS ? argc : MAX_ARGS;
	memcpy(call->args, argv, call->argc * sizeof(u32));
	call->action.type = action;
	if (action != MIPS_ACTION_NONE)
		memcpy(call->action.data, data, sizeof(call->action.data));
	hle_calls_queued();
}

static frame_t *stack_at(u32 sp)
{
	return (frame_t *)GetPointerWriteUnchecked(sp);
}

/* Whether there is another one where this one points. */
static bool has_next(u32 sp)
{
	const u32 off = stack_at(sp)->next_off;

	return off != 0 && (off & 0xF) == 0 && IsValidAddress(sp + off);
}

void hle_calls_flush(void)
{
	u32 sp = currentMIPS->r[MIPS_REG_SP];
	frame_t *stack;
	int i;

	VERBOSE_LOG(LOG_HLE, "Flushing %d HLE mips calls, sp=%08x", enqueued_count, sp);
	if (enqueued_count == 0)
		return;

	/* First, we'll add a marker for the final return. */
	sp -= sizeof(*stack);
	stack           = stack_at(sp);
	stack->next_off = LAST_CALL;
	stack->func     = mips_pc();
	stack->action   = currentMIPS->r[MIPS_REG_V0];
	stack->argc     = currentMIPS->r[MIPS_REG_V1];

	/* Now we'll set up the first in the chain. */
	mips_set_pc(enqueued[0].func);
	currentMIPS->r[MIPS_REG_RA] = HLEMipsCallReturnAddress();
	for (i = 0; i < enqueued[0].argc; i++)
		currentMIPS->r[MIPS_REG_A0 + i] = enqueued[0].args[i];

	/* For stack info, process the first enqueued call last, so we run it first.
	 * We don't actually need to store 0's args, but keep it consistent. */
	for (i = enqueued_count - 1; i >= 0; i--)
	{
		const call_t *call = &enqueued[i];
		const u32 size     = ((u32)(call->argc * sizeof(u32) + sizeof(*stack)) + 0xF) & ~0xF;

		sp -= size;
		stack           = stack_at(sp);
		stack->next_off = size;
		stack->func     = call->func;
		stack->action   = (u32)MIPS_ACTION_NONE;
		stack->argc     = call->argc;
		memcpy(stack + 1, call->args, call->argc * sizeof(u32));
		if (call->action.type != MIPS_ACTION_NONE && reserve((void **)&actions, &action_capacity, action_count + 1, sizeof(*actions)))
		{
			stack->action           = action_count;
			actions[action_count++] = call->action;
		}
	}
	enqueued_count = 0;
	currentMIPS->r[MIPS_REG_SP] = sp;

	DEBUG_LOG(LOG_HLE, "Executing HLE mips call at %08x, sp=%08x", mips_pc(), sp);
}

static void corrupt_stack(u32 sp)
{
	ERROR_LOG(LOG_HLE, "Corrupt stack on HLE mips call return at %08x", sp);
	SET_CORE_STATE(CORE_RUNTIME_ERROR);
	hleNoLogVoid();
}

void HLEReturnFromMipsCall(void)
{
	u32 sp = currentMIPS->r[MIPS_REG_SP];
	frame_t *stack;
	u32 i;

	/* At this point, we may have another mips call to run, or be at the end... */
	if (!IsValid4AlignedRange(sp, sizeof(*stack)) || !has_next(sp))
	{
		corrupt_stack(sp);
		return;
	}

	stack = stack_at(sp);
	if (stack->action < (u32)action_count)
	{
		/* It can enqueue more, which adds another layer on the stack after this. */
		const action_t action          = actions[stack->action];
		const mips_action_type_t *type = type_of(&action);
		mips_result_t result;
		u32 last                       = sp;

		actions[stack->action].type = MIPS_ACTION_NONE;
		/* The saved v0/v1 are at the end. */
		while (has_next(last))
			last += stack_at(last)->next_off;
		if (stack_at(last)->next_off != LAST_CALL)
		{
			corrupt_stack(last);
			return;
		}

		if (type)
		{
			result.v0 = stack_at(last)->action;
			result.v1 = stack_at(last)->argc;
			type->run(action.data, &result);
			stack_at(last)->action = result.v0;
			stack_at(last)->argc   = result.v1;
		}
	}

	sp   += stack->next_off;
	stack = stack_at(sp);

	if (stack->next_off == LAST_CALL)
	{
		/* We're done.  Grab the HLE result's v0/v1 and return from the syscall. */
		mips_set_pc(stack->func);
		currentMIPS->r[MIPS_REG_V0] = stack->action;
		currentMIPS->r[MIPS_REG_V1] = stack->argc;
		currentMIPS->r[MIPS_REG_SP] = sp + sizeof(*stack);

		for (i = 0; i < (u32)action_count && actions[i].type == MIPS_ACTION_NONE; i++)
			;
		if (i == (u32)action_count)
			action_count = 0;

		VERBOSE_LOG(LOG_HLE, "Finished HLE mips calls, v0=%08x, sp=%08x", currentMIPS->r[MIPS_REG_V0], currentMIPS->r[MIPS_REG_SP]);
		hleNoLogVoid();
		return;
	}

	/* Alright, we have another to call. */
	hleSkipDeadbeef();
	mips_set_pc(stack->func);
	currentMIPS->r[MIPS_REG_SP] = sp;
	currentMIPS->r[MIPS_REG_RA] = HLEMipsCallReturnAddress();
	for (i = 0; i < stack->argc && i < MAX_ARGS; i++)
		currentMIPS->r[MIPS_REG_A0 + i] = ((const u32 *)(stack + 1))[i];
	DEBUG_LOG(LOG_HLE, "Executing next HLE mips call at %08x, sp=%08x", mips_pc(), sp);
	hleNoLogVoid();
}

void hle_calls_do_state(PointerWrap *p)
{
	const int count = state_count(p, action_count, sizeof(int));
	int i;

	if (state_loading(p))
	{
		action_count = 0;
		if (!reserve((void **)&actions, &action_capacity, count, sizeof(*actions)))
		{
			state_fail(p);
			return;
		}
		if (count > 0)
			memset(actions, 0, count * sizeof(*actions));
		action_count = count;
	}
	for (i = 0; i < count && !state_failed(p); i++)
	{
		const mips_action_type_t *type;

		STATE_DO(p, actions[i].type);
		if (actions[i].type == MIPS_ACTION_NONE)
			continue;
		type = type_of(&actions[i]);
		if (!type)
		{
			ERROR_LOG(LOG_SaveState, "Unable to load state: unknown action type %d", actions[i].type);
			state_fail(p);
			return;
		}
		type->do_state(p, actions[i].data);
	}
}

void hle_calls_shutdown(void)
{
	free(enqueued);
	free(actions);
	enqueued          = NULL;
	enqueued_count    = 0;
	enqueued_capacity = 0;
	actions           = NULL;
	action_count      = 0;
	action_capacity   = 0;
}
