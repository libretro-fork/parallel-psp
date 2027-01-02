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

#include <retro_posix_source.h>

#include "ppsspp_config.h"

#include "Core/MemMapC.h"

#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#elif PPSSPP_VIDEO_MEMORY_FAULTS
#include <sys/mman.h>
#endif

#include <string.h>

#include <retro_inline.h>
#include <retro_miscellaneous.h>

#include "Common/LogC.h"
#include "Common/MemArena.h"
#include "Common/Serialize/Serializer.h"
#include "Common/Thread/Workers.h"
#include "Core/HDRemaster.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/HLE/sceIo.h"
#include "Core/HW/VideoMemory.h"
#include "Core/MIPS/JitCommon/JitC.h"
#include "Core/MIPS/MIPSCode.h"
#include "Core/MemFault.h"

u8 *g_memBase;
u32 g_MemorySize;
u32 g_PSPModel;
u32 g_UserPartitionSize;

enum
{
	VIEW_MIRROR     = 1,  /* of the one before */
	VIEW_VRAM       = 2,
	VIEW_KERNEL     = 4,  /* Can be skipped on platforms where memory is tight. */
	VIEW_NULL_PAGE  = 8,
	VIEW_RAM        = 0x10,
	VIEW_RAM_EXTRA1 = 0x20,
	VIEW_RAM_EXTRA2 = 0x40,
	VIEW_ANY_RAM    = VIEW_RAM | VIEW_RAM_EXTRA1 | VIEW_RAM_EXTRA2
};

typedef struct
{
	u32 address;
	/* Of RAM, what it has of g_MemorySize */
	u32 size;
	u32 flags;
	/* NULL while it isn't mapped */
	u8 *at;
} view_t;

/* On some 32 bit platforms (like old Android, old iOS, etc.), there are/were restrictions on memory map
 * sizes, so RAM is in up to three pieces of this. */
#define MAX_VIEW_SIZE (31 * 1024 * 1024)

#define SCRATCHPAD_VIEW 1

/* VRAM is mirrored 4 times.  The second and fourth mirrors are swizzled, so actually it's not correct
 * to mirror them like we do here unfortunately.
 * In practice, a game accessing the mirrors most likely is deswizzling the depth buffer, and things mostly work out
 * since when we write to the depth buffer (like with the depth rasterizer or the software renderer)
 * we write unswizzled data anyway. There are some exceptions, Silent Hill abuses the swizzling in ways that break
 * our software renderer.
 *
 * Hardware registers are mapped at 0xbc000000 and forwards (physical address 0x1C000000, but we need
 * the 0x80000000 kernel flag and 0x40000000 uncached flag for these). Exception vectors are at 0xbfc00000.
 * Since we do HLE emulation, we currently don't bother with any of that.
 * Some limited documentation here: https://www.psdevwiki.com/psp/Hardware_Registers#Introduction */
static view_t views[] = {
	/* Null page, usually not enabled. Only used for working around some race condition bugs. */
	{ 0x00000000, 0x00010000, VIEW_NULL_PAGE, NULL },
	/* Kernel-mode code (e.g. flash0:/reboot.bin) sees the scratchpad through mirrors too, with the same
	 * two address bits as RAM below: 0x80000000 = kernel, 0x40000000 = uncached. */
	{ 0x00010000, SCRATCHPAD_SIZE, 0, NULL },
	{ 0x40010000, SCRATCHPAD_SIZE, VIEW_MIRROR, NULL },
	{ 0x80010000, SCRATCHPAD_SIZE, VIEW_MIRROR | VIEW_KERNEL, NULL },
	{ 0xC0010000, SCRATCHPAD_SIZE, VIEW_MIRROR | VIEW_KERNEL, NULL },
	{ 0x04000000, 0x00200000, VIEW_VRAM, NULL },
	{ 0x04200000, 0x00200000, VIEW_MIRROR | VIEW_VRAM, NULL },
	{ 0x04400000, 0x00200000, VIEW_MIRROR | VIEW_VRAM, NULL },
	{ 0x04600000, 0x00200000, VIEW_MIRROR | VIEW_VRAM, NULL },
	{ 0x44000000, 0x00200000, VIEW_MIRROR | VIEW_VRAM, NULL },
	{ 0x44200000, 0x00200000, VIEW_MIRROR | VIEW_VRAM, NULL },
	{ 0x44400000, 0x00200000, VIEW_MIRROR | VIEW_VRAM, NULL },
	{ 0x44600000, 0x00200000, VIEW_MIRROR | VIEW_VRAM, NULL },
	/* only from 0x08800000 is it usable (last 24 megs) */
	{ 0x08000000, 0, VIEW_RAM, NULL },
	{ 0x48000000, 0, VIEW_MIRROR | VIEW_RAM, NULL },
	/* Fully accessible at all times currently. */
	{ 0x88000000, 0, VIEW_MIRROR | VIEW_RAM | VIEW_KERNEL, NULL },
	/* Technically starts at 0xA0000000, which we don't properly support (but we don't really support
	 * kernel code.) This matches how we handle 32-bit masking. */
	{ 0xC8000000, 0, VIEW_MIRROR | VIEW_RAM | VIEW_KERNEL, NULL },
	/* Starts at memory + 31 MB. */
	{ 0x09F00000, 0, VIEW_RAM_EXTRA1, NULL },
	{ 0x49F00000, 0, VIEW_MIRROR | VIEW_RAM_EXTRA1, NULL },
	{ 0x89F00000, 0, VIEW_MIRROR | VIEW_RAM_EXTRA1 | VIEW_KERNEL, NULL },
	{ 0xC9F00000, 0, VIEW_MIRROR | VIEW_RAM_EXTRA1 | VIEW_KERNEL, NULL },
	/* Starts at memory + 31 * 2 MB. */
	{ 0x0BE00000, 0, VIEW_RAM_EXTRA2, NULL },
	{ 0x4BE00000, 0, VIEW_MIRROR | VIEW_RAM_EXTRA2, NULL },
	{ 0x8BE00000, 0, VIEW_MIRROR | VIEW_RAM_EXTRA2 | VIEW_KERNEL, NULL },
	{ 0xCBE00000, 0, VIEW_MIRROR | VIEW_RAM_EXTRA2 | VIEW_KERNEL, NULL }
	/* TODO: There are a few swizzled mirrors of VRAM, not sure about the best way to
	 * implement those. */
};

static bool null_page_wanted;

bool ProtectVideoPages(u32 address, u32 size, bool protect)
{
#if PPSSPP_VIDEO_MEMORY_FAULTS
	bool found   = false;
	bool success = true;
	bool ram, vram;
	size_t i;

	address = video_memory_canonical(address);
	vram    = address >= 0x04000000 && (u64)address + size <= 0x04200000;
	ram     = address >= 0x08000000 && (u64)address + size <= (u64)0x08000000 + g_MemorySize;
	if (!ram && !vram)
		return false;
	for (i = 0; i < ARRAY_SIZE(views); i++)
	{
		const view_t *view = &views[i];
		const u32 start    = video_memory_canonical(view->address);
		const u64 lo       = MAX(address, start);
		const u64 hi       = MIN((u64)address + size, (u64)start + view->size);

		if (!(view->flags & (VIEW_ANY_RAM | VIEW_VRAM)) || !view->at || hi <= lo)
			continue;
#if PPSSPP_PLATFORM(WINDOWS)
		{
			DWORD old;

			if (!VirtualProtect(view->at + (lo - start), (SIZE_T)(hi - lo), protect ? PAGE_NOACCESS : PAGE_READWRITE, &old))
				success = false;
		}
#else
		if (mprotect(view->at + (lo - start), (size_t)(hi - lo), protect ? PROT_NONE : PROT_READ | PROT_WRITE) != 0)
			success = false;
#endif
		found = true;
	}
	if (protect && !success)
		ProtectVideoPages(address, size, false);
	return found && success;
#else
	return false;
#endif
}

bool VideoGuestAddress(uintptr_t host_address, u32 *guest_address)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(views); i++)
	{
		const view_t *view    = &views[i];
		const uintptr_t start = (uintptr_t)view->at;

		if ((view->flags & (VIEW_ANY_RAM | VIEW_VRAM)) && start && host_address >= start && host_address - start < view->size)
		{
			*guest_address = video_memory_canonical(view->address + (u32)(host_address - start));
			return true;
		}
	}
	return false;
}

static bool is_wanted(const view_t *view)
{
#if PPSSPP_PLATFORM(IOS) && PPSSPP_ARCH(64BIT)
	/* We use a limited memory map on iOS with masking, we don't need to allocate the kernel space views. */
	if (view->flags & VIEW_KERNEL)
		return false;
#endif
	return view->size != 0 && (!(view->flags & VIEW_NULL_PAGE) || null_page_wanted);
}

/* Basically, 32-bit platforms can ignore views that are masked out anyway. */
static bool is_masked_out(const view_t *view)
{
#ifdef MASKED_PSP_MEMORY
	return (view->flags & VIEW_MIRROR) && (view->address & ~MEMVIEW32_MASK) != 0;
#else
	return false;
#endif
}

/* The next one that is wanted from *i on, with where it is in the arena; the one after it is in *i then. */
static view_t *next_view(size_t *i, size_t *offset, size_t *end)
{
	while (*i < ARRAY_SIZE(views))
	{
		view_t *view = &views[(*i)++];

		if (!is_wanted(view))
			continue;
		if (!(view->flags & VIEW_MIRROR))
			*offset = *end;
		*end = *offset + mem_arena_round(view->size);
		return view;
	}
	return NULL;
}

static void unmap_views(void)
{
	size_t i = 0, offset = 0, end = 0;
	view_t *view;

	while ((view = next_view(&i, &offset, &end)) != NULL)
	{
		if (view->at && !is_masked_out(view))
			mem_arena_unmap(offset, view->size, view->at);
	}
	for (i = 0; i < ARRAY_SIZE(views); i++)
		views[i].at = NULL;
}

/* Maps everything, or nothing. */
static bool map_views(void)
{
	size_t i = 0, offset = 0, end = 0;
	view_t *view;

	while ((view = next_view(&i, &offset, &end)) != NULL)
	{
		u8 *at;

		if (is_masked_out(view))
		{
			/* This is handled by address masking in 32-bit, no view needs to be created. */
			view->at = view[-1].at;
			continue;
		}
#ifdef MASKED_PSP_MEMORY
		at = g_memBase + (view->address & MEMVIEW32_MASK);
#else
		at = g_memBase + view->address;
#endif
		if (!mem_arena_map(offset, view->size, at))
		{
			unmap_views();
			return false;
		}
		view->at = at;
	}
	return true;
}

/* A window of addresses and what is seen in it */
static bool open_map(void)
{
	size_t i = 0, offset = 0, end = 0, total = 0;

	while (next_view(&i, &offset, &end) != NULL)
		total = MAX(total, end);
	/* It'll already have logged. */
	if (!mem_arena_open(total))
		return false;

	g_memBase = mem_arena_base();
	if (g_memBase)
	{
		if (map_views())
			return true;
	}
#if PPSSPP_ARCH(ARM64) && PPSSPP_PLATFORM(IOS)
	else
	{
		/* Try a whole range of possible bases, until we get a valid one. */
		uintptr_t address;

		for (address = 0x100000000ULL; address < 0x1FFFF0000ULL - 0x80000000ULL; address += 0x800000)
		{
			g_memBase = (u8 *)address;
			if (map_views())
			{
				INFO_LOG(LOG_MemMap, "Found valid memory base at %p", (void *)g_memBase);
				return true;
			}
		}
	}
#endif
	ERROR_LOG(LOG_MemMap, "Failed finding a memory base.");
	mem_arena_close();
	g_memBase = NULL;
	return false;
}

/* How much of RAM is in the piece that starts there */
static u32 piece_size(u32 start)
{
	return g_MemorySize > start ? MIN(g_MemorySize - start, MAX_VIEW_SIZE) : 0;
}

bool mem_map_init(bool null_page)
{
	size_t i;

	for (i = 0; i < ARRAY_SIZE(views); i++)
	{
		if (views[i].flags & VIEW_RAM)
			views[i].size = piece_size(0);
		else if (views[i].flags & VIEW_RAM_EXTRA1)
			views[i].size = piece_size(MAX_VIEW_SIZE);
		else if (views[i].flags & VIEW_RAM_EXTRA2)
			views[i].size = piece_size(MAX_VIEW_SIZE * 2);
	}
	null_page_wanted = null_page;
	if (!open_map())
		return false;
	INFO_LOG(LOG_MemMap, "Memory system initialized. Base at %p", (void *)g_memBase);
	MemFault_Init();
	return true;
}

void mem_map_shutdown(void)
{
	ResetVideoMemory();
	if (g_memBase)
	{
		unmap_views();
		mem_arena_close();
		g_memBase = NULL;
	}
	DEBUG_LOG(LOG_MemMap, "Memory system shut down.");
}

bool mem_map_active(void)
{
	return g_memBase != NULL;
}

/* With another size. If it can't be set up there is no memory map at all, and the base is NULL: don't
 * carry on writing to guest memory. */
static bool reopen_map(void)
{
	mem_map_shutdown();
	return mem_map_init(null_page_wanted);
}

/* Every size we actually use (32MB, 64MB, and the 76MB remasters) is a whole number of megabytes. */
static bool is_plausible_size(u32 size)
{
	return size != 0 && size <= MAX_VIEW_SIZE * 3 && (size & 0xFFFFF) == 0;
}

static void do_memory(PointerWrap *p, u32 start, u32 size)
{
	/* NULL where it is only measured */
	u8 *in_state = state_lend(p, size);

	if (!in_state)
		return;
	if (state_loading(p))
		parallel_memcpy(GetPointerWriteUnchecked(start), in_state, size);
	else
		parallel_memcpy(in_state, GetPointerWriteUnchecked(start), size);
}

void mem_map_do_state(PointerWrap *p)
{
	const u32 old_size = g_MemorySize;
	int ver;

	if (state_loading(p) || state_writing(p))
		__IoFinishReads();
	if ((state_loading(p) || state_writing(p)) && !ResolveAllVideoMemory())
	{
		state_fail(p);
		return;
	}
	ver = state_section(p, "Memory", 1, 3);
	if (!ver)
		return;

	if (ver < 2)
	{
		if (!g_RemasterMode)
			g_MemorySize = RAM_NORMAL_SIZE;
		g_PSPModel = PSP_MODEL_FAT;
	}
	else
	{
		STATE_DO(p, g_PSPModel);
		state_section_end(p, "PSPModel");
		/* In version 2 the size follows from the model, from 3 on it has its own place. */
		if (ver >= 3)
			STATE_DO(p, g_MemorySize);
		else if (!g_RemasterMode)
			g_MemorySize = g_PSPModel == PSP_MODEL_FAT ? RAM_NORMAL_SIZE : RAM_DOUBLE_SIZE;
		if (state_loading(p) && !is_plausible_size(g_MemorySize))
		{
			/* Straight out of the file, so don't map that - a bogus size makes the map
			 * fail to allocate, and we'd carry on writing RAM through a null base. */
			ERROR_LOG(LOG_MemMap, "Savestate specifies an implausible memory size: %08x", g_MemorySize);
			g_MemorySize = old_size;
			state_fail(p);
			return;
		}
	}
	if (old_size != g_MemorySize && !reopen_map())
	{
		ERROR_LOG(LOG_MemMap, "Failed to reinit memory to %08x bytes, restoring %08x", g_MemorySize, old_size);
		g_MemorySize = old_size;
		reopen_map();
		state_fail(p);
		return;
	}

	do_memory(p, PSP_GetKernelMemoryBase(), g_MemorySize);
	state_section_end(p, "RAM");
	do_memory(p, PSP_GetVidMemBase(), VRAM_SIZE);
	state_section_end(p, "VRAM");
	state_do(p, views[SCRATCHPAD_VIEW].at, SCRATCHPAD_SIZE);
	state_section_end(p, "ScratchPad");
	state_section_end(p, "Memory");
}

u32 mips_instruction_at(u32 address, bool original)
{
	u32 op;

	if (!IsValid4AlignedAddress(address))
		return 0;
	op = ReadUnchecked_U32(address);
	/* We assume the caller has locked the jit, if necessary. */
	if (MIPS_IS_RUNBLOCK(op))
		op = jit_original_op(op);
	if (original && MIPS_IS_REPLACEMENT(op))
	{
		u32 replaced;

		if (replaced_instruction(address, &replaced))
			return replaced;
		ERROR_LOG(LOG_MemMap, "Replacement, but no replacement op? %08x", op);
	}
	return op;
}
