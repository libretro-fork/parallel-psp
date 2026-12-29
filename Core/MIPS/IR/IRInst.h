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

/* This IR refers implicitly to the MIPS register set and is simple to interpret. It gets rid of a lot of MIPS
 * idiosyncrasies that make things tricky, like delay slots, and is very suitable for translation into other IRs or
 * machine code. */

#pragma once

#include <stddef.h>
#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"
#include "Core/MIPS/MIPSC.h"

typedef enum IROp
{
#define X(name, text, types, flags) IROP_##name,
#include "Core/MIPS/IR/IROps.h"
#undef X
	IROP_COUNT
} IROp;

typedef enum IRComparison
{
	IRCOMP_Greater,
	IRCOMP_GreaterEqual,
	IRCOMP_Less,
	IRCOMP_LessEqual,
	IRCOMP_Equal,
	IRCOMP_NotEqual
} IRComparison;

/* Some common vec4 constants. */
enum
{
	VEC4_AllZERO,
	VEC4_AllONE,
	VEC4_AllMinusONE,
	VEC4_Set_1000,
	VEC4_Set_0100,
	VEC4_Set_0010,
	VEC4_Set_0001
};

/* As in FCR31 */
enum
{
	IRROUND_RINT_0 = 0,
	IRROUND_CAST_1 = 1,
	IRROUND_CEIL_2 = 2,
	IRROUND_FLOOR_3 = 3
};

enum
{
	IRFCMP_False = 0,
	IRFCMP_EitherUnordered,
	IRFCMP_EqualOrdered,      /* eq,  seq (equal, ordered) */
	IRFCMP_EqualUnordered,    /* ueq, ngl (equal, unordered) */
	IRFCMP_LessOrdered,       /* olt, lt (less than, ordered) */
	IRFCMP_LessUnordered,     /* ult, nge (less than, unordered) */
	IRFCMP_LessEqualOrdered,  /* ole, le (less equal, ordered) */
	IRFCMP_LessEqualUnordered /* ule, ngt (less equal, unordered) */
};

typedef u8 IRReg;

enum
{
	IRTEMP_0 = 192,
	IRTEMP_1,
	IRTEMP_2,
	IRTEMP_3,
	IRTEMP_LHS,      /* Reserved for use in branches */
	IRTEMP_RHS,      /* Reserved for use in branches */
	IRTEMP_LR_ADDR,  /* These are reserved for left/right loads and stores. */
	IRTEMP_LR_VALUE,
	IRTEMP_LR_MASK,
	IRTEMP_LR_SHIFT,

	IRVTEMP_PFX_S = 224 - 32, /* Relative to the FP regs */
	IRVTEMP_PFX_T = 228 - 32,
	IRVTEMP_PFX_D = 232 - 32,
	IRVTEMP_0 = 236 - 32,

	/* Hacky way to get to other state */
	IRREG_VFPU_CTRL_BASE = 208,
	IRREG_VFPU_CC = 211,
	IRREG_LO = 242, /* offset of lo in MIPSState / 4 */
	IRREG_HI = 243,
	IRREG_FCR31 = 244,
	IRREG_FPCOND = 245,
	IRREG_LLBIT = 250,

	IRREG_INVALID = 255
};

enum
{
	/* dest is read, not written. */
	IRFLAG_SRC3 = 0x0001,
	/* dest is read and written (i.e. it is changed.) */
	IRFLAG_SRC3DST = 0x0002,
	/* Exit instruction (maybe conditional.) */
	IRFLAG_EXIT = 0x0004,
	/* Instruction like Interpret which may read anything, but not an exit. */
	IRFLAG_BARRIER = 0x0008
};

typedef struct IRMeta
{
	const char *name;
	char types[5]; /* GGG */
	u32 flags;
} IRMeta;

/* 64 bits. */
typedef struct IRInst
{
	u8 op;
	IRReg dest; /* Or a third source: see IRFLAG_SRC3. */
	IRReg src1;
	IRReg src2;
	u32 constant;
} IRInst;

/* What instructions are written to. Its memory is kept for the next block. */
typedef struct ir_code
{
	IRInst *inst;
	int count;
	int size;
} ir_code_t;

typedef struct IROptions
{
	bool unalignedLoadStore;
	bool unalignedLoadStoreVec4;
	bool preferVec4;
	bool preferVec4Dot;
	bool optimizeForInterpreter;
	bool fastMemory;
} IROptions;

#ifdef __cplusplus
extern "C" {
#endif

/* By IROP_* */
extern const IRMeta ir_meta[IROP_COUNT];

/* Makes room for that many. False without memory for it. */
bool ir_code_reserve(ir_code_t *code, int count);
void ir_code_free(ir_code_t *code);

#ifdef __cplusplus
}
#endif

static INLINE void ir_write_inst(ir_code_t *code, IRInst inst)
{
	if (code->count < code->size || ir_code_reserve(code, code->count + 1))
		code->inst[code->count++] = inst;
}

static INLINE void ir_write(ir_code_t *code, int op, int dest, int src1, int src2, u32 constant)
{
	IRInst inst;

	inst.op = (u8)op;
	inst.dest = (IRReg)dest;
	inst.src1 = (IRReg)src1;
	inst.src2 = (IRReg)src2;
	inst.constant = constant;
	ir_write_inst(code, inst);
}
