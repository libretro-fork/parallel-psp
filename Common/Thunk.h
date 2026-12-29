/* Copyright (C) 2003 Dolphin Project.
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
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */


/* Calls of C functions that leave the registers as they were, but for the result, and eax, xmm0 and xmm1, which
 * the jit uses as scratch */

#ifndef COMMON_THUNK_H
#define COMMON_THUNK_H

#include "Common/x64Emitter.h"

#ifdef __cplusplus
extern "C" {
#endif

void thunks_init(void);
void thunks_free(void);
/* What to call instead of it. The parameters are those of the C function. */
const void *thunk_of(const void *func, int num_params);
bool thunks_have(const void *ptr);

#ifdef __cplusplus
}
#endif

#endif
