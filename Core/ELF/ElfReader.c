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

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/LogC.h"
#include "Core/ELF/ElfReader.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/KernelC.h"
#include "Core/MemMapC.h"

/* The operations that relocations change, kept from one table to the next. */
typedef struct
{
	u32 *ops;
	int capacity;
} reloc_ops_t;

/* 0 if there is nothing of it in the file. */
static u32 section_offset(const elf_reader_t *elf, int section)
{
	if (section < 0 || section >= elf->num_sections || elf->sections[section].sh_type == SHT_NOBITS)
		return 0;
	return elf->sections[section].sh_offset;
}

/* size bytes of the file, or NULL if it doesn't have them. */
static const u8 *file_range(const elf_reader_t *elf, u32 offset, u64 size)
{
	/* An offset exactly at the end of the file addresses no bytes at all. */
	if (offset >= elf->size || size > elf->size - offset)
		return NULL;
	return elf->data + offset;
}

const char *elf_section_name(const elf_reader_t *elf, int section)
{
	const u32 strings = section_offset(elf, elf->header->e_shstrndx);
	const u32 offset  = elf->sections[section].sh_name;
	const char *name;

	if (elf->sections[section].sh_type == SHT_NULL || strings == 0)
		return NULL;
	if ((u64)strings + offset >= elf->size)
	{
		ERROR_LOG(LOG_Loader, "ELF: Bad name offset %u + %u in section %d (max = %d)", offset, strings, section, (int)elf->size);
		return NULL;
	}
	name = (const char *)elf->data + strings + offset;
	return memchr(name, '\0', elf->size - strings - offset) ? name : NULL;
}

int elf_find_section(const elf_reader_t *elf, const char *name)
{
	int i;

	for (i = 0; i < elf->num_sections; i++)
	{
		const char *found = elf_section_name(elf, i);

		if (found && !strcmp(found, name))
			return i;
	}
	return -1;
}

u32 elf_section_addr(const elf_reader_t *elf, int section)
{
	return elf->sections[section].sh_addr + elf->base;
}

bool elf_section_is_code(const elf_reader_t *elf, int section)
{
	const u32 wanted = SHF_ALLOC | SHF_EXECINSTR;

	return (elf->sections[section].sh_flags & wanted) == wanted;
}

/* A program header that isn't PT_LOAD has no address to relocate against, and a relocation naming
 * one is a defect in the file rather than something to quietly treat as segment zero. */
static bool is_loaded(const elf_reader_t *elf, int segment)
{
	return segment >= 0 && segment < elf->num_segments && elf->segments[segment].p_type == PT_LOAD;
}

u32 elf_segment_addr(const elf_reader_t *elf, int segment)
{
	return is_loaded(elf, segment) ? elf->base + elf->segments[segment].p_vaddr : 0;
}

u32 elf_text_size(const elf_reader_t *elf)
{
	u32 total = 0;
	int i;

	for (i = 0; i < elf->num_sections; i++)
		if ((elf->sections[i].sh_flags & (SHF_WRITE | SHF_ALLOC | SHF_STRINGS)) == SHF_ALLOC)
			total += elf->sections[i].sh_size;
	return total;
}

u32 elf_text_size_of_segments(const elf_reader_t *elf)
{
	u32 total = 0;
	int i;

	for (i = 0; i < elf->num_segments; i++)
		if (elf->segments[i].p_flags & PF_X)
			total += elf->segments[i].p_filesz;
	return total;
}

u32 elf_data_size(const elf_reader_t *elf)
{
	const u32 wanted = SHF_WRITE | SHF_ALLOC;
	u32 total        = 0;
	int i;

	for (i = 0; i < elf->num_sections; i++)
		if ((elf->sections[i].sh_flags & (wanted | SHF_MASKPROC)) == wanted)
			total += elf->sections[i].sh_size;
	return total;
}

u32 elf_size_by_prefix(const elf_reader_t *elf, const char *prefix)
{
	const size_t len = strlen(prefix);
	u32 total        = 0;
	int i;

	for (i = 0; i < elf->num_sections; i++)
	{
		const char *name = elf_section_name(elf, i);

		if (name && !strncmp(name, prefix, len))
			total += elf->sections[i].sh_size;
	}
	return total;
}

/* Those needn't be aligned. */
static u32 read_op(u32 address)
{
	u32 op;

	MemcpyFromGuestUnchecked(&op, address, sizeof(op));
	return op;
}

static void write_op(u32 address, u32 op)
{
	MemcpyToGuestUnchecked(address, &op, sizeof(op));
}

/* Where the relocation is applied. False if it can't be. */
static bool reloc_address(const elf_reader_t *elf, const Elf32_Rel *rel, u32 *address)
{
	/* Often: 0 = code, 1 = data. */
	const int segment = (rel->r_info >> 8) & 0xff;

	if (!is_loaded(elf, segment))
		return false;
	*address = rel->r_offset + elf_segment_addr(elf, segment);
	/* It appears that misaligned relocations are allowed. */
	return (!(*address & 3) || (rel->r_info & 0xf) == R_MIPS_32) && IsValidRange(*address, 4);
}

/* The upper half for the lui at rels[r], which depends on the lower half that is added to it. False
 * if that isn't found. */
static bool find_hi16(const elf_reader_t *elf, const Elf32_Rel *rels, int count, int r, const u32 *ops, u32 address, u32 relocate_to, u32 *hi)
{
	int t;

	for (t = r + 1; t < count; t++)
	{
		const int type = rels[t].r_info & 0xF;
		/* The candidate LO16 declares its own segment - use that rather than the HI16's,
		 * which is what the mismatch warning further down is there to detect. */
		const int segment = (rels[t].r_info >> 8) & 0xff;
		u32 lo_address;

		if (type == R_MIPS_HI16 || !is_loaded(elf, segment))
			continue;
		lo_address = rels[t].r_offset + elf_segment_addr(elf, segment);

		/* In MotorStorm: Arctic Edge (US), these are sometimes R_MIPS_16 (instead of LO16.)
		 * It appears the PSP takes any relocation that is not a HI16. */
		if (type == R_MIPS_16)
			WARN_LOG(LOG_Loader, "ELF relocation HI16/%d(16) pair (instead of LO16) at %08x / %08x", type, address, lo_address);
		else if (type != R_MIPS_LO16)
		{
			/* Let's play it safe for now and skip. We've only seen this type.
			 * These exists in some popular games like Assassin's Creed: Bloodlines and GTA: VCS: (https://report.ppsspp.org/logs/kind/1187) */
			ERROR_LOG(LOG_Loader, "ELF relocation HI16/%d pair (instead of LO16) at %08x / %08x", type, address, lo_address);
			continue;
		}

		/* Should have matching index and segment info, according to llvm, which makes sense. */
		if ((rels[t].r_info >> 8) != (rels[r].r_info >> 8))
			WARN_LOG(LOG_Loader, "ELF relocation HI16/LO16 with mismatching r_info lo=%08x, hi=%08x", rels[t].r_info, rels[r].r_info);
		if (IsValidAddress(lo_address))
		{
			const u32 target = (ops[r] << 16) + (u32)(s32)(s16)ops[t] + relocate_to;

			/* The lower half is signed. */
			*hi = (target + 0x8000) >> 16;
			return true;
		}
		ERROR_LOG(LOG_Loader, "Bad corrLoAddr %08x", lo_address);
	}
	return false;
}

static bool relocate(const elf_reader_t *elf, const Elf32_Rel *rels, int count, reloc_ops_t *scratch)
{
	int errors = 0;
	u32 *ops;
	int r;

	DEBUG_LOG(LOG_Loader, "Loading %i relocations...", count);
	if (count > scratch->capacity)
	{
		ops = (u32 *)realloc(scratch->ops, count * sizeof(*ops));
		if (!ops)
			return false;
		scratch->ops      = ops;
		scratch->capacity = count;
	}
	ops = scratch->ops;

	/* What they apply to, before any of them is. */
	for (r = 0; r < count; r++)
	{
		const int segment = (rels[r].r_info >> 8) & 0xff;
		u32 address       = 0;

		ops[r] = 0;
		if (reloc_address(elf, &rels[r], &address))
		{
			ops[r] = read_op(address);
			continue;
		}
		if (errors == 10)
			WARN_LOG(LOG_Loader, "Too many bad relocations, skipping logging");
		if (errors++ >= 10)
			continue;
		if (segment >= elf->num_segments)
			ERROR_LOG(LOG_Loader, "Bad segment number %i", segment);
		else if (!is_loaded(elf, segment))
			ERROR_LOG(LOG_Loader, "Relocation against segment %i, which we didn't load", segment);
		else
			WARN_LOG(LOG_Loader, "Suspicious address %08x, skipping reloc, type = %d", address, (int)(rels[r].r_info & 0xf));
	}

	for (r = 0; r < count; r++)
	{
		const int type        = rels[r].r_info & 0xf;
		const u32 relocate_to = elf_segment_addr(elf, (rels[r].r_info >> 16) & 0xff);
		u32 op                = ops[r];
		u32 address;
		u32 hi;

		if (!reloc_address(elf, &rels[r], &address))
			continue;

		switch (type)
		{
		case R_MIPS_32:
			op += relocate_to;
			break;
		case R_MIPS_26:
			/* j, jal */
			op = (op & 0xFC000000) | ((op + (relocate_to >> 2)) & 0x03FFFFFF);
			break;
		case R_MIPS_HI16:
			/* lui part of lui-addiu pairs */
			if (find_hi16(elf, rels, count, r, ops, address, relocate_to, &hi))
				op = (op & 0xFFFF0000) | hi;
			else
				/* Leave the instruction alone rather than writing a 0 into it. We have no idea what
				 * the right immediate is, and zeroing the lui of a lui/addiu pair is a guess that's
				 * wrong in a way that's hard to trace back to here. */
				ERROR_LOG(LOG_Loader, "R_MIPS_HI16: could not find R_MIPS_LO16 (r=%d of %d, addr=%08x)", r, count, address);
			break;
		case R_MIPS_LO16:
			/* addiu part of lui-addiu pairs */
		case R_MIPS_16:
			op = (op & 0xFFFF0000) | ((op + relocate_to) & 0xFFFF);
			break;
		case R_MIPS_GPREL16:
			/* It seems safe to ignore this, almost a notification of a gp-relative operation? */
		case R_MIPS_NONE:
			/* This shouldn't matter, not sure the purpose of it. */
			break;
		default:
			ERROR_LOG(LOG_Loader, "Unknown relocation at %08x, type=%d : %08x", address, type, op);
			break;
		}
		write_op(address, op);
	}

	if (errors)
		WARN_LOG(LOG_Loader, "%i bad relocations found!!!", errors);
	return errors == 0;
}

/* What is left to read of the packed relocations. */
typedef struct
{
	const u8 *at;
	const u8 *end;
} rel2_data_t;

/* All of the sizes and indexes come out of the file. NULL if there aren't that many bytes. */
static const u8 *rel2_take(rel2_data_t *d, int size)
{
	const u8 *at = d->at;

	if (d->end - at < size)
	{
		ERROR_LOG(LOG_Loader, "Rel2: truncated relocation data");
		return NULL;
	}
	d->at += size;
	return at;
}

/* Bytes, as nothing in there has to be aligned. */
#define LE16(p) ((u32)(p)[0] | ((u32)(p)[1] << 8))
#define LE32(p) (LE16(p) | (LE16((p) + 2) << 16))

/* A table starts with its size, which counts itself. */
static const u8 *rel2_table(rel2_data_t *d)
{
	if (d->at == d->end)
		return rel2_take(d, 1);
	return rel2_take(d, d->at[0]);
}

static u32 rel2_apply(u32 op, int type, u32 relocate_to, int lo16)
{
	switch (type)
	{
	case 0:  /* R_MIPS_NONE */
		return op;
	case 2:  /* R_MIPS_32 */
		return op + relocate_to;
	case 3:  /* R_MIPS_26 */
		return (op & 0xFC000000) | ((op + (relocate_to >> 2)) & 0x03FFFFFF);
	/* To be safe, let's force these to the specified jump. */
	case 6:  /* R_MIPS_J26 */
		return 0x08000000 | ((op + (relocate_to >> 2)) & 0x03FFFFFF);
	case 7:  /* R_MIPS_JAL26 */
		return 0x0C000000 | ((op + (relocate_to >> 2)) & 0x03FFFFFF);
	case 4:  /* R_MIPS_HI16 */
		return (op & 0xffff0000) | (((op << 16) + (u32)lo16 + relocate_to + 0x8000) >> 16);
	case 1:
	case 5:  /* R_MIPS_LO16 */
		return (op & 0xffff0000) | ((op + relocate_to) & 0xffff);
	default:
		ERROR_LOG(LOG_Loader, "Rel2: unexpected relocation type! %x", type);
		return op;
	}
}

/* The packed relocations of a segment: commands of 16 bits that say which segment is meant, how far it
 * is from the one before, and what to do there.
 *
 * Note: flash0:/kd/loadcore.prx and flash0:/kd/sysmem.prx are relocated by the PSP's own
 * reboot code, which reads the type table through a different mapping -
 * {0, 3, 6, 7, 1, 2, 4, 5} indexed by the entry, see
 * https://github.com/uofw/uofw/blob/master/src/reboot/elf.c and the same special case in
 * JPCSP's Loader.relocateFromBufferA1. We don't apply it, because we don't emulate that
 * reboot path - those two only get here through a --vsh boot, and would need the module
 * filename plumbed down to tell them apart. Worth doing if VSH/LLE boot is ever taken
 * further; harmless for every game module, which is everything else that lands here. */
static void relocate_packed(const elf_reader_t *elf, int segment)
{
	const Elf32_Phdr *ph = &elf->segments[segment];
	rel2_data_t d;
	const u8 *p;
	const u8 *flags;
	const u8 *types;
	int flag_bits, seg_bits, type_bits;
	/* last_type is the type of the previous relocation, which one of the lo16 encodings below
	 * depends on. */
	int last_type = -1;
	int lo16      = 0;
	int base_seg  = 0;
	u32 offset    = 0;
	/* Only report the first bad segment rather than one per entry. */
	bool logged   = false;

	d.at = file_range(elf, ph->p_offset, ph->p_filesz);
	if (!d.at)
	{
		ERROR_LOG(LOG_Loader, "Rel2 segment invalid");
		return;
	}
	d.end = d.at + ph->p_filesz;

	p = rel2_take(&d, 4);
	if (!p)
		return;
	flag_bits = p[2];
	type_bits = p[3];
	seg_bits  = 1;
	while ((1 << seg_bits) < segment)
		seg_bits++;
	if (flag_bits + type_bits + seg_bits > 16)
	{
		ERROR_LOG(LOG_Loader, "Rel2: %d + %d + %d bits don't fit a command", flag_bits, seg_bits, type_bits);
		return;
	}

	flags = rel2_table(&d);
	types = flags ? rel2_table(&d) : NULL;
	if (!types)
		return;

	while (d.at < d.end)
	{
		u32 cmd, relocate_to, address, op, relocated;
		int flag, seg, type;

		p = rel2_take(&d, 2);
		if (!p)
			return;
		cmd  = LE16(p);
		flag = cmd & ((1 << flag_bits) - 1);
		seg  = (cmd >> flag_bits) & ((1 << seg_bits) - 1);
		type = (cmd >> (flag_bits + seg_bits)) & ((1 << type_bits) - 1);
		if (flag >= flags[0])
		{
			ERROR_LOG(LOG_Loader, "Rel2: flag %d out of range (table has %d)", flag, flags[0]);
			return;
		}
		if (type >= types[0])
		{
			ERROR_LOG(LOG_Loader, "Rel2: type %d out of range (table has %d)", type, types[0]);
			return;
		}
		flag = flags[flag];
		type = types[type];

		if (!(flag & 0x01))
		{
			/* Where the next ones start from. */
			base_seg = seg;
			offset   = 0;
			if ((flag & 0x06) == 0)
				offset = cmd >> (seg_bits + flag_bits);
			else if ((flag & 0x06) == 4)
			{
				p = rel2_take(&d, 4);
				if (!p)
					return;
				offset = LE32(p);
			}
			else
				ERROR_LOG(LOG_Loader, "Rel2: invalid size flag! %x", flag);
			continue;
		}

		if (!is_loaded(elf, seg))
		{
			if (!logged)
				ERROR_LOG(LOG_Loader, "Rel2: relocating against segment %d, which we didn't load", seg);
			logged = true;
			continue;
		}
		relocate_to = elf_segment_addr(elf, seg);
		if (!IsValidAddress(relocate_to))
		{
			ERROR_LOG(LOG_Loader, "ELF: Bad address to relocate to: %08x (segment %d)", relocate_to, seg);
			continue;
		}

		if ((flag & 0x06) == 0x04)
		{
			p = rel2_take(&d, 4);
			if (!p)
				return;
			offset = LE32(p);
		}
		else if ((flag & 0x06) == 0x06)
			ERROR_LOG(LOG_Loader, "Rel2: invalid relocat size flag! %x", flag);
		else
		{
			/* What is left of the command is signed. */
			const int distance = (s16)cmd >> (type_bits + seg_bits + flag_bits);

			if (flag & 0x02)
			{
				p = rel2_take(&d, 2);
				if (!p)
					return;
				offset += ((u32)distance << 16) | LE16(p);
			}
			else
				offset += distance;
		}

		/* seg is seg_bits wide, so it can name more segments than the file actually has - and
		 * naming one we didn't load leaves nothing to write to. */
		if (!is_loaded(elf, base_seg))
		{
			if (!logged)
				ERROR_LOG(LOG_Loader, "Rel2: bad or unloaded offset segment %d", base_seg);
			logged = true;
			continue;
		}
		address = offset + elf_segment_addr(elf, base_seg);
		if (!IsValidRange(address, 4))
		{
			ERROR_LOG(LOG_Loader, "ELF: Bad rel_offset: %08x", address);
			continue;
		}

		switch (flag & 0x38)
		{
		case 0x00:
			lo16 = 0;
			break;
		case 0x08:
			/* Reuse the lo16 the previous command carried, but only if that was itself a
			 * HI16 - this is how a pair of luis on either side of a branch share one addiu. */
			if (last_type != 4)
				lo16 = 0;
			break;
		case 0x10:
			p = rel2_take(&d, 2);
			if (!p)
				return;
			lo16 = (s16)LE16(p);
			break;
		default:
			ERROR_LOG(LOG_Loader, "Rel2: invalid lo16 type! %x", flag);
			break;
		}

		op        = read_op(address);
		relocated = rel2_apply(op, type, relocate_to, lo16);
		if (relocated != op)
			write_op(address, relocated);
		/* Only the commands that actually relocate something count as "the previous type" -
		 * the ones above that just move the base around don't, so a HI16/HI16/LO16 group
		 * still pairs up across them. R_MIPS_NONE does. */
		last_type = type;
	}
}

/* For the kernel or the user, and what it is called. NULL if the file doesn't say. */
static const PspModuleInfo *find_module_info(const elf_reader_t *elf)
{
	const u8 *info = NULL;
	int i;

	for (i = 0; i < elf->num_sections; i++)
	{
		const char *name = elf_section_name(elf, i);

		if (name && !strcmp(name, ".rodata.sceModuleInfo") && file_range(elf, elf->sections[i].sh_offset, sizeof(PspModuleInfo)))
			info = elf->data + elf->sections[i].sh_offset;
	}
	if (!info && elf->num_segments > 0)
		info = file_range(elf, elf->segments[0].p_paddr & 0x7FFFFFFF, sizeof(PspModuleInfo));
	return (const PspModuleInfo *)info;
}

/* The header and the tables. */
static int check_file(elf_reader_t *elf)
{
	const Elf32_Ehdr *h = (const Elf32_Ehdr *)elf->data;
	u64 segments_end, sections_end;

	if (elf->size < sizeof(*h))
	{
		ERROR_LOG(LOG_Loader, "Truncated ELF header, %d bytes", (int)elf->size);
		/* Probably not the right error code. */
		return SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
	}
	if (memcmp(h->e_ident, "\177ELF", 4))
		return SCE_KERNEL_ERROR_UNSUPPORTED_PRX_TYPE;
	/* technically ELFCLASSNONE would freeze the system, but that's not really desireable */
	if (h->e_ident[EI_CLASS] == 0)
		ERROR_LOG(LOG_Loader, "Bad ELF, EI_CLASS (fifth byte) is 0x00, should be 0x01 - would lock up a PSP.");
	else if (h->e_ident[EI_CLASS] != ELFCLASS32)
		return SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
	if (h->e_ident[EI_DATA] != ELFDATA2LSB)
		return SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
	/* e_ident[EI_VERSION] is ignored */

	segments_end = h->e_phoff + (u64)h->e_phnum * sizeof(Elf32_Phdr);
	sections_end = h->e_shoff + (u64)h->e_shnum * sizeof(Elf32_Shdr);
	if (elf->size < segments_end || elf->size < sections_end)
	{
		/* Say which table runs off the end and by how much. "Truncated ELF" on its own sends you
		 * looking at the executable, when the usual cause is that we were handed fewer bytes than
		 * the file really has - a short read, or a size clamped somewhere upstream. */
		const bool is_segments = elf->size < segments_end;
		const u64 needed       = is_segments ? segments_end : sections_end;

		sprintf(elf->error, "Truncated ELF: %s ends at %d but only %d bytes are available (%d short), %d sections, %d segments",
			is_segments ? "program header table" : "section header table", (int)needed, (int)elf->size,
			(int)(needed - elf->size), h->e_shnum, h->e_phnum);
		ERROR_LOG(LOG_Loader, "%s", elf->error);
		/* Probably not the right error code. */
		return SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
	}

	elf->header       = h;
	elf->segments     = (const Elf32_Phdr *)(elf->data + h->e_phoff);
	elf->sections     = (const Elf32_Shdr *)(elf->data + h->e_shoff);
	elf->num_segments = h->e_phnum;
	elf->num_sections = h->e_shnum;
	return 0;
}

/* The guest's memory for all of the segments. */
static int allocate(elf_reader_t *elf, u32 address, bool from_top)
{
	const PspModuleInfo *info = find_module_info(elf);
	const bool is_kernel      = info && (info->moduleAttrs & PSP_MODULE_KERNEL_MODE);
	const bool relocatable    = elf->header->e_type != ET_EXEC;
	u32 start                 = 0xFFFFFFFF;
	u32 end                   = 0;
	bool any                  = false;
	BlockAllocator *memory;
	char tag[40];
	int i;

	strcpy(tag, "ELF");
	if (info)
		sprintf(tag, "ELF/%.28s", info->name);

	for (i = 0; i < elf->num_segments; i++)
	{
		const Elf32_Phdr *p = &elf->segments[i];

		if (p->p_type != PT_LOAD)
			continue;
		any = true;
		if (p->p_vaddr < start)
		{
			start      = p->p_vaddr;
			elf->align = p->p_align;
		}
		if (p->p_vaddr + p->p_memsz > end)
			end = p->p_vaddr + p->p_memsz;
	}
	if (!any)
	{
		ERROR_LOG(LOG_Loader, "ELF has no loadable segments");
		return SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
	}
	elf->total_size = end - start;

	/* If a load address is specified that's in regular RAM, override kernel module status */
	memory = is_kernel && start < PSP_GetUserMemoryBase() ? &kernelMemory : &userMemory;

	if (!relocatable)
		/* Binary is prerelocated, load it where the first segment starts */
		elf->vaddr = block_alloc_at(memory, start, elf->total_size, tag);
	else if (address)
	{
		/* Binary needs to be relocated: add the address to the binary start address.
		 * The caller picked the address, so we can't move it - but say so if it doesn't meet
		 * what the module asked for, since that's how relocations end up off by 64KB. */
		if (elf->align > 1 && ((address + start) & (elf->align - 1)) != 0)
			WARN_LOG(LOG_Loader, "Module %s loaded at %08x, which doesn't meet its segment alignment %08x", tag, address + start, elf->align);
		elf->vaddr = block_alloc_at(memory, address + start, elf->total_size, tag);
	}
	else if (elf->align > 1 && (elf->align & (elf->align - 1)) == 0)
	{
		/* Just put it where there is room, but honor the alignment the first loadable segment
		 * asks for. Most PRXs want no more than the allocator's default grain, so this usually
		 * changes nothing - but a module's relocations are only guaranteed to resolve correctly
		 * at a base meeting its declared alignment, and ignoring that produces addresses that
		 * are wrong by a multiple of 64KB rather than an outright failure.
		 *
		 * CrossCraft Classic (Zig) is the case in point: it declares p_align 0x10000 precisely
		 * because a stage of Zig's PSP pipeline emits mispaired HI16/LO16 relocations, and a
		 * 64KB-aligned base makes that harmless (no carry is ever needed, so which of a symbol's
		 * LO16 entries a HI16 got paired with stops mattering). Loaded at 0x08804000 instead, 46
		 * of its addresses came out 64KB low and it jumped through a bogus vtable almost at once. */
		if (elf->align > 0x1000)
			INFO_LOG(LOG_Loader, "Module %s requests an unusually large segment alignment (%08x)", tag, elf->align);
		elf->vaddr = block_alloc_aligned(memory, &elf->total_size, 1, elf->align, from_top, tag);
	}
	else
		elf->vaddr = block_alloc(memory, &elf->total_size, from_top, tag);

	if (elf->vaddr == (u32)-1)
	{
		ERROR_LOG(LOG_Loader, "Failed to allocate memory for ELF!");
		return SCE_KERNEL_ERROR_MEMBLOCK_ALLOC_FAILED;
	}

	elf->base  = relocatable ? elf->vaddr : 0;
	elf->entry = elf->header->e_entry;
	if (elf->entry != (u32)-1)
		elf->entry += elf->base;
	return 0;
}

static void load_segments(const elf_reader_t *elf)
{
	int i;

	DEBUG_LOG(LOG_Loader, "%i segments:", elf->num_segments);
	for (i = 0; i < elf->num_segments; i++)
	{
		const Elf32_Phdr *p = &elf->segments[i];
		const u32 address   = elf_segment_addr(elf, i);
		const u8 *src;
		u8 *dst;

		DEBUG_LOG(LOG_Loader, "Type: %08x Vaddr: %08x Filesz: %08x Memsz: %08x ", p->p_type, p->p_vaddr, p->p_filesz, p->p_memsz);
		if (p->p_type != PT_LOAD)
			continue;

		src = file_range(elf, p->p_offset, p->p_filesz);
		if (!src && p->p_filesz)
		{
			ERROR_LOG(LOG_Loader, "Segment %d invalid, not all of it is in the file", i);
			continue;
		}
		if (p->p_filesz > p->p_memsz)
		{
			ERROR_LOG(LOG_Loader, "Segment %d filesz invalid - bigger than memsz", i);
			continue;
		}
		dst = GetPointerWriteRangeOrException(address, p->p_memsz);
		if (!dst)
		{
			ERROR_LOG(LOG_Loader, "Bad ELF segment. Trying to write %d bytes to %08x", p->p_memsz, address);
			continue;
		}
		if (src)
			memcpy(dst, src, p->p_filesz);
		/* The rest is bss. */
		memset(dst + p->p_filesz, 0, p->p_memsz - p->p_filesz);
	}
}

static void relocate_sections(const elf_reader_t *elf, reloc_ops_t *scratch)
{
	int i;

	for (i = 0; i < elf->num_sections; i++)
	{
		const Elf32_Shdr *s  = &elf->sections[i];
		const int target     = (int)s->sh_info;
		const bool in_file   = target >= 0 && target < elf->num_sections;
		const bool in_memory = in_file && (elf->sections[target].sh_flags & SHF_ALLOC);

		if (s->sh_type == SHT_PSPREL)
		{
			const int count = s->sh_size / sizeof(Elf32_Rel);
			const u8 *rels;

			if (!in_file)
			{
				WARN_LOG(LOG_Loader, "sectionToModify = %i - ignoring PSP relocation sector %i", target, i);
				continue;
			}
			if (!in_memory)
			{
				const char *name = elf_section_name(elf, target);

				ERROR_LOG(LOG_Loader, "Trying to relocate non-loaded section %s", name ? name : "(null)");
				continue;
			}
			rels = s->sh_offset ? file_range(elf, s->sh_offset, count * (u64)sizeof(Elf32_Rel)) : NULL;
			if (!rels || !relocate(elf, (const Elf32_Rel *)rels, count, scratch))
				WARN_LOG(LOG_Loader, "LoadInto: Relocs failed, trying anyway");
		}
		else if (s->sh_type == SHT_REL && elf->header->e_type != ET_EXEC)
		{
			if (in_file && !in_memory)
			{
				/* Generally stuff like debug info. We don't need it. */
				const char *name = elf_section_name(elf, target);

				INFO_LOG(LOG_Loader, "Skipping relocation of non-loaded section %s", name ? name : "(null)");
				continue;
			}
			if (!in_file)
				WARN_LOG(LOG_Loader, "sectionToModify = %i - ignoring relocation sector %i", target, i);
			ERROR_LOG(LOG_Loader, "Traditional relocations unsupported.");
		}
	}
}

/* A few games use them. */
static void relocate_segments(const elf_reader_t *elf, reloc_ops_t *scratch)
{
	int i;

	for (i = 0; i < elf->num_segments; i++)
	{
		const Elf32_Phdr *p = &elf->segments[i];

		if (p->p_type == PT_PSPREL1)
		{
			const u8 *rels = file_range(elf, p->p_offset, p->p_filesz);

			INFO_LOG(LOG_Loader, "Loading segment relocations");
			if (!rels || !relocate(elf, (const Elf32_Rel *)rels, p->p_filesz / sizeof(Elf32_Rel), scratch))
				ERROR_LOG(LOG_Loader, "LoadInto: Relocs failed, trying anyway (2)");
		}
		else if (p->p_type == PT_PSPREL2)
		{
			INFO_LOG(LOG_Loader, "Loading segment relocations2");
			relocate_packed(elf, i);
		}
	}
}

int elf_load(elf_reader_t *elf, const void *data, size_t size, u32 address, bool from_top)
{
	reloc_ops_t scratch;
	int error;

	memset(elf, 0, sizeof(*elf));
	memset(&scratch, 0, sizeof(scratch));
	elf->data = (const u8 *)data;
	elf->size = size;

	error = check_file(elf);
	if (!error)
		error = allocate(elf, address, from_top);
	if (error)
		return error;

	load_segments(elf);
	if (elf->num_sections)
		relocate_sections(elf, &scratch);
	else
		relocate_segments(elf, &scratch);
	free(scratch.ops);
	return 0;
}
