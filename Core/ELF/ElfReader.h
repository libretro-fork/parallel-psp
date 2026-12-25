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

/* Puts a module into the guest's memory. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Core/ELF/PSPElfTypes.h"

typedef struct elf_reader
{
	const u8 *data;               /* the file, not copied */
	size_t size;
	const Elf32_Ehdr *header;     /* these point into it */
	const Elf32_Phdr *segments;
	const Elf32_Shdr *sections;
	int num_segments;
	int num_sections;
	u32 base;                     /* what the addresses in the file are relative to */
	u32 vaddr;                    /* the memory it got */
	u32 total_size;
	u32 entry;
	u32 align;                    /* of the first segment */
	char error[192];              /* why it wasn't loaded, if there is more to say than the result. For
	                               * developers and bug reports, not translated */
} elf_reader_t;

#ifdef __cplusplus
extern "C" {
#endif

/* SCE_KERNEL_ERROR_*, 0 if it was loaded. At address, or with 0 where there is room. */
int elf_load(elf_reader_t *elf, const void *data, size_t size, u32 address, bool from_top);

/* NULL if it has none. */
const char *elf_section_name(const elf_reader_t *elf, int section);
/* -1 if there is none. */
int elf_find_section(const elf_reader_t *elf, const char *name);
/* Where it is in memory. */
u32 elf_section_addr(const elf_reader_t *elf, int section);
bool elf_section_is_code(const elf_reader_t *elf, int section);
/* 0 for one that isn't loaded. */
u32 elf_segment_addr(const elf_reader_t *elf, int segment);

u32 elf_text_size(const elf_reader_t *elf);
/* The same for files without sections. */
u32 elf_text_size_of_segments(const elf_reader_t *elf);
u32 elf_data_size(const elf_reader_t *elf);
/* Of all sections whose name starts like that. */
u32 elf_size_by_prefix(const elf_reader_t *elf, const char *prefix);

#ifdef __cplusplus
}
#endif
