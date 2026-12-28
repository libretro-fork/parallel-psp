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

/* What a load or store instruction of the host does: for the ones that the recompiler makes, when
 * one of them faults. */

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"

typedef struct
{
	int instruction_size;
	int size;           /* bytes loaded or stored */
	bool is_write;
} load_store_t;

#ifdef __cplusplus
extern "C" {
#endif

/* False for any other instruction. On x86 it can be of any length. */
bool load_store_x86(const u8 *code, load_store_t *info);
bool load_store_arm64(u32 op, load_store_t *info);
bool load_store_riscv(u32 op, load_store_t *info);
bool load_store_loongarch(u32 op, load_store_t *info);

#ifdef __cplusplus
}
#endif
