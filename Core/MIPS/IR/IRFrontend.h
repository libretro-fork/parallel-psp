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

/* Compiles the guest's code to IR. */

#pragma once

#include "Core/MIPS/IR/IRInst.h"
#include "Core/MIPS/JitCommon/JitState.h"
#include "Core/MIPS/MIPSTables.h"

#ifdef __cplusplus
extern "C" {
#endif

void ir_frontend_init(bool default_prefix, const IROptions *opts);
void ir_frontend_free(void);
/* The block at that address, and how many bytes of the guest's code are in it. It lasts until the next one. */
const ir_code_t *ir_compile(u32 address, u32 *guest_bytes);

#ifdef __cplusplus
}
#endif

/* The rest is for the functions of the guest's instructions, in the files IRComp*.c. */

extern JitState ir_js;
extern IROptions ir_opts;
extern ir_code_t ir_out;

#define X(name) void ir_comp_##name(void *jit, u32 op);
COMPILE_LIST(X)
#undef X

/* What the block writes to registers in an instruction of its own */
static INLINE void ir_emit(int op, int dest, int src1, int src2, u32 constant)
{
	ir_write(&ir_out, op, dest, src1, src2, constant);
}

static INLINE void ir_emit_const(int dest, u32 value)
{
	ir_write(&ir_out, IROP_SetConst, dest, 0, 0, value);
}

void ir_emit_float(int dest, float value);

void ir_flush_prefix(void);
void ir_restore_rounding(void);
void ir_apply_rounding(void);
void ir_update_rounding(void);
void ir_compile_delay_slot(void);
void ir_eat_instruction(u32 op);

#define _RS MIPS_GET_RS(op)
#define _RT MIPS_GET_RT(op)
#define _RD MIPS_GET_RD(op)
#define _FS MIPS_GET_FS(op)
#define _FT MIPS_GET_FT(op)
#define _FD MIPS_GET_FD(op)
#define _SA MIPS_GET_SA(op)
#define _POS  ((op>> 6) & 0x1F)
#define _SIZE ((op>>11) & 0x1F)
#define _IMM16 (signed short)(op & 0xFFFF)
#define _IMM26 (op & 0x03FFFFFF)

/* For what isn't compiled: the interpreter does it. */
#define DISABLE do { ir_comp_Generic(jit, op); return; } while (0)
#define INVALIDOP DISABLE
