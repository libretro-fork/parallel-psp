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

/* The blocks of the jits that compile the guest's code straight to the CPU's. The first instruction of a block is
 * replaced in memory by one that has where its code is. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

/* Can probably reduce to 2 now that block continuation is gone. */
#define MAX_JIT_BLOCK_EXITS 4

/* We should be careful not to access these block structures during runtime as they are large.
 * Fine to mess with them at block compile time though. */
typedef struct JitBlock
{
	const u8 *checkedEntry; /* const, we have to translate to writable. */
	const u8 *normalEntry;

	u8 *exitPtrs[MAX_JIT_BLOCK_EXITS];    /* to be able to rewrite the exit jump */
	u32 exitAddress[MAX_JIT_BLOCK_EXITS]; /* 0xFFFFFFFF == unknown */
	/* The next exit to the same address, or one that shares its list */
	int exitNext[MAX_JIT_BLOCK_EXITS];

	u32 originalAddress;
	u32 originalFirstOpcode; /* to be able to restore */

	/* Of the code in memory, with the replaced instructions there */
	u64 compiledHash;
	/* And without, of a load that keeps blocks. 0 marks one not to keep. */
	u64 loadHash;

	u32 codeSize;     /* in bytes */
	u32 originalSize; /* in instructions */

	bool invalid;
	/* Its first instruction is back in memory for now. */
	bool takenOut;
	bool linkStatus[MAX_JIT_BLOCK_EXITS];
} JitBlock;

/* These change the code of the jit: an exit that goes to a block from now on, and a block that isn't to be entered
 * any more. */
typedef void (*jit_link_t)(void *jit, u8 *exit, const u8 *entry);
typedef void (*jit_unlink_t)(void *jit, const u8 *entry, u32 address);

#ifdef __cplusplus
extern "C" {
#endif

/* With the start of the jit's code. False without memory for it. */
bool jit_blocks_init(void *jit, const u8 *code, jit_link_t link, jit_unlink_t unlink);
void jit_blocks_shutdown(void);
bool jit_blocks_exist(void);
/* All go. This doesn't touch their code. */
void jit_blocks_clear(void);
/* They have to go before there can be another. */
bool jit_blocks_full(void);

/* A block for what is about to be compiled, and when it is done */
JitBlock *jit_block_add(u32 address);
void jit_block_finish(JitBlock *block, bool link);

/* NULL if there is none that starts there. */
JitBlock *jit_block_at(u32 address);
/* The one whose code this is, NULL if that is gone. */
const JitBlock *jit_block_of_code(const u8 *code);
/* What was in memory where this is now */
u32 jit_blocks_original_op(u32 op);

void jit_blocks_invalidate(u32 address, u32 length);

/* No jit operations may be run between these calls.
 * Meant to be used to make memory safe for savestates, memcpy, etc. */
void jit_blocks_take_out(void);
void jit_blocks_put_back(void);
/* A savestate load keeps the blocks whose code it leaves as it was. Both take memory with none of the blocks in it, and
 * the addresses that are replaced then as pairs with what was there. The second destroys the blocks that changed or
 * cover a replaced address, and puts back the others. */
void jit_blocks_load_begin(const int *replaced, int count);
void jit_blocks_load_end(const int *replaced, int count);

#ifdef __cplusplus
}
#endif
