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

/* What the jits have in common, for the rest of the core see JitC.h. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/MIPSC.h"

struct PointerWrap;

/* In the guest's instructions */
#define MAX_BLOCK_INSTRUCTIONS 0x4000

/* A jit. These get what jit_set was called with. */
typedef struct jit_ops
{
	void (*destroy)(void *jit);
	void (*run)(void *jit);
	/* The block at that address */
	void (*compile)(void *jit, u32 address);
	void (*clear)(void *jit);
	void (*invalidate)(void *jit, u32 address, u32 length);
	void (*update_fcr31)(void *jit);
	u32 (*original_op)(void *jit, u32 op);
	void (*do_state)(void *jit, struct PointerWrap *p);
	/* Memory without the jit's instructions, and with them again. Nothing is compiled in between. */
	void (*take_out_blocks)(void *jit);
	void (*put_back_blocks)(void *jit);
	/* These are NULL if it has no code of its own. */
	bool (*has_code)(void *jit, const void *code);
	bool (*is_dispatching)(void *jit, const void *code);
	const void *(*crash_handler)(void *jit);
	bool (*describe)(void *jit, const void *code, char *out, size_t size);
} jit_ops_t;

typedef void (*mips_compile_func_t)(void *jit, u32 op);

/* A branch and what is in its delay slot */
typedef struct BranchInfo
{
	u32 compilerPC;
	u32 op;
	u32 delaySlotOp;
	u64 delaySlotInfo;
	bool likely;
	bool andLink;
	/* Update manually if it's not always nice (rs/rt, rs/zero, etc.) */
	bool delaySlotIsNice;
	bool delaySlotIsBranch;
} BranchInfo;

#ifdef __cplusplus
extern "C" {
#endif

/* Has the instruction's function of the jit compile it, one of those by COMPILE_*. */
void mips_compile_op(u32 op, const mips_compile_func_t *functions, void *jit, JitState *js);

/* For a branch at that address */
BranchInfo branch_info(u32 pc, u32 op, bool and_link, bool likely);
/* This seems to be the same for all branch types. */
u32 branch_not_taken_target(const BranchInfo *info);

/* Compiles the block at the pc, for the code of the jits. */
void jit_compile_at_pc(void);

/* The interpreter of the IR */
void ir_jit_create(void);

/* Makes this the jit. */
void jit_set(const jit_ops_t *ops, void *jit);
/* The CPU's own, in its Jit.c or IR/IRNativeJit.c */
void jit_create_native(void);

#ifdef __cplusplus
}
#endif
