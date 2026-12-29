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


/* Reads and writes of the guest's memory, by the fast way if the address is in range */

#ifndef CORE_MIPS_X86_JITSAFEMEM_H
#define CORE_MIPS_X86_JITSAFEMEM_H

#include "Common/x64Emitter.h"

/* One of them, which can be of several parts. For a read:
 *
 * safe_mem_init(&safe, rs, offset, 0xFFFFFFFF);
 * if (safe_mem_read(&safe, &src, 4))
 *     MOVSS(reg, src);
 * if (safe_mem_slow_read(&safe, safe_mem.read_u32))
 *     MOVD_xmm(reg, R(EAX));
 * safe_mem_finish(&safe); */
typedef struct safe_mem_t
{
	int raddr;
	s32 offset;
	int size;
	u32 align_mask;
	/* The address if it's known */
	bool is_imm;
	u32 iaddr;
	bool fast;
	bool needs_check;
	bool needs_skip;
	/* The register it is in otherwise */
	X64Reg xaddr;
	FixupBranch too_low, too_high, skip;
	const u8 *safe;
} safe_mem_t;

/* Code that does it for any address: that is in eax, and the value in edx, or then in eax */
typedef struct safe_mem_funcs_t
{
	const u8 *read_u32;
	const u8 *read_u16;
	const u8 *read_u8;
	const u8 *write_u32;
	const u8 *write_u16;
	const u8 *write_u8;
} safe_mem_funcs_t;

#ifdef __cplusplus
extern "C" {
#endif

extern safe_mem_funcs_t safe_mem;

void safe_mem_funcs_init(void);
void safe_mem_funcs_free(void);
bool safe_mem_funcs_have(const void *ptr);

/* The register must be locked. align_mask: of the address, 0xFFFFFFFF for none */
void safe_mem_init(safe_mem_t *mem, int raddr, s32 offset, u32 align_mask);
void safe_mem_finish(safe_mem_t *mem);

/* True if *dest is to be written to now */
bool safe_mem_write(safe_mem_t *mem, OpArg *dest, int size);
/* True if it takes slow writes too */
bool safe_mem_prepare_slow_write(safe_mem_t *mem);
void safe_mem_slow_write(safe_mem_t *mem, const u8 *func, OpArg src, int suboffset);

/* True if *src is to be read now */
bool safe_mem_read(safe_mem_t *mem, OpArg *src, int size);
/* True if what was read is in eax */
bool safe_mem_slow_read(safe_mem_t *mem, const u8 *func);

/* The next part. Only without a general purpose register as the destination */
OpArg safe_mem_next(const safe_mem_t *mem, int suboffset);
void safe_mem_next_slow_read(safe_mem_t *mem, const u8 *func, int suboffset);

#ifdef __cplusplus
}
#endif

#endif
