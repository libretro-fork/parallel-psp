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

#include "Common/Data/Collections/Pool.h"
#include "Common/Data/Hash/CityHash64.h"
#include "Core/ConfigC.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MIPS/MIPSAnalyst.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MemMapC.h"

#define SP_DOWN(op) (((op) & 0xFFFF8000) == 0x27BD8000) /* addiu sp, sp, -X */
#define SP_UP(op)   (((op) & 0xFFFF8000) == 0x27BD0000) /* addiu sp, sp, +X */
#define IS_J(op)    (((op) & 0xFC000000) == 0x08000000) /* j X */

typedef struct
{
	u32 start;
	u32 size;
	u64 hash;
} function_t;

enum
{
	USAGE_CLOBBERED,
	USAGE_INPUT,
	USAGE_UNKNOWN
};

/* The CPU thread's. */
static function_t *functions;
static int function_count;
static int function_capacity;

static u32 branch_target(u32 addr, u32 op)
{
	return addr + 4 + (u32)((s32)(s16)(op & 0xFFFF) * 4);
}

u32 mips_jump_target(u32 addr)
{
	const u32 op    = mips_instruction_at(addr, true);
	const u64 flags = op ? mips_op_flags(op) : 0;

	if ((flags & IS_JUMP) && (flags & IN_IMM26))
		return (addr & 0xF0000000) | ((op & 0x03FFFFFF) << 2);
	return INVALIDTARGET;
}

/* Ignores bltzal/etc. instructions that change RA. */
static u32 branch_target_no_ra(u32 addr, u32 op)
{
	const u64 flags = op ? mips_op_flags(op) : 0;

	return (flags & IS_CONDBRANCH) && !(flags & OUT_RA) ? branch_target(addr, op) : INVALIDTARGET;
}

/* As long as addr is aligned, this will only return aligned addresses. */
u32 mips_sure_branch_target(u32 addr)
{
	const u32 op    = mips_instruction_at(addr, true);
	const u64 flags = op ? mips_op_flags(op) : 0;
	bool sure       = false;
	bool taken      = false;

	if (!(flags & IS_CONDBRANCH) || (flags & (IN_FPUFLAG | IS_VFPU)))
		return INVALIDTARGET;

	switch (flags & CONDTYPE_MASK)
	{
	case CONDTYPE_EQ:
		sure  = MIPS_GET_RS(op) == MIPS_GET_RT(op);
		taken = true;
		break;
	case CONDTYPE_NE:
		sure  = MIPS_GET_RS(op) == MIPS_GET_RT(op);
		break;
	case CONDTYPE_LEZ:
	case CONDTYPE_GEZ:
		sure  = MIPS_GET_RS(op) == MIPS_REG_ZERO;
		taken = true;
		break;
	case CONDTYPE_LTZ:
	case CONDTYPE_GTZ:
		sure  = MIPS_GET_RS(op) == MIPS_REG_ZERO;
		break;
	default:
		break;
	}

	if (!sure)
		return INVALIDTARGET;
	return taken ? branch_target(addr, op) : addr + 8;
}

/* Only can ever output a single reg. */
static enum MIPSGPReg out_reg(u32 op, u64 flags)
{
	if (flags & OUT_RT)
		return MIPS_GET_RT(op);
	if (flags & OUT_RD)
		return MIPS_GET_RD(op);
	if (flags & OUT_RA)
		return MIPS_REG_RA;
	return MIPS_REG_INVALID;
}

static bool reads_reg(u32 op, u64 flags, enum MIPSGPReg reg)
{
	/* rdpgpr is the one that reads rd, which has no flag. */
	if ((op & 0xFFE00000) == 0x41400000 && MIPS_GET_RD(op) == reg)
		return true;
	return ((flags & IN_RS) && MIPS_GET_RS(op) == reg) || ((flags & IN_RT) && MIPS_GET_RT(op) == reg);
}

bool mips_delay_slot_nice_reg(u32 branch, u32 op, enum MIPSGPReg reg1, enum MIPSGPReg reg2)
{
	const u64 flags          = mips_op_flags(op);
	const enum MIPSGPReg out = out_reg(op, flags);

	if (flags & IS_CONDBRANCH)
		return false;
	/* $0 is never an out reg, it's always 0. */
	if (out != MIPS_REG_ZERO && (out == reg1 || out == reg2))
		return false;
	/* If the branch is an "and link" branch, check the delay slot for RA. */
	if (mips_op_flags(branch) & OUT_RA)
		return out != MIPS_REG_RA && !reads_reg(op, flags, MIPS_REG_RA);
	return true;
}

bool mips_delay_slot_nice_vfpu(u32 op)
{
	return !(mips_op_flags(op) & (IS_CONDBRANCH | OUT_VFPU_CC));
}

bool mips_delay_slot_nice_fpu(u32 op)
{
	return !(mips_op_flags(op) & (IS_CONDBRANCH | OUT_FPUFLAG));
}

bool mips_is_syscall(u32 op)
{
	/* Syscalls look like this: 0000 00-- ---- ---- ---- --00 1100 */
	return (op >> 26) == 0 && (op & 0x3f) == 12;
}

/* Of a register that has flags of its own, or one of the 32. */
static int register_usage(enum MIPSGPReg reg, u32 addr, int instrs)
{
	const u32 start  = addr;
	u32 end          = addr + instrs * sizeof(u32);
	bool can_clobber = true;
	u64 in_flag      = 0;
	u64 out_flag     = 0;
	/* Whether those with the flag write all of it, and always */
	bool whole       = true;

	switch (reg)
	{
	case MIPS_REG_HI:
		in_flag  = IN_HI;
		out_flag = OUT_HI;
		break;
	case MIPS_REG_LO:
		in_flag  = IN_LO;
		out_flag = OUT_LO;
		break;
	case MIPS_REG_FPCOND:
		in_flag  = IN_FPUFLAG;
		out_flag = OUT_FPUFLAG;
		/* ctc1 can be to another. */
		whole    = false;
		break;
	case MIPS_REG_VFPUCC:
		in_flag  = IN_VFPU_CC;
		out_flag = OUT_VFPU_CC;
		/* vcmp writes the bits of its lanes, mtv and vmtvc can be to another. */
		whole    = false;
		break;
	case MIPS_REG_RA:
		out_flag = OUT_RA;
		break;
	default:
		break;
	}

	for (; addr < end; addr += 4)
	{
		const u32 op    = mips_instruction_at(addr, true);
		const u64 flags = mips_op_flags(op);

		/* Yes, used. */
		if ((flags & in_flag) || reads_reg(op, flags, reg))
			return USAGE_INPUT;

		/* Clobbered, so not used. */
		if ((flags & out_flag) || ((flags & OUT_RT) && MIPS_GET_RT(op) == reg) ||
				((flags & OUT_RD) && MIPS_GET_RD(op) == reg))
			return can_clobber && whole && (in_flag || !(flags & IS_CONDMOVE)) ? USAGE_CLOBBERED : USAGE_UNKNOWN;

		/* Bail early if we hit a branch (could follow each path for continuing?) */
		if (flags & (IS_CONDBRANCH | IS_JUMP))
		{
			/* Still need to check the delay slot (so end after it.)
			 * We'll assume likely are taken. */
			end = addr + 8;
			/* The reason for the start != addr check is that we compile delay slots before branches.
			 * That means if we're starting at the branch, it's not safe to allow the delay slot
			 * to clobber, since it might have already been compiled.
			 * As for LIKELY, we don't know if it'll run the branch or not. */
			can_clobber = !(flags & LIKELY) && start != addr;
		}
	}
	return USAGE_UNKNOWN;
}

bool mips_is_register_used(enum MIPSGPReg reg, u32 addr, int instrs)
{
	return register_usage(reg, addr, instrs) == USAGE_INPUT;
}

bool mips_is_register_clobbered(enum MIPSGPReg reg, u32 addr, int instrs)
{
	return register_usage(reg, addr, instrs) == USAGE_CLOBBERED;
}

void mips_functions_reset(void)
{
	free(functions);
	functions         = NULL;
	function_count    = 0;
	function_capacity = 0;
}

/* end is that of the last instruction. */
static void add_function(u32 start, u32 end)
{
	if (function_count == function_capacity)
	{
		const int capacity = function_capacity ? function_capacity * 2 : 256;
		function_t *more   = (function_t *)realloc(functions, capacity * sizeof(*functions));

		if (!more)
			return;
		functions         = more;
		function_capacity = capacity;
	}
	functions[function_count].start = start;
	functions[function_count].size  = end - start + 4;
	functions[function_count].hash  = 0;
	function_count++;
}

static u32 jump_or_branch(u32 addr, u32 op)
{
	const u32 target = branch_target_no_ra(addr, op);

	return target == INVALIDTARGET && IS_J(op) ? mips_jump_target(addr) : target;
}

/* The last jump after an address that goes back to the known part of a function, or INVALIDTARGET. */
static u32 find_jumpback(u32 from, u32 known_start, u32 known_end)
{
	/* Maybe a bit high... just to make sure we don't get confused by recursive tail recursion. */
	const u32 max_func_size = 0x20000;
	const u32 max_ahead     = 0x1000;
	/* Code might jump halfway up to before from, but after known_end.
	 * In that area, there could be another jump up to the valid range.
	 * So we track that for a second scan. */
	u32 closest             = INVALIDTARGET;
	u32 closest_target      = from;
	/* We assume the furthest jumpback is within the func. */
	u32 furthest            = INVALIDTARGET;
	u32 end, addr;

	if (from > known_end + max_func_size)
		return INVALIDTARGET;

	end = from + ClampValidSizeAt(from, max_ahead);
	for (addr = from; addr < end; addr += 4)
	{
		const u32 op     = mips_instruction_at(addr, true);
		const u32 target = jump_or_branch(addr, op);

		if (target != INVALIDTARGET)
		{
			/* Only if it comes back up to known code within this func. */
			if (target >= known_start && target <= known_end)
				furthest = addr;
			/* But if it jumps above from, we should scan that area too... */
			if (target < closest_target && target < from && target > known_end)
			{
				closest        = addr;
				closest_target = target;
			}
		}
		if (op == MIPS_MAKE_JR_RA())
			break;
	}

	if (closest != INVALIDTARGET && furthest == INVALIDTARGET)
		for (addr = closest_target; addr < from; addr += 4)
		{
			const u32 target = jump_or_branch(addr, mips_instruction_at(addr, true));

			if (target != INVALIDTARGET && target >= known_start && target <= known_end)
				return closest;
		}

	return furthest;
}

/* Whether there is such a jump, which the function then goes on until. */
static bool goes_on(u32 *furthest, u32 target, u32 start, u32 addr, u32 known_end)
{
	const u32 jumpback = find_jumpback(target, start, known_end);

	if (jumpback == INVALIDTARGET || jumpback <= addr || jumpback <= known_end)
		return false;
	*furthest = jumpback;
	return true;
}

void mips_functions_scan(u32 from, u32 to)
{
	/* If a jump that far isn't in a stackless leaf, assume not a tail call. */
	const u32 max_jump_forward = 128;
	u32 start                  = from;
	/* The last address that is still the function's. */
	u32 furthest               = 0;
	bool looking               = false;
	bool decreased_sp          = false;
	u32 addr;

	for (addr = from; addr < to; addr += 4)
	{
		const u32 op     = mips_instruction_at(addr, true);
		const u32 target = branch_target_no_ra(addr, op);
		bool leaves      = false;
		bool end         = false;

		if (target != INVALIDTARGET)
		{
			if (target > furthest)
				furthest = target;
		}
		else if (IS_J(op))
		{
			const u32 jump = mips_jump_target(addr);

			/* Check for a tail call.  Might not even have a jr ra. */
			if (jump != INVALIDTARGET && jump < start)
				leaves = true;
			else if (jump != INVALIDTARGET && jump > addr && jump > furthest)
			{
				/* If it's a nearby forward jump, look for the stack in the delay slot. */
				if (jump <= addr + max_jump_forward && decreased_sp && !SP_UP(mips_instruction_at(addr + 4, true)))
				{
					furthest = jump;
					continue;
				}

				/* A jump later.  Probably tail, but let's check if it jumps back.
				 * We use + 8 here in case it jumps right back to the delay slot.  We'll consider that inside the func. */
				leaves = !goes_on(&furthest, jump, start, addr, furthest ? furthest : addr + 8);
			}
		}
		/* If a branch goes to the jr ra, it's still ending here. */
		if (op == MIPS_MAKE_JR_RA())
			leaves = true;
		if (leaves)
		{
			if (furthest > addr)
			{
				looking = true;
				addr   += 4;
			}
			else
				end = true;
		}

		if (SP_DOWN(op))
			decreased_sp = true;
		else if (SP_UP(op))
			decreased_sp = false;
		/* Skip nop padding at the beginning of functions (alignment?) */
		if (op == MIPS_MAKE_NOP() && start == addr)
			start += 4;

		if (looking && addr >= furthest)
		{
			u32 sure = mips_sure_branch_target(addr);

			/* Regular j only, jals are to new funcs. */
			if (sure == INVALIDTARGET && IS_J(op))
				sure = mips_jump_target(addr);

			if (sure != INVALIDTARGET && sure < addr)
				end = true;
			/* Okay, we have a downward jump.  Might be an else or a tail call...
			 * If there's a jump back upward in spitting distance of it, it's an else. */
			else if (sure != INVALIDTARGET)
				goes_on(&furthest, sure, start, addr, furthest ? furthest : addr);
		}

		if (end)
		{
			add_function(start, addr + 4);
			furthest     = 0;
			addr        += 4;
			looking      = false;
			decreased_sp = false;
			start        = addr + 4;
		}
	}
}

void mips_functions_forget(u32 from, u32 to)
{
	int kept = 0;
	int i;

	for (i = 0; i < function_count; i++)
		if (functions[i].start < from || functions[i].start >= to)
			functions[kept++] = functions[i];
	function_count = kept;

	replacements_restore(from, to);
}

/* The hashes are of the instructions without immediates, as relocations change them. Functions with a
 * block of the jit's in them keep what they have. */
static void hash_functions(void)
{
	u32 *buffer  = NULL;
	u32 capacity = 0;
	int i;

	for (i = 0; i < function_count; i++)
	{
		function_t *f   = &functions[i];
		const u32 count = f->size / 4;
		u32 k;

		if (!IsValidRange(f->start, f->size))
			continue;
		if (count > capacity)
		{
			u32 *more = (u32 *)pool_resize(buffer, count * 2 * sizeof(u32));

			if (!more)
				break;
			buffer   = more;
			capacity = count * 2;
		}

		for (k = 0; k < count; k++)
		{
			u32 op = mips_instruction_at(f->start + k * 4, true);
			u64 flags;

			if (MIPS_IS_EMUHACK(op))
				break;
			flags = mips_op_flags(op);
			if (flags & IN_IMM16)
				op &= ~0xFFFF;
			if (flags & IN_IMM26)
				op &= ~0x03FFFFFF;
			buffer[k] = op;
		}
		if (k == count)
			f->hash = city_hash64(buffer, count * sizeof(u32));
	}
	pool_free(buffer);
}

void mips_functions_replace(void)
{
	int i;

	hash_functions();
	for (i = 0; i < function_count; i++)
		replace_function(functions[i].start, functions[i].hash, functions[i].size);
}
