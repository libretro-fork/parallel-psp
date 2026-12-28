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

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include "ppsspp_config.h"

#include "Common/CommonTypes.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"

#if defined(__SWITCH__)

#include <malloc.h>

#define SWITCH_PAGE 0x1000

/* Code goes into memory with two mappings, one to write it and one to run it: see CodeBlock.h. */
void *AllocateExecutableMemory(size_t size)
{
	(void)size;
	return NULL;
}

void FreeExecutableMemory(void *ptr, size_t size)
{
	(void)ptr;
	(void)size;
}

void *AllocateMemoryPages(size_t size, uint32_t flags)
{
	(void)flags;
	return memalign(SWITCH_PAGE, (size + SWITCH_PAGE - 1) & ~(size_t)(SWITCH_PAGE - 1));
}

void FreeMemoryPages(void *ptr, size_t size)
{
	(void)size;
	free(ptr);
}

void *AllocateAlignedMemory(size_t size, size_t alignment)
{
	return memalign(alignment, size);
}

void FreeAlignedMemory(void *ptr)
{
	free(ptr);
}

bool ProtectMemoryPages(const void *ptr, size_t size, uint32_t flags)
{
	(void)ptr;
	(void)size;
	(void)flags;
	return true;
}

int GetMemoryProtectPageSize(void)
{
	return SWITCH_PAGE;
}

#else

#ifdef _WIN32
#include "Common/CommonWindows.h"
#include <malloc.h>
#else
#include <errno.h>
#include <sys/mman.h>
#include <unistd.h>
#ifdef __ANDROID__
#include <malloc.h>
#endif
#endif

#if !defined(MAP_ANON) && defined(MAP_ANONYMOUS)
#define MAP_ANON MAP_ANONYMOUS
#endif

/* Where the core itself is: code wants to be near it. */
static int hint_location;

int GetMemoryProtectPageSize(void)
{
	static int page_size;

	if (!page_size)
	{
#ifdef _WIN32
		SYSTEM_INFO info;

		GetSystemInfo(&info);
		page_size = (int)info.dwPageSize;
#else
		page_size = (int)sysconf(_SC_PAGESIZE);
#endif
	}
	return page_size;
}

static uintptr_t round_to_page(uintptr_t x)
{
	const uintptr_t mask = (uintptr_t)GetMemoryProtectPageSize() - 1;

	return (x + mask) & ~mask;
}

#ifdef _WIN32

static DWORD protection(uint32_t flags)
{
	/* (nothing can be write-only) */
	switch (flags)
	{
	case 0:
		return PAGE_NOACCESS;
	case MEM_PROT_READ:
		return PAGE_READONLY;
	case MEM_PROT_WRITE:
	case MEM_PROT_READ | MEM_PROT_WRITE:
		return PAGE_READWRITE;
	case MEM_PROT_EXEC:
		return PAGE_EXECUTE;
	case MEM_PROT_READ | MEM_PROT_EXEC:
		return PAGE_EXECUTE_READ;
	default:
		return PAGE_EXECUTE_READWRITE;
	}
}

static void *map_pages(void *where, size_t size, DWORD type, DWORD protect)
{
#if PPSSPP_PLATFORM(UWP)
	return VirtualAllocFromApp(where, size, type, protect);
#else
	return VirtualAlloc(where, size, type, protect);
#endif
}

#if PPSSPP_ARCH(AMD64)
static uintptr_t last_executable;

/* Below the core, at most 2 GB away. */
static void *find_near(size_t size)
{
	const uintptr_t core = (uintptr_t)&hint_location;
	MEMORY_BASIC_INFORMATION info;

	if (!last_executable)
		last_executable = core - GetMemoryProtectPageSize();
	last_executable -= size;

	while (VirtualQuery((void *)last_executable, &info, sizeof(info)) == sizeof(info))
	{
		if (last_executable + 0x80000000 < core)
			return NULL;
		if (info.State != MEM_FREE)
			last_executable = (uintptr_t)info.AllocationBase - size;
		else if ((uintptr_t)info.BaseAddress + (uintptr_t)info.RegionSize >= last_executable + size &&
			(uintptr_t)info.BaseAddress <= last_executable)
			return (void *)last_executable;
		else
			last_executable -= size;
	}
	return NULL;
}
#endif

void *AllocateExecutableMemory(size_t size)
{
	const DWORD protect = PlatformIsWXExclusive() ? PAGE_READWRITE : PAGE_EXECUTE_READWRITE;
	void *ptr = NULL;

	size = round_to_page(size);
#if PPSSPP_ARCH(AMD64)
	if ((uintptr_t)&hint_location > 0xFFFFFFFFULL)
	{
		void *near_core = find_near(size);

		if (!near_core)
		{
			/* From the top again: what was freed isn't looked at otherwise. */
			last_executable = 0;
			near_core = find_near(size);
		}
		/* It can still be refused: the address is rounded down to 64K, and other threads
		 * allocate too. Code further away runs as well, thanks to "RipAccessible". */
		if (near_core)
			ptr = map_pages(near_core, size, MEM_RESERVE | MEM_COMMIT, protect);
		if (!ptr)
			WARN_LOG(LOG_Common, "Unable to get nearby executable memory for jit. Proceeding with far memory.");
	}
#endif
	if (!ptr)
		ptr = map_pages(NULL, size, MEM_RESERVE | MEM_COMMIT, protect);
	if (!ptr)
		ERROR_LOG(LOG_MemMap, "Failed to allocate executable memory (%d)", (int)size);
	return ptr;
}

void *AllocateMemoryPages(size_t size, uint32_t flags)
{
	void *ptr = map_pages(NULL, round_to_page(size), MEM_COMMIT, protection(flags));

	if (!ptr)
		ERROR_LOG(LOG_MemMap, "Failed to allocate raw memory pages");
	return ptr;
}

void FreeMemoryPages(void *ptr, size_t size)
{
	(void)size;
	if (ptr && !VirtualFree(ptr, 0, MEM_RELEASE))
		ERROR_LOG(LOG_MemMap, "FreeMemoryPages failed, error %u", (unsigned)GetLastError());
}

void *AllocateAlignedMemory(size_t size, size_t alignment)
{
	return _aligned_malloc(size, alignment);
}

void FreeAlignedMemory(void *ptr)
{
	_aligned_free(ptr);
}

bool ProtectMemoryPages(const void *ptr, size_t size, uint32_t flags)
{
	DWORD before;
#if PPSSPP_PLATFORM(UWP)
	const BOOL ok = VirtualProtectFromApp((void *)ptr, size, protection(flags), &before);
#else
	const BOOL ok = VirtualProtect((void *)ptr, size, protection(flags), &before);
#endif

	if (!ok)
		ERROR_LOG(LOG_MemMap, "ProtectMemoryPages failed, error %u", (unsigned)GetLastError());
	return ok != 0;
}

#else

static int protection(uint32_t flags)
{
	return ((flags & MEM_PROT_READ) ? PROT_READ : 0) | ((flags & MEM_PROT_WRITE) ? PROT_WRITE : 0) |
		((flags & MEM_PROT_EXEC) ? PROT_EXEC : 0);
}

void *AllocateExecutableMemory(size_t size)
{
	static uintptr_t hint;
	void *ptr;

#if PPSSPP_ARCH(AMD64)
	const uintptr_t core = (uintptr_t)&hint_location;

	/* Near the core if that is high up, or else at 0.5 GB. */
	if (!hint)
		hint = core > 0xFFFFFFFFULL ? round_to_page(core) - 0x20000000 : 0x20000000;
	else if (hint > 0xFFFFFFFFULL)
		hint -= round_to_page(size);
#else
	(void)hint_location;
#endif

	/* PROT_EXEC is for later where memory can't be both. */
	ptr = mmap((void *)hint, size, PROT_READ | PROT_WRITE | (PlatformIsWXExclusive() ? 0 : PROT_EXEC), MAP_ANON | MAP_PRIVATE, -1, 0);
	if (ptr == MAP_FAILED)
	{
		ERROR_LOG(LOG_MemMap, "Failed to allocate executable memory (%d) errno=%d", (int)size, errno);
		return NULL;
	}

#if PPSSPP_ARCH(AMD64)
	if (hint <= 0xFFFFFFFFULL)
	{
		/* What is freed isn't used again, so it starts over once it is too far. */
		hint += round_to_page(size);
		if (hint - core >= 0x70000000)
			hint = 0;
	}
#endif
	return ptr;
}

void *AllocateMemoryPages(size_t size, uint32_t flags)
{
	void *ptr = mmap(NULL, round_to_page(size), protection(flags), MAP_ANON | MAP_PRIVATE, -1, 0);

	if (ptr == MAP_FAILED)
	{
		ERROR_LOG(LOG_MemMap, "Failed to allocate raw memory pages: errno=%d", errno);
		return NULL;
	}
	return ptr;
}

void FreeMemoryPages(void *ptr, size_t size)
{
	if (ptr)
		munmap(ptr, round_to_page(size));
}

void *AllocateAlignedMemory(size_t size, size_t alignment)
{
#ifdef __ANDROID__
	return memalign(alignment, size);
#else
	void *ptr = NULL;

	return posix_memalign(&ptr, alignment, size) == 0 ? ptr : NULL;
#endif
}

void FreeAlignedMemory(void *ptr)
{
	free(ptr);
}

bool ProtectMemoryPages(const void *ptr, size_t size, uint32_t flags)
{
	const uintptr_t start = (uintptr_t)ptr & ~((uintptr_t)GetMemoryProtectPageSize() - 1);
	const uintptr_t end = round_to_page((uintptr_t)ptr + size);

	if (mprotect((void *)start, end - start, protection(flags)) == 0)
		return true;
	ERROR_LOG(LOG_MemMap, "mprotect failed (%p)! errno=%d (%s)", (void *)start, errno, strerror(errno));
	return false;
}

#endif

void FreeExecutableMemory(void *ptr, size_t size)
{
	FreeMemoryPages(ptr, size);
}

#endif

bool PlatformIsWXExclusive(void)
{
	/* Even without block linking, this should still be much faster than the IR interpreter.
	 * (The Switch is W^X too, but there the memory has two mappings.) */
#if PPSSPP_PLATFORM(IOS) || PPSSPP_PLATFORM(UWP) || defined(__OpenBSD__)
	return true;
#elif PPSSPP_PLATFORM(MAC) && PPSSPP_ARCH(ARM64)
	return true;
#else
	/* True here lets you test the W^X path on Windows and other platforms. */
	return false;
#endif
}
