/* Copyright (c) 2021- PPSSPP Project.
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

/* What the recompilers for pixels and for texels have in common */

#include <boolean.h>
#include <retro_atomic.h>

#include "ppsspp_config.h"

#include "Common/CodeSpace.h"
#include "Common/Math/simd.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The only one there is */
#if PPSSPP_ARCH(AMD64) && !PPSSPP_PLATFORM(UWP)
#define HAVE_SOFT_JIT
#endif

#if PPSSPP_ARCH(AMD64) && PPSSPP_PLATFORM(WINDOWS) && (defined(_MSC_VER) || defined(__clang__) || defined(__INTEL_COMPILER))
#define SOFTRAST_CALL __vectorcall
#define SOFTRAST_VECTORCALL 1
#else
#define SOFTRAST_CALL
#define SOFTRAST_VECTORCALL 0
#endif

/* Windows without __vectorcall (GCC, as in MinGW builds) passes a vector argument by reference: its
 * address goes where the register would have been, in the integer register or stack slot of its
 * position. The jitted functions want it in its XMM register, as __vectorcall puts it. */
#define SOFTRAST_VECTOR_ARGS_BY_REF (PPSSPP_ARCH(AMD64) && PPSSPP_PLATFORM(WINDOWS) && !SOFTRAST_VECTORCALL)

/* Compiled functions by an ID, open addressed and insert-only. One thread (the GPU thread) inserts
 * and clears; any thread looks up without locking. It's cleared only while no other thread looks up,
 * since that also goes with freeing the code. */
#define SOFT_JIT_SLOTS 4096

typedef struct soft_jit_slot_t
{
	/* Written before the value is published */
	u64 key;
	retro_atomic_ptr_t value;
} soft_jit_slot_t;

/* IDs of functions that were missing where they couldn't be compiled: that waits for the GPU thread. If there
 * are more, they come again. */
#define SOFT_JIT_WAITING 32
#define SOFT_JIT_ID_SIZE 80

typedef struct soft_jit_waiting_t
{
	retro_atomic_int_t state;
	u64 id[SOFT_JIT_ID_SIZE / 8];
} soft_jit_waiting_t;

typedef struct soft_jit_t
{
	code_space_t space;
	soft_jit_slot_t slots[SOFT_JIT_SLOTS];
	int count;
	soft_jit_waiting_t waiting[SOFT_JIT_WAITING];
	/* Changes whenever the code space is cleared, which frees all functions there were. */
	retro_atomic_int_t clear_generation;
} soft_jit_t;

bool soft_jit_init(soft_jit_t *jit);
void soft_jit_free(soft_jit_t *jit);
void soft_jit_clear(soft_jit_t *jit);
/* Compiles for an ID, unless there is one already */
typedef void (*soft_jit_compile_t)(const void *id);
/* Whether there is one for the key, which is NULL if it couldn't be compiled */
bool soft_jit_get(soft_jit_t *jit, u64 key, void **func);
/* The same, but what's missing is compiled with a binner, after what it has was drawn, and without one that's for later.
 * NULL then. */
void *soft_jit_find(soft_jit_t *jit, u64 key, const void *id, size_t id_size, void *binner, soft_jit_compile_t compile);
/* Compiles what was missing. */
void soft_jit_flush(soft_jit_t *jit, size_t id_size, soft_jit_compile_t compile);
/* GPU thread */
void soft_jit_insert(soft_jit_t *jit, u64 key, const void *func);
/* Whether it's better to clear it before there is more: space is how many bytes that could be. */
bool soft_jit_full(const soft_jit_t *jit, size_t space);

/* BinManager.cpp: draws all there is, and waits for that. */
void soft_jit_flush_binner(void *binner);

#ifdef HAVE_SOFT_JIT

/* What a register is for */
enum {
	FLAG_GEN = 0x0100,
	FLAG_TEMP = 0x1000,

	VEC_ZERO = 0x0000,
	VEC_RESULT = 0x0001,
	VEC_RESULT1 = 0x0002,
	VEC_U1 = 0x0003,
	VEC_V1 = 0x0004,
	VEC_INDEX = 0x0005,
	VEC_INDEX1 = 0x0006,

	GEN_SRC_ALPHA = 0x0100,
	GEN_ID = 0x0101,
	GEN_STENCIL = 0x0103,
	GEN_COLOR_OFF = 0x0104,
	GEN_DEPTH_OFF = 0x0105,
	GEN_RESULT = 0x0106,
	GEN_SHIFTVAL = 0x0107,

	GEN_ARG_X = 0x0180,
	GEN_ARG_Y = 0x0181,
	GEN_ARG_Z = 0x0182,
	GEN_ARG_FOG = 0x0183,
	GEN_ARG_ID = 0x0184,
	GEN_ARG_U = 0x0185,
	GEN_ARG_V = 0x0186,
	GEN_ARG_TEXPTR = 0x0187,
	GEN_ARG_BUFW = 0x0188,
	GEN_ARG_LEVEL = 0x0189,
	GEN_ARG_TEXPTR_PTR = 0x018A,
	GEN_ARG_BUFW_PTR = 0x018B,
	GEN_ARG_LEVELFRAC = 0x018C,
	VEC_ARG_COLOR = 0x0080,
	VEC_ARG_MASK = 0x0081,
	VEC_ARG_U = 0x0082,
	VEC_ARG_V = 0x0083,
	VEC_ARG_S = 0x0084,
	VEC_ARG_T = 0x0085,
	VEC_FRAC = 0x0086,

	VEC_TEMP0 = 0x1000,
	VEC_TEMP1 = 0x1001,
	VEC_TEMP2 = 0x1002,
	VEC_TEMP3 = 0x1003,
	VEC_TEMP4 = 0x1004,
	VEC_TEMP5 = 0x1005,

	GEN_TEMP0 = 0x1100,
	GEN_TEMP1 = 0x1101,
	GEN_TEMP2 = 0x1102,
	GEN_TEMP3 = 0x1103,
	GEN_TEMP4 = 0x1104,
	GEN_TEMP5 = 0x1105,
	GEN_TEMP_HELPER = 0x1106,

	VEC_INVALID = 0xFEFF,
	GEN_INVALID = 0xFFFF
};

/* The registers of the function that is compiled: r is one of the emitter's, purpose one of the above. */

/* Its arguments, which are never spilled, and what else there is without saving it. Some args won't fit in regs, this
 * ignores the stack and tracks what's in regs. */
void rc_setup_abi(const int *args, int count);
#define RC_SETUP_ABI(args) rc_setup_abi(args, (int)(sizeof(args) / sizeof((args)[0])))
void rc_reset(void);
/* Add a register for tracking with initial purpose (won't be locked or force retained.) */
void rc_add(int r, int purpose);
/* Find the register with one purpose and change to the other. */
void rc_change(int history, int destiny);
/* Release a previously found or allocated register, setting purpose to invalid. */
void rc_release(int *r, int purpose);
/* Unlock a previously found or allocated register, but try to retain it. */
void rc_unlock(int *r, int purpose);
/* Check if the purpose is currently in a register. */
bool rc_has(int purpose);
/* Return the register for a given purpose (check with rc_has() first if not certainly there.) */
int rc_find(int purpose);
/* Allocate a new register for the given purpose. */
int rc_alloc(int purpose);
/* Force a register to be retained, even if we run short on regs. */
void rc_force_retain(int purpose);
/* Reverse it, and release the register back to invalid. */
void rc_force_release(int purpose);
/* For setting the purpose of a specific reg.  Returns false if it is locked. */
bool rc_change_reg(int r, int purpose);
/* That, and it's retained. */
void rc_take(int r, int purpose);

/* A register that is zero */
int soft_zero_vec(void);

/* Starts a function in the space, saving these registers, and returns how much stack that took.  soft_epilog() ends it and
 * returns where it starts: what wasn't used isn't saved after all. */
int soft_prolog(code_space_t *space, const int *vec, int num_vec, const int *gen, int num_gen);
const u8 *soft_epilog(code_space_t *space);

/* A constant for all lanes, unless *ptr has it already */
void soft_const_8x16(const u8 **ptr, u16 value);
void soft_const_4x32(const u8 **ptr, u32 value);

#endif

#ifdef __cplusplus
}
#endif
