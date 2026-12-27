/* Copyright (c) 2013- PPSSPP Project.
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

/* Regular replacement funcs are just C functions, which take their parameters from the registers.
 * The return value is the number of cycles to eat. Negative means that there is more to do, and that they
 * have to run again.
 *
 * Replacement functions are replaced by function hash, also checking the size to reduce
 * collisions. This is not really super safe, and we probably should restrict them by
 * game ID, really...
 *
 * Hooks run before an instruction, which runs after them, and their return value is ignored. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/HLE/UidList.h"

enum
{
	/* Note that this will re-execute in a function that loops at start. */
	REPFLAG_HOOKENTER = 0x04,
	/* Only hooks jr ra, so only use on funcs that have that. */
	REPFLAG_HOOKEXIT  = 0x08
};

/* Kind of similar to HLE functions but with different data. */
typedef struct
{
	const char *name;
	int (*replaceFunc)(void);
	int flags;
	s32 hookOffset;
} ReplacementTableEntry;

#ifdef __cplusplus
extern "C" {
#endif

/* NULL if there is none with that index, which is what the instruction in its place has. */
const ReplacementTableEntry *GetReplacementFunc(size_t index);

/* If there is something for it. */
void replace_function(u32 address, u64 hash, int size);
/* Those in the range go, which has to be valid. */
void replacements_restore(u32 start, u32 end);
/* What was at an address where one is now. */
bool replaced_instruction(u32 address, u32 *op);

/* For save states: memory without any, and the same as before. The list is of pairs of an address and
 * our instruction, until the next time. */
const uid_list_t *replacements_take_out(void);
void replacements_put_back(void);

#ifdef __cplusplus
}
#endif
