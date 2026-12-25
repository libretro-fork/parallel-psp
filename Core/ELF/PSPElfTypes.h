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

/* ELF files, as far as the PSP's modules use them, and what modules have in them. */

#pragma once

#include "Common/CommonTypes.h"

/* e_type */
#define ET_EXEC 2

/* e_ident */
#define EI_CLASS   4
#define EI_DATA    5
#define EI_NIDENT  16

#define ELFCLASS32  1
#define ELFDATA2LSB 1

/* sh_type */
#define SHT_NULL   0
#define SHT_NOBITS 8
#define SHT_REL    9
#define SHT_PSPREL 0x700000a0

/* sh_flags */
#define SHF_WRITE     0x1
#define SHF_ALLOC     0x2
#define SHF_EXECINSTR 0x4
#define SHF_STRINGS   0x20
#define SHF_MASKPROC  0xF0000000u

/* p_type */
#define PT_LOAD    1
#define PT_PSPREL1 0x700000a0
#define PT_PSPREL2 0x700000a1

/* p_flags */
#define PF_X 1

/* Relocations */
enum {
	R_MIPS_NONE    = 0,
	R_MIPS_16      = 1,
	R_MIPS_32      = 2,
	R_MIPS_26      = 4,
	R_MIPS_HI16    = 5,
	R_MIPS_LO16    = 6,
	R_MIPS_GPREL16 = 7
};

typedef struct
{
	u8 e_ident[EI_NIDENT];
	u16 e_type;
	u16 e_machine;
	u32 e_version;
	u32 e_entry;
	u32 e_phoff;
	u32 e_shoff;
	u32 e_flags;
	u16 e_ehsize;
	u16 e_phentsize;
	u16 e_phnum;
	u16 e_shentsize;
	u16 e_shnum;
	u16 e_shstrndx;
} Elf32_Ehdr;

typedef struct
{
	u32 sh_name;
	u32 sh_type;
	u32 sh_flags;
	u32 sh_addr;
	u32 sh_offset;
	u32 sh_size;
	u32 sh_link;
	u32 sh_info;
	u32 sh_addralign;
	u32 sh_entsize;
} Elf32_Shdr;

typedef struct
{
	u32 p_type;
	u32 p_offset;
	u32 p_vaddr;
	u32 p_paddr;
	u32 p_filesz;
	u32 p_memsz;
	u32 p_flags;
	u32 p_align;
} Elf32_Phdr;

typedef struct
{
	u32 r_offset;
	u32 r_info;
} Elf32_Rel;

/* Known bits of moduleAttrs. */
#define PSP_MODULE_USER_MODE   0x0000
#define PSP_MODULE_VSH_MODE    0x0800
#define PSP_MODULE_KERNEL_MODE 0x1000

typedef struct PspModuleInfo
{
	u16 moduleAttrs;
	u16 moduleVersion;
	char name[28];    /* packed with 0's */
	u32 gp;           /* ptr to MIPS GOT data  (global offset table) */
	u32 libent;       /* ptr to .lib.ent section */
	u32 libentend;    /* ptr to end of .lib.ent section */
	u32 libstub;      /* ptr to .lib.stub section */
	u32 libstubend;   /* ptr to end of .lib.stub section */
} PspModuleInfo;
