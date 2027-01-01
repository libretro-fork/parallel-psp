/* Copyright (c) 2023- PPSSPP Project.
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

/* Where the IR's registers are while a block is compiled, for the IR jits. There is one thread that compiles. */

#ifndef CORE_MIPS_IR_IR_REG_CACHE_H
#define CORE_MIPS_IR_IR_REG_CACHE_H

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/IR/IRJit.h"

/* All that are in MIPSState, as temporaries count too. The floating-point ones come after 32. */
#define NUM_IR_REGS 256
/* General ones and then those for floating point, which are the vector ones as well. A reg is its number in
 * the emitter, and INVALID_REG there is none. */
#define NUM_NATIVE_REGS 64

/* What a reg is mapped for. It is loaded unless it's MAP_NOINIT. */
#define MAP_INIT 0
#define MAP_DIRTY 1
#define MAP_NOINIT (2 | MAP_DIRTY)

/* Where an IR reg is */
typedef enum reg_loc
{
	LOC_MEM,
	/* Its value is known, and is in no reg. */
	LOC_IMM,
	LOC_REG,
	/* As a pointer to PSP memory */
	LOC_REG_AS_PTR,
	/* Its value is known as well. */
	LOC_REG_IMM,
	LOC_FREG
} reg_loc_t;

typedef struct ir_reg
{
	/* reg_loc_t */
	u8 loc;
	/* -1 if none */
	s8 native;
	/* If the native reg has several, -1 if not */
	s8 lane;
	bool is_static;
	u32 imm;
	/* The instruction that needs it: it isn't spilled for that one. */
	int locked_at;
} ir_reg_t;

typedef struct native_reg
{
	/* The first that it has, IRREG_INVALID if none */
	IRReg ir;
	bool dirty;
	/* The upper half makes it a pointer, and the lower half is the value. */
	bool pointerified;
	/* It's sign-extended. */
	bool normalized;
	int locked_at;
} native_reg_t;

typedef struct ir_regs
{
	/* Four lanes can be in one native reg. */
	bool simd;
	/* PSP memory starts where the lower half of a pointer is 0. */
	bool pointerify;
	const IRBlock *block;
	const IRInst *insts;
	/* The one that is compiled */
	int index;
	ir_reg_t ir[NUM_IR_REGS];
	native_reg_t native[NUM_NATIVE_REGS];
} ir_regs_t;

/* One that always is in the same native reg */
typedef struct static_reg
{
	IRReg ir;
	s8 native;
} static_reg_t;

#ifdef __cplusplus
extern "C" {
#endif

extern ir_regs_t ir_regs;

/* ---- What a CPU has (<CPU>Jit.c) ---- */

/* The first is the stack pointer, which is pointerified at the start of a block if anything is. */
extern const static_reg_t native_statics[];
extern const int native_num_statics;
/* Those that can be mapped, the best first. loc is LOC_REG or LOC_FREG. */
const s8 *native_order(reg_loc_t loc, int *count);
void native_load(int reg, IRReg first, int lanes);
void native_store(int reg, IRReg first, int lanes);
/* To or from a pointer */
void native_adjust_ptr(int reg, bool to_pointer);
/* When what is in reg should be in dest and with that many lanes. False if it has to go through memory. */
bool native_transfer(int reg, int dest, reg_loc_t loc, IRReg first, int lanes, int flags);
void regs_flush_before_call(void);

/* ---- For these ---- */

int native_find_free(reg_loc_t loc);
bool regs_is_read(reg_loc_t loc, IRReg reg);
void native_discard(int reg);
void native_flush(int reg);

/* ---- For the instructions ---- */

/* Before the first block */
void regs_init(bool simd, bool pointerify);
void regs_start(const IRBlock *block);
int regs_offset(IRReg reg);

/* All that an instruction uses, as it uses them */
void regs_map(IRInst inst);
/* And lanes general ones from extra on */
void regs_map_with(IRInst inst, IRReg extra, int lanes, int flags);
/* And a free one for floating point, which lasts until something else is mapped */
int regs_map_with_fpr_temp(IRInst inst);
int regs_map_gpr(IRReg reg, int flags);
int regs_map_gpr_as_pointer(IRReg reg);
int regs_map_fpr(IRReg reg, int flags);
/* Four in one */
int regs_map_vec4(IRReg first, int flags);
/* A general one until the end of the instruction */
int regs_lock_temp(void);

/* IRREG_INVALID for less */
void regs_lock_gpr(IRReg r1, IRReg r2, IRReg r3);
void regs_lock_fpr(IRReg r1, IRReg r2, IRReg r3, IRReg r4);
void regs_unlock_fpr(IRReg r1, IRReg r2, IRReg r3, IRReg r4);

/* Where they are. They have to be mapped. */
int regs_R(IRReg reg);
int regs_RPtr(IRReg reg);
/* All lanes of a vector are in the same one: code that writes them one by one isn't for those. */
int regs_F(IRReg reg);

bool regs_is_fpr_mapped(IRReg reg);
int regs_fpr_lane(IRReg reg);
int regs_fpr_lanes(IRReg reg);
bool regs_is_pointer(IRReg reg);
bool regs_is_imm(IRReg reg);
u32 regs_get_imm(IRReg reg);
void regs_set_imm(IRReg reg, u32 value);
/* A reg that has the value of this one anyway, INVALID_REG if none has */
int regs_try_map_temp_imm(IRReg reg);

/* It was written. */
void regs_mark_dirty(IRReg reg, bool normalized);
void regs_mark_pointer_dirty(IRReg reg);
bool regs_is_normalized(IRReg reg);
/* Sign-extends it, into dest unless that is INVALID_REG. The result is where it is then. */
int regs_normalize(IRReg reg, int dest);

/* They stay where they are for the code that comes next, but don't count as mapped. */
void regs_flush_all(void);
/* As functions */
void regs_write_load_statics(void);
void regs_write_save_statics(void);

#ifdef __cplusplus
}
#endif

#endif
