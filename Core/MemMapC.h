/* Copyright (C) 2003 Dolphin Project / 2012 PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.	See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official SVN repository and contact information can be found at
 * http://code.google.com/p/dolphin-emu/ */

/* The guest's memory. */

#pragma once

#include "ppsspp_config.h"

#include <string.h>
#include <stddef.h>
#include <boolean.h>
#include <retro_inline.h>
#include <retro_atomic.h>

#include "Common/CommonTypes.h"

/* Guest pages the GPU fills on their first access: protected, and filled on the fault. */
#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
#define PPSSPP_VIDEO_MEMORY_FAULTS 1
#elif PPSSPP_PLATFORM(LINUX) || PPSSPP_PLATFORM(MAC)
#define PPSSPP_VIDEO_MEMORY_FAULTS 1
#else
#define PPSSPP_VIDEO_MEMORY_FAULTS 0
#endif

/* Some systems have such limited memory management that we need to mask even in 64-bit mode.
 * With the sanitizer, too. */
#if PPSSPP_ARCH(32BIT) || PPSSPP_PLATFORM(UWP) || USE_ASAN || PPSSPP_PLATFORM(IOS) || defined(__EMSCRIPTEN__)
#define MASKED_PSP_MEMORY
#endif

/* The PPGe font atlas doesn't live in emulated RAM, but the GE still needs an address to texture
 * from, so it gets this one, which is translated to a host pointer where it's used.
 * The top 4 bits must be zero due to how the address is stored in the gstate. */
#define PPGE_ATLAS_FAKE_ADDRESS 0x03000000u

enum {
	/* g_PSPModel */
	PSP_MODEL_FAT   = 0,
	PSP_MODEL_SLIM  = 1,

	/* This may be adjusted by remaster games. */
	RAM_NORMAL_SIZE = 0x02000000,
	/* Used if the PSP model is PSP-2000 (Slim). */
	RAM_DOUBLE_SIZE = RAM_NORMAL_SIZE * 2,

	VRAM_SIZE       = 0x00200000,

	SCRATCHPAD_SIZE = 0x00004000,

	/* This wraparound should work for PSP too. */
	MEMVIEW32_MASK  = 0x3FFFFFFF
};

/* The guest's address 0. In 64-bit, this might point above the 32-bit limit. In 32-bit, offsets
 * are masked with MEMVIEW32_MASK. */
extern u8 *g_memBase;

/* This replaces RAM_NORMAL_SIZE at runtime. */
extern u32 g_MemorySize;
extern u32 g_PSPModel;
/* Size of RAM (from 0x08000000) that the user partition may extend into. 0 means all of
 * g_MemorySize. Smaller only for homebrew on a PSP-2000+ that doesn't ask for the extra RAM
 * (see CPU_Init). */
extern u32 g_UserPartitionSize;

/* The size of the atlas, or 0 when PPGe isn't initialized. Set up by PPGeDraw.c. */
extern u32 g_ppgeAtlasFakeSize;

#if PPSSPP_VIDEO_MEMORY_FAULTS
extern retro_atomic_int_t g_videoMemoryPending;
#endif
bool ResolveVideoMemory(u32 address, u32 size);

/* All of it, with g_MemorySize of RAM. With null_page there is something at address 0 too. */
bool mem_map_init(bool null_page);
void mem_map_shutdown(void);
/* False when it has already been shut down. */
bool mem_map_active(void);
struct PointerWrap;
void mem_map_do_state(struct PointerWrap *p);

/* These stop the game or log (see Core_MemoryException) where the address isn't valid. */
u8  ReadOrException_U8(u32 address);
u16 ReadOrException_U16(u32 address);
u32 ReadOrException_U32(u32 address);
void WriteOrException_U8(u8 data, u32 address);
void WriteOrException_U16(u16 data, u32 address);
void WriteOrException_U32(u32 data, u32 address);

u8 *GetPointerWriteOrException(u32 address);
const u8 *GetPointerOrException(u32 address);
u8 *GetPointerWriteRangeOrException(u32 address, u32 size);
const u8 *GetPointerRangeOrException(u32 address, u32 size);

bool IsRAMAddress(u32 address);
bool IsScratchpadAddress(u32 address);

static INLINE bool IsPPGEAtlasFakeAddress(u32 addr, u32 *offset) {
	if (addr >= PPGE_ATLAS_FAKE_ADDRESS && addr < PPGE_ATLAS_FAKE_ADDRESS + g_ppgeAtlasFakeSize) {
		if (offset)
			*offset = addr - PPGE_ATLAS_FAKE_ADDRESS;
		return true;
	}
	return false;
}

/* Whether some of it is still on the GPU. Only the emulation thread can fill that. */
static INLINE bool IsVideoMemoryPending(void) {
#if PPSSPP_VIDEO_MEMORY_FAULTS
	return retro_atomic_load_acquire_int(&g_videoMemoryPending) != 0;
#else
	return false;
#endif
}

/* Native accesses must make GPU side effects visible to the compiler too.
 * Generated JIT accesses use the protected memory mappings instead. */
static INLINE void PrepareVideoMemoryAccess(u32 address, u32 size) {
#if PPSSPP_VIDEO_MEMORY_FAULTS
	if (retro_atomic_load_acquire_int(&g_videoMemoryPending))
		ResolveVideoMemory(address, size);
#endif
}

static INLINE u8* GetPointerWriteUnchecked(const u32 address) {
	PrepareVideoMemoryAccess(address, 1);
#ifdef MASKED_PSP_MEMORY
	return (u8 *)(g_memBase + (address & MEMVIEW32_MASK));
#else
	return (u8 *)(g_memBase + address);
#endif
}

static INLINE const u8* GetPointerUnchecked(const u32 address) {
	PrepareVideoMemoryAccess(address, 1);
#ifdef MASKED_PSP_MEMORY
	return (const u8 *)(g_memBase + (address & MEMVIEW32_MASK));
#else
	return (const u8 *)(g_memBase + address);
#endif
}

static INLINE u64 ReadUnchecked_U64(const u32 address) {
	PrepareVideoMemoryAccess(address, 8);
#ifdef MASKED_PSP_MEMORY
	return *(guest_u64 *)(g_memBase + (address & MEMVIEW32_MASK));
#else
	return *(guest_u64 *)(g_memBase + address);
#endif
}

static INLINE u32 ReadUnchecked_U32(const u32 address) {
	PrepareVideoMemoryAccess(address, 4);
#ifdef MASKED_PSP_MEMORY
	return *(u32 *)(g_memBase + (address & MEMVIEW32_MASK));
#else
	return *(u32 *)(g_memBase + address);
#endif
}

static INLINE float ReadUnchecked_Float(const u32 address) {
	PrepareVideoMemoryAccess(address, 4);
#ifdef MASKED_PSP_MEMORY
	return *(float *)(g_memBase + (address & MEMVIEW32_MASK));
#else
	return *(float *)(g_memBase + address);
#endif
}

static INLINE u16 ReadUnchecked_U16(const u32 address) {
	PrepareVideoMemoryAccess(address, 2);
#ifdef MASKED_PSP_MEMORY
	return *(u16 *)(g_memBase + (address & MEMVIEW32_MASK));
#else
	return *(u16 *)(g_memBase + address);
#endif
}

static INLINE u8 ReadUnchecked_U8(const u32 address) {
	PrepareVideoMemoryAccess(address, 1);
#ifdef MASKED_PSP_MEMORY
	return (*(u8 *)(g_memBase + (address & MEMVIEW32_MASK)));
#else
	return (*(u8 *)(g_memBase + address));
#endif
}

static INLINE void WriteUnchecked_U64(u64 data, u32 address) {
	PrepareVideoMemoryAccess(address, 8);
#ifdef MASKED_PSP_MEMORY
	*(guest_u64 *)(g_memBase + (address & MEMVIEW32_MASK)) = data;
#else
	*(guest_u64 *)(g_memBase + address) = data;
#endif
}

static INLINE void WriteUnchecked_U32(u32 data, u32 address) {
	PrepareVideoMemoryAccess(address, 4);
#ifdef MASKED_PSP_MEMORY
	*(u32 *)(g_memBase + (address & MEMVIEW32_MASK)) = data;
#else
	*(u32 *)(g_memBase + address) = data;
#endif
}

static INLINE void WriteUnchecked_Float(float data, u32 address) {
	PrepareVideoMemoryAccess(address, 4);
#ifdef MASKED_PSP_MEMORY
	*(float *)(g_memBase + (address & MEMVIEW32_MASK)) = data;
#else
	*(float *)(g_memBase + address) = data;
#endif
}

static INLINE void WriteUnchecked_U16(u16 data, u32 address) {
	PrepareVideoMemoryAccess(address, 2);
#ifdef MASKED_PSP_MEMORY
	*(u16 *)(g_memBase + (address & MEMVIEW32_MASK)) = data;
#else
	*(u16 *)(g_memBase + address) = data;
#endif
}

static INLINE void WriteUnchecked_U8(u8 data, u32 address) {
	PrepareVideoMemoryAccess(address, 1);
#ifdef MASKED_PSP_MEMORY
	(*(u8 *)(g_memBase + (address & MEMVIEW32_MASK))) = data;
#else
	(*(u8 *)(g_memBase + address)) = data;
#endif
}

/* Note that VRAM is not mirrored up into kernel space. So we use BF800000 instead of 3F800000 to check for VRAM addresses. */
static INLINE bool IsVRAMAddress(const u32 address) {
	return ((address & 0xBF800000) == 0x04000000);
}

/* TODO: To re-evaluate. */
static INLINE bool IsMMIOAccess(const u32 address) {
	return ((address & 0xFC000000) == 0xBC000000);
}

/* 0x08000000 -> 0x08800000 */
static INLINE bool IsKernelAddress(const u32 address) {
	return ((address & 0x3F800000) == 0x08000000);
}

/* 0x08000000 -> 0x08400000 */
static INLINE bool IsKernelAndNotVolatileAddress(const u32 address) {
	return ((address & 0x3FC00000) == 0x08000000);
}

static INLINE void MemcpyFromGuestUnchecked(void *to_data, const u32 from_address, const u32 len) {
	PrepareVideoMemoryAccess(from_address, len);
	memcpy(to_data, GetPointerUnchecked(from_address), len);
}

static INLINE void MemcpyToGuestUnchecked(const u32 to_address, const void *from_data, const u32 len) {
	PrepareVideoMemoryAccess(to_address, len);
	memcpy(GetPointerWriteUnchecked(to_address), from_data, len);
}

static INLINE void MemcpyGuestUnchecked(const u32 to_address, const u32 from_address, const u32 len) {
	PrepareVideoMemoryAccess(to_address, len);
	MemcpyFromGuestUnchecked(GetPointerWriteUnchecked(to_address), from_address, len);
}

static INLINE bool AddressesEqualAfterMask(const u32 address1, const u32 address2) {
	return (address1 & 0x3FFFFFFF) == (address2 & 0x3FFFFFFF);
}

/* Applies to user mode.
 * Without a length, IsValidAddress is generally semi-meaningless, unless it's about a single byte access. For larger accesses, use IsValid4AlignedAddress
 * etc when appropriate, or for longer sizes, use IsValidRange or IsValid4AlignedRange for example. Checking aligned-ness helps avoid the problem
 * of reading past the last byte, say reading 4 bytes at offset 5 of a memory sized 8. */
static INLINE bool IsValidAddress(const u32 address) {
	if ((address & 0x3E000000) == 0x08000000) {
		return true;
	} else if ((address & 0xBF800000) == 0x04000000) {
		return true;  /* 0xBxx above: Let's disallow kernel-flagged VRAM. We don't have it mapped and I am not sure if it's accessible. */
	} else if ((address & 0x3FFFC000) == 0x00010000) {
		return true;
	} else if ((address & 0x3FFFFFFF) >= 0x08000000 && (address & 0x3FFFFFFF) < 0x08000000 + g_MemorySize) {
		return true;
	} else {
		return false;
	}
}

static INLINE bool IsValid2AlignedAddress(const u32 address) {
	if ((address & 0x3E000001) == 0x08000000) {
		return true;
	} else if ((address & 0xBF800001) == 0x04000000) {
		return true;  /* 0xBxx above: Let's disallow kernel-flagged VRAM. We don't have it mapped and I am not sure if it's accessible. */
	} else if ((address & 0x3FFFC001) == 0x00010000) {
		return true;
	} else if ((address & 0x3FFFFFFF) >= 0x08000000 && (address & 0x3FFFFFFF) < 0x08000000 + g_MemorySize) {
		return (address & 1) == 0;
	} else {
		return false;
	}
}

static INLINE bool IsValid4AlignedAddress(const u32 address) {
	if ((address & 0x3E000003) == 0x08000000) {
		return true;
	} else if ((address & 0xBF800003) == 0x04000000) {
		return true;  /* 0xBxx above: Let's disallow kernel-flagged VRAM. We don't have it mapped and I am not sure if it's accessible. */
	} else if ((address & 0x3FFFC003) == 0x00010000) {
		return true;
	} else if ((address & 0x3FFFFFFF) >= 0x08000000 && (address & 0x3FFFFFFF) < 0x08000000 + g_MemorySize) {
		return (address & 3) == 0;
	} else {
		return false;
	}
}

static INLINE u32 MaxSizeAtAddress(const u32 address) {
	if ((address & 0x3E000000) == 0x08000000) {
		return 0x08000000 + g_MemorySize - (address & 0x3FFFFFFF);
	} else if ((address & 0xBF800000) == 0x04000000) {
		return 0x04800000 - (address & 0x3FFFFFFF);  /* VRAM. Same 0xBxx trick as above, modified for this use case. */
	} else if ((address & 0x3FFFC000) == 0x00010000) {
		return 0x00014000 - (address & 0x3FFFFFFF);
	} else if ((address & 0x3FFFFFFF) >= 0x08000000 && (address & 0x3FFFFFFF) < 0x08000000 + g_MemorySize) {
		return 0x08000000 + g_MemorySize - (address & 0x3FFFFFFF);
	} else {
		return 0;
	}
}

static INLINE const char *GetCharPointerUnchecked(const u32 address) {
	return (const char *)GetPointerUnchecked(address);
}

/* Differences from the above functions: Check for 16-byte alignment, disallow scratchpad (can't texture from there, I don't think). */
static INLINE bool IsValidTextureAddress(const u32 address) {
	if ((address & 0x3E00000F) == 0x08000000) {
		return true;  /* Can texture from RAM (not sure if kernel RAM too, but let's allow it). */
	} else if ((address & 0xBF80000F) == 0x04000000) {
		return true;  /* 0xBxx above: Let's disallow kernel-flagged VRAM. We don't have it mapped and I am not sure if it's accessible. */
	} else if ((address & 0x0F) == 0 && (address & 0x3FFFFFFF) >= 0x08000000 && ((address & 0x3FFFFFFF) < 0x08000000 + g_MemorySize)) {
		/* Extended RAM. This used to repeat the first branch's full mask, which made it dead code -
		 * only the 16-byte alignment part of it belongs here. */
		return true;
	} else if (IsPPGEAtlasFakeAddress(address, NULL)) {
		return true;  /* PPGe atlas texture */
	} else {
		/* Can't texture from scratchpad or other kinds of memory. */
		return false;
	}
}

/* This is a bit of a hack, to let the JITs and interpreters know where to apply kernel
 * mode restrictions on instruction emulation (and where to use slow memory handlers that can handle MMIO). */
static INLINE bool IsKernelCodeAddress(u32 address) {
	address &= 0x3FFFFFFF;
	return ((address & 0x0F800003) == 0x08000000) && address >= 0x08000100;
}

/* I believe this is the same, but let's keep a separate function. */
static INLINE bool IsValidCLUTAddress(const u32 address) {
	return IsValidTextureAddress(address);
}

/* NOTE: Unlike the similar IsValidRange/IsValidAddress functions, this one is linear cost vs the size of the string,
 * for hopefully-obvious reasons. */
static INLINE bool IsValidNullTerminatedString(const u32 address) {
	u32 max_size = MaxSizeAtAddress(address);
	return max_size != 0 && memchr(GetCharPointerUnchecked(address), '\0', max_size) != NULL;
}

static INLINE u32 ClampValidSizeAt(const u32 address, const u32 requestedSize) {
	u32 max_size = MaxSizeAtAddress(address);
	if (requestedSize > max_size) {
		return max_size;
	}
	return requestedSize;
}

/* NOTE: If size == 0, any address will be accepted. This may not be ideal for all cases. */
static INLINE bool IsValidRange(const u32 address, const u32 size) {
	return ClampValidSizeAt(address, size) == size;
}

/* NOTE: If size == 0, any address will be accepted. This may not be ideal for all cases.
 * Also, length is not checked for alignment. */
static INLINE bool IsValid4AlignedRange(const u32 address, const u32 size) {
	if (address & 3) {
		return false;
	}
	return ClampValidSizeAt(address, size) == size;
}

/* Used for auto-converted char * parameters, which can sometimes legitimately be null -
 * so we don't want to get caught in GetPointer's crash reporting
 * TODO: This should use IsValidNullTerminatedString, but may be expensive since this is used so much - needs evaluation. */
static INLINE const char *GetCharPointer(const u32 address) {
	if (address && IsValidAddress(address)) {
		return GetCharPointerUnchecked(address);
	} else {
		return NULL;
	}
}

/* Remaps the host pointer (potentially 64bit) into the 32bit virtual pointer, no checks are made */
static INLINE u32 GetAddressFromHostPointerUnchecked(const void* host_ptr) {
	return (u32)((const u8 *)host_ptr - g_memBase);
}

/* Remaps the host pointer (potentially 64bit) into the 32bit virtual pointer with checks */
static INLINE u32 GetAddressFromHostPointer(const void* host_ptr) {
	u32 address = GetAddressFromHostPointerUnchecked(host_ptr);
	if (!IsValidAddress(address)) {
		/* Somehow report the error? */
		return 0;
	}
	return address;
}

/* PrepareVideoMemoryAccess() for a pointer that may also be to memory of ours */
static INLINE void PrepareVideoMemoryPointer(const void *host_ptr, int size) {
	const uintptr_t at = (uintptr_t)host_ptr - (uintptr_t)g_memBase;

	if (host_ptr && size > 0 && at < 0x50000000 && IsValidRange((u32)at, (u32)size))
		PrepareVideoMemoryAccess((u32)at, (u32)size);
}

/* Like GetPointer, but bad values don't result in a memory exception, instead NULL is returned. */
static INLINE const u8* GetPointerOrNull(const u32 address) {
	return IsValidAddress(address) ? GetPointerUnchecked(address) : NULL;
}

/* These log and do nothing where the guest's range isn't valid. */
static INLINE void MemcpyToGuest(u32 to_address, const void *from_data, u32 len) {
	u8 *to = GetPointerWriteRangeOrException(to_address, len);
	if (to)
		memcpy(to, from_data, len);
}

static INLINE void MemcpyFromGuest(void *to_data, u32 from_address, u32 len) {
	const u8 *from = GetPointerRangeOrException(from_address, len);
	if (from)
		memcpy(to_data, from, len);
}

static INLINE void MemcpyGuest(u32 to_address, u32 from_address, u32 len) {
	u8 *to = GetPointerWriteRangeOrException(to_address, len);
	const u8 *from = to ? GetPointerRangeOrException(from_address, len) : NULL;
	if (from)
		memcpy(to, from, len);
}

static INLINE void MemsetGuest(u32 address, u8 value, u32 size) {
	if (size != 0 && IsValidRange(address, size))
		memset(GetPointerWriteUnchecked(address), value, size);
}

/* A guest structure at an address, or NULL if it isn't all in valid memory. */
static INLINE void *GuestStruct(u32 address, u32 size) {
	return IsValidRange(address, size) ? GetPointerWriteUnchecked(address) : NULL;
}
#define GUEST_PTR(type, address) ((type *)GuestStruct((address), (u32)sizeof(type)))

/* Where things are. */
static INLINE u32 PSP_GetScratchpadMemoryBase(void) { return 0x00010000; }
static INLINE u32 PSP_GetScratchpadMemoryEnd(void) { return 0x00014000; }
static INLINE u32 PSP_GetVidMemBase(void) { return 0x04000000; }
static INLINE u32 PSP_GetVidMemEnd(void) { return 0x04800000; }
static INLINE u32 PSP_GetKernelMemoryBase(void) { return 0x08000000; }
static INLINE u32 PSP_GetKernelMemoryEnd(void) { return 0x08400000; }
/* "Volatile" RAM can be requested by the game through sceKernelVolatileMemTryLock. */
static INLINE u32 PSP_GetVolatileMemoryStart(void) { return 0x08400000; }
static INLINE u32 PSP_GetVolatileMemoryEnd(void) { return 0x08800000; }
static INLINE u32 PSP_GetUserMemoryBase(void) { return 0x08800000; }
static INLINE u32 PSP_GetUserMemoryEnd(void) { return PSP_GetKernelMemoryBase() + g_MemorySize; }
/* Where the user memory partition ends. Usually PSP_GetUserMemoryEnd(), which is the end of mapped RAM. */
static INLINE u32 PSP_GetUserPartitionEnd(void) { return PSP_GetKernelMemoryBase() + (g_UserPartitionSize ? g_UserPartitionSize : g_MemorySize); }
