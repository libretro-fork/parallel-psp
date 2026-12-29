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

#pragma once

#include "Core/MIPS/IR/IRInst.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Block optimizer passes of varying usefulness. Those with an out write there, over what it had; the others
 * change the code where it is. */
void ir_remove_load_store_left_right(const ir_code_t *in, ir_code_t *out, const IROptions *opts);
void ir_propagate_constants(const ir_code_t *in, ir_code_t *out);
void ir_purge_temps(ir_code_t *code);
void ir_optimize_fp_moves(ir_code_t *code);
void ir_apply_memory_validation(const ir_code_t *in, ir_code_t *out);
void ir_reduce_vec4_flush(const ir_code_t *in, ir_code_t *out);
void ir_optimize_loads_after_stores(ir_code_t *code);
void ir_optimize_for_interpreter(ir_code_t *code);

/* All those that are of use with these options. Returns the one that has the result. */
ir_code_t *ir_optimize(ir_code_t *code, ir_code_t *other, const IROptions *opts);
/* The memory that they keep */
void ir_optimize_free(void);

#ifdef __cplusplus
}
#endif
