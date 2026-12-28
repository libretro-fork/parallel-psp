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

/* The jit for the rest of the core. There is none with the interpreter: what is asked of it then does
 * nothing. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"

struct PointerWrap;

#ifdef __cplusplus
extern "C" {
#endif

bool jit_exists(void);
/* For one of CPU_CORE_*, which may be the interpreter */
void jit_create(int core);
void jit_destroy(void);

void jit_run(u64 ticks);
/* The code in a range has changed. */
void jit_invalidate(u32 address, u32 length);
void jit_clear(void);
/* The rounding mode may have changed. */
void jit_update_fcr31(void);
/* What was in memory where the jit has an instruction of its own */
u32 jit_original_op(u32 op);

/* For a fault. Whether that is in its code, and whether it's where the next block is looked up, by an address that the
 * game jumped to. */
bool jit_has_code(const void *code);
bool jit_is_dispatching(const void *code);
/* Where it goes on to stop the core, NULL if it can't. */
const void *jit_crash_handler(void);
/* What that code is of. False if it isn't known. */
bool jit_describe(const void *code, char *out, size_t size);

/* What it assumes of the CPU, which states have without it as well */
void jit_do_state(struct PointerWrap *p);
/* Memory without the jit's instructions, and with the same ones again */
void jit_take_out_blocks(void);
void jit_put_back_blocks(void);
/* A load keeps the blocks whose code it leaves as it was. Before it, with the addresses that are
 * replaced as pairs with what is there; false if the jit has no block cache to do that with. */
bool jit_load_begin(const int *replaced, int count);
/* And after it, with those replaced now. All go if it wasn't good. */
void jit_load_end(bool good, const int *replaced, int count);

#ifdef __cplusplus
}
#endif
