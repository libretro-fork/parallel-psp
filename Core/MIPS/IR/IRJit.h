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

/* The blocks of IR, and the jit that they are run by or made into machine code for. The first instruction of a block
 * is replaced in memory by one that has where its IR is, or where its code is with an IR jit. */

#pragma once

#include "Core/MIPS/IR/IRInst.h"

struct PointerWrap;

typedef struct IRBlock
{
	/* In the array that has the instructions of all blocks */
	u32 arenaOffset;
	/* In the native code, -1 without any */
	int nativeOffset;
	/* 0 once it isn't valid any more */
	u32 origAddr;
	u32 origSize;
	u32 origFirstOpcode;
	u32 numIRInstructions;
	/* Its first instruction is back in memory for now. */
	bool takenOut;
} IRBlock;

/* An IR jit. All get its self, and the number of a block. */
typedef struct ir_native
{
	void *self;
	/* False if there is no space for it: all blocks go, and it is asked again. */
	bool (*compile)(void *self, int block);
	/* The block is in memory by now. */
	void (*finalize)(void *self, int block);
	void (*invalidate)(void *self, int block);
	void (*clear)(void *self);
} ir_native_t;

#ifdef __cplusplus
extern "C" {
#endif

/* native is NULL for the interpreter. Those of an IR jit call the rest of these. */
void ir_jit_init(const ir_native_t *native);
void ir_jit_shutdown(void);
void ir_jit_compile(u32 address);
void ir_jit_clear(void);
void ir_jit_invalidate(u32 address, u32 length);
u32 ir_jit_original_op(u32 op);
void ir_jit_do_state(struct PointerWrap *p);
void ir_jit_take_out_blocks(void);
void ir_jit_put_back_blocks(void);

int ir_blocks_count(void);
/* NULL if there is no such block. */
IRBlock *ir_block_get(int block);
/* Until the next one is compiled */
const IRInst *ir_block_instructions(const IRBlock *block);
/* The valid one that starts there, -1 if there is none */
int ir_block_at(u32 address);

#ifdef __cplusplus
}
#endif
