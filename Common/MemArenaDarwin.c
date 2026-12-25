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

#include "ppsspp_config.h"
#include "Common/MemArena.h"

#if defined(__APPLE__)

#include <mach/mach.h>
#include <mach/vm_map.h>

#include "Common/LogC.h"

/* iOS has no shared memory for apps outside of a group, so views are made with vm_remap. */

#if PPSSPP_ARCH(64BIT)
#define WINDOW_SIZE 0xE1000000
#else
#define WINDOW_SIZE 0x10000000
#endif

static vm_address_t memory;
static vm_size_t memory_size;
static u8 *base;

size_t mem_arena_round(size_t size)
{
	return size;
}

bool mem_arena_open(size_t size)
{
	memory_size = size;
	if (vm_allocate(mach_task_self(), &memory, size, VM_FLAGS_ANYWHERE) != KERN_SUCCESS)
	{
		ERROR_LOG(LOG_MemMap, "Failed to grab a block of virtual memory");
		return false;
	}
#if !(PPSSPP_PLATFORM(IOS) && PPSSPP_ARCH(64BIT))
	{
		vm_address_t address = 0;

		/* Don't need the memory now, was just probing. */
		if (vm_allocate(mach_task_self(), &address, WINDOW_SIZE, VM_FLAGS_ANYWHERE) != KERN_SUCCESS)
		{
			mem_arena_close();
			return false;
		}
		vm_deallocate(mach_task_self(), address, WINDOW_SIZE);
		base = (u8 *)address;
	}
#endif
	return true;
}

u8 *mem_arena_base(void)
{
	return base;
}

bool mem_arena_map(size_t offset, size_t size, u8 *at)
{
	vm_address_t target    = (vm_address_t)at;
	vm_prot_t protection     = 0;
	vm_prot_t max_protection = 0;
	const kern_return_t result = vm_remap(mach_task_self(), &target, size, 0, false, mach_task_self(), memory + offset, false,
		&protection, &max_protection, VM_INHERIT_DEFAULT);

	/* 1 is KERN_INVALID_ADDRESS, 3 KERN_NO_SPACE and 4 KERN_INVALID_ARGUMENT. */
	if (result != KERN_SUCCESS)
		ERROR_LOG(LOG_MemMap, "vm_remap failed (%d) from offset %x of size %x to %p", (int)result, (unsigned)offset, (unsigned)size, (void *)at);
	return result == KERN_SUCCESS;
}

void mem_arena_unmap(size_t offset, size_t size, u8 *at)
{
	(void)offset;
	vm_deallocate(mach_task_self(), (vm_address_t)at, size);
}

void mem_arena_close(void)
{
	vm_deallocate(mach_task_self(), memory, memory_size);
	memory      = 0;
	memory_size = 0;
	base        = NULL;
}

#endif
