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


/* Memory for code that is written while the core runs, and where the emitters write */

#ifndef COMMON_CODE_SPACE_H
#define COMMON_CODE_SPACE_H

#include <stddef.h>
#include <string.h>
#include <boolean.h>
#include <retro_inline.h>
#include "Common/CommonTypes.h"

/* A variable for what needs 16 byte aligned memory */
#ifdef _MSC_VER
#define CODE_ALIGNED16(type, name) __declspec(align(16)) type name
#else
#define CODE_ALIGNED16(type, name) type name __attribute__((aligned(16)))
#endif

typedef struct code_space_t
{
	/* Where it runs */
	u8 *region;
	size_t size;
	/* How far from there it's written: 0 but on the Switch */
	ptrdiff_t writable;
	/* What comes next, unless it's being written */
	u8 *next;
	/* While it's being written: where that started, how much was expected, and what was written before */
	u8 *start;
	size_t expected;
	u8 *before;
} code_space_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Where the next instruction goes. There is one thread that writes code. */
extern u8 *code_ptr;

/* False if there is no memory. It isn't filled yet: code_space_clear() */
bool code_space_alloc(code_space_t *space, size_t size);
void code_space_free(code_space_t *space);
/* From there on it's empty, and full of what fill says, which should be a breakpoint. */
void code_space_clear(code_space_t *space, size_t offset, u32 fill);

/* Between these code_ptr is in the space. Those of another space may be in between. With W^X more than what was
 * expected can't be written. */
void code_space_begin(code_space_t *space, size_t expected);
void code_space_end(code_space_t *space);

#ifdef __cplusplus
}
#endif

/* What isn't an instruction */
static INLINE void code_write8(int value) { *code_ptr++ = (u8)value; }
static INLINE void code_write16(u16 value)
{
	memcpy(code_ptr, &value, sizeof(value));
	code_ptr += sizeof(value);
}
static INLINE void code_write32(u32 value)
{
	memcpy(code_ptr, &value, sizeof(value));
	code_ptr += sizeof(value);
}
static INLINE void code_write64(u64 value)
{
	memcpy(code_ptr, &value, sizeof(value));
	code_ptr += sizeof(value);
}

static INLINE bool code_space_has(const code_space_t *space, const void *ptr)
{
	return (const u8 *)ptr >= space->region && (const u8 *)ptr < space->region + space->size;
}

/* Not while it's being written */
static INLINE size_t code_space_left(const code_space_t *space)
{
	return space->size - (size_t)(space->next - space->region);
}

#endif
