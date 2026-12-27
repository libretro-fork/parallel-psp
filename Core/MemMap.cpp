// Copyright (C) 2003 Dolphin Project / 2012 PPSSPP Project

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include "ppsspp_config.h"

#include <algorithm>

#include "Common/CommonTypes.h"
#include "Common/MemArena.h"
#include "Common/Serialize/Serializer.h"
#include "Common/Serialize/SerializeFuncs.h"

#include "Core/System.h"
#include "Core/Core.h"
#include "Core/ConfigValues.h"
#include "Core/HDRemaster.h"
#include "Core/HLE/ReplaceTables.h"
#include "Core/MemMap.h"
#include "Core/MemFault.h"
#include "Core/HW/VideoMemory.h"
#if PPSSPP_PLATFORM(WINDOWS) && !PPSSPP_PLATFORM(UWP)
#include "Common/CommonWindows.h"
#elif PPSSPP_VIDEO_MEMORY_FAULTS
#include <sys/mman.h>
#endif
#include "Core/MIPS/MIPS.h"
#include "Core/MIPS/JitCommon/JitCommon.h"
#include "Common/Thread/Workers.h"

// The base pointer to the auto-mirrored arena.
u8 *g_memBase;
// Holds the ending address of the PSP's user space. Required for HD Remasters to work properly.
u32 g_MemorySize;
// Used to store the PSP model on game startup.
u32 g_PSPModel;
u32 g_UserPartitionSize;

namespace Memory {


u8 *m_pNullPage;
u8 *m_pPhysicalScratchPad;
u8 *m_pUncachedScratchPad;
u8 *m_pKernelScratchPad;
u8 *m_pUncachedKernelScratchPad;
// 64-bit: Pointers to high-mem mirrors
// 32-bit: Same as above
u8 *m_pPhysicalRAM[3];
u8 *m_pUncachedRAM[3];
u8 *m_pKernelRAM[3];	// RAM mirrored up to "kernel space". Fully accessible at all times currently.
// Technically starts at 0xA0000000, which we don't properly support (but we don't really support kernel code.)
// This matches how we handle 32-bit masking.
u8 *m_pUncachedKernelRAM[3];

// VRAM is mirrored 4 times.  The second and fourth mirrors are swizzled, so actually it's not correct
// to mirror them like we do here unfortunately.
// In practice, a game accessing the mirrors most likely is deswizzling the depth buffer, and things mostly work out
// since when we write to the depth buffer (like with the depth rasterizer or the software renderer)
// we write unswizzled data anyway. There are some exceptions, Silent Hill abuses the swizzling in ways that break
// our software renderer.
static u8 *m_pPhysicalVRAM[4];
static u8 *m_pUncachedVRAM[4];

// Hardware registers are mapped at 0xbc000000 and forwards (physical address 0x1C000000, but we need
// the 0x80000000 kernel flag and 0x40000000 uncached flag for these). Exception vectors are at 0xbfc00000.
// Since we do HLE emulation, we currently don't bother with any of that.
// Some limited documentation here: https://www.psdevwiki.com/psp/Hardware_Registers#Introduction

static MemMapSetupFlags g_setupFlags;


// We don't declare the IO region in here since its handled by other means.
static MemoryView views[] = {
	{&m_pNullPage,            0x00000000, 0x00010000, MV_NULL_PAGE}, // Null page, usually not enabled. Only used for working around some race condition bugs.
	{&m_pPhysicalScratchPad,  0x00010000, SCRATCHPAD_SIZE, 0},
	{&m_pUncachedScratchPad,  0x40010000, SCRATCHPAD_SIZE, MV_MIRROR_PREVIOUS},
	// Kernel-mode code (e.g. flash0:/reboot.bin) sees the scratchpad through these mirrors -
	// same two address bits as RAM below (0x80000000 = kernel, 0x40000000 = uncached,
	// independently combinable), just missing here until this was noticed via a real SIGSEGV
	// writing 0x80010000 (see docs/VSHBootInvestigation.md).
	{&m_pKernelScratchPad,        0x80010000, SCRATCHPAD_SIZE, MV_MIRROR_PREVIOUS | MV_KERNEL},
	{&m_pUncachedKernelScratchPad,0xC0010000, SCRATCHPAD_SIZE, MV_MIRROR_PREVIOUS | MV_KERNEL},
	{&m_pPhysicalVRAM[0],     0x04000000, 0x00200000, 0},
	{&m_pPhysicalVRAM[1],     0x04200000, 0x00200000, MV_MIRROR_PREVIOUS},
	{&m_pPhysicalVRAM[2],     0x04400000, 0x00200000, MV_MIRROR_PREVIOUS},
	{&m_pPhysicalVRAM[3],     0x04600000, 0x00200000, MV_MIRROR_PREVIOUS},
	{&m_pUncachedVRAM[0],     0x44000000, 0x00200000, MV_MIRROR_PREVIOUS},
	{&m_pUncachedVRAM[1],     0x44200000, 0x00200000, MV_MIRROR_PREVIOUS},
	{&m_pUncachedVRAM[2],     0x44400000, 0x00200000, MV_MIRROR_PREVIOUS},
	{&m_pUncachedVRAM[3],     0x44600000, 0x00200000, MV_MIRROR_PREVIOUS},
	{&m_pPhysicalRAM[0],      0x08000000, g_MemorySize, MV_IS_PRIMARY_RAM},	// only from 0x08800000 is it usable (last 24 megs)
	{&m_pUncachedRAM[0],      0x48000000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_PRIMARY_RAM},
	{&m_pKernelRAM[0],        0x88000000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_PRIMARY_RAM | MV_KERNEL},
	{&m_pUncachedKernelRAM[0],0xC8000000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_PRIMARY_RAM | MV_KERNEL},
	// Starts at memory + 31 MB.
	{&m_pPhysicalRAM[1],      0x09F00000, g_MemorySize, MV_IS_EXTRA1_RAM},
	{&m_pUncachedRAM[1],      0x49F00000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_EXTRA1_RAM},
	{&m_pKernelRAM[1],        0x89F00000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_EXTRA1_RAM | MV_KERNEL},
	{&m_pUncachedKernelRAM[1],0xC9F00000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_EXTRA1_RAM | MV_KERNEL},
	// Starts at memory + 31 * 2 MB.
	{&m_pPhysicalRAM[2],      0x0BE00000, g_MemorySize, MV_IS_EXTRA2_RAM},
	{&m_pUncachedRAM[2],      0x4BE00000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_EXTRA2_RAM},
	{&m_pKernelRAM[2],        0x8BE00000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_EXTRA2_RAM | MV_KERNEL},
	{&m_pUncachedKernelRAM[2],0xCBE00000, g_MemorySize, MV_MIRROR_PREVIOUS | MV_IS_EXTRA2_RAM | MV_KERNEL},

	// TODO: There are a few swizzled mirrors of VRAM, not sure about the best way to
	// implement those.
};

extern "C" bool ProtectVideoPages(uint32_t address, uint32_t size, bool protect) {
#if PPSSPP_VIDEO_MEMORY_FAULTS
	address = video_memory_canonical(address);
	const bool vram = address >= 0x04000000 && (uint64_t)address + size <= 0x04200000;
	const bool ram = address >= 0x08000000 && (uint64_t)address + size <= (uint64_t)0x08000000 + g_MemorySize;
	if (!ram && !vram) return false;
	bool found = false, success = true;
	for (const auto &view : views) {
		const bool vramView = (view.virtual_address & 0x3F800000) == 0x04000000;
		if (!(view.flags & (MV_IS_PRIMARY_RAM | MV_IS_EXTRA1_RAM | MV_IS_EXTRA2_RAM)) && !vramView)
			continue;
		if (!*view.out_ptr || !view.size) continue;
		const uint32_t start = video_memory_canonical(view.virtual_address);
		const uint64_t lo = std::max((uint64_t)address, (uint64_t)start);
		const uint64_t hi = std::min((uint64_t)address + size, (uint64_t)start + view.size);
		if (hi <= lo) continue;
#if PPSSPP_PLATFORM(WINDOWS)
		DWORD oldProtection;
		if (!VirtualProtect(*view.out_ptr + (lo - start), hi - lo,
			protect ? PAGE_NOACCESS : PAGE_READWRITE, &oldProtection)) success = false;
#else
		if (mprotect(*view.out_ptr + (lo - start), hi - lo, protect ? PROT_NONE : PROT_READ | PROT_WRITE) != 0)
			success = false;
#endif
		found = true;
	}
	if (protect && !success) ProtectVideoPages(address, size, false);
	return found && success;
#else
	return false;
#endif
}

extern "C" bool VideoGuestAddress(uintptr_t hostAddress, uint32_t *guestAddress) {
	for (const auto &view : views) {
		const bool vramView = (view.virtual_address & 0x3F800000) == 0x04000000;
		if ((!(view.flags & (MV_IS_PRIMARY_RAM | MV_IS_EXTRA1_RAM | MV_IS_EXTRA2_RAM)) && !vramView) || !*view.out_ptr)
			continue;
		const uintptr_t start = (uintptr_t)*view.out_ptr;
		if (hostAddress >= start && hostAddress - start < view.size) {
			*guestAddress = video_memory_canonical(view.virtual_address + (uint32_t)(hostAddress - start));
			return true;
		}
	}
	return false;
}

inline static bool CanIgnoreView(const MemoryView &view) {
#ifdef MASKED_PSP_MEMORY
	// Basically, 32-bit platforms can ignore views that are masked out anyway.
	return (view.flags & MV_MIRROR_PREVIOUS) && (view.virtual_address & ~MEMVIEW32_MASK) != 0;
#else
	return false;
#endif
}

static bool SkipView(MemMapSetupFlags flags, u32 viewFlags) {
#if PPSSPP_PLATFORM(IOS) && PPSSPP_ARCH(64BIT)
	// We use a limited memory map on iOS with masking, we don't need to allocate the kernel space views.
	if (viewFlags & MV_KERNEL) {
		return true;
	}
#endif
	if ((viewFlags & MV_NULL_PAGE) && !(flags & MemMapSetupFlags::AllocNullPage))
		return true;
	return false;
}

static u8 *ViewAddress(const MemoryView &view) {
#ifdef MASKED_PSP_MEMORY
	return g_memBase + (view.virtual_address & MEMVIEW32_MASK);
#else
	return g_memBase + view.virtual_address;
#endif
}

// Calls fn with each view that is mapped, and its offset in the arena. Stops when that returns false.
template <class F>
static bool ForEachView(MemMapSetupFlags flags, F fn) {
	size_t position = 0;
	size_t last_position = 0;
	for (size_t i = 0; i < ARRAY_SIZE(views); i++) {
		MemoryView &view = views[i];
		if (view.size == 0 || SkipView(flags, view.flags))
			continue;
		if (view.flags & MV_MIRROR_PREVIOUS)
			position = last_position;
		if (CanIgnoreView(view)) {
			// This is handled by address masking in 32-bit, no view needs to be created.
			*view.out_ptr = *views[i - 1].out_ptr;
		} else if (!fn(view, position)) {
			return false;
		}
		last_position = position;
		position += mem_arena_round(view.size);
	}
	return true;
}

static void UnmapViews(MemMapSetupFlags flags) {
	ForEachView(flags, [](MemoryView &view, size_t offset) {
		if (*view.out_ptr)
			mem_arena_unmap(offset, view.size, *view.out_ptr);
		return true;
	});
	for (auto &view : views)
		*view.out_ptr = nullptr;
}

// Maps everything, or nothing.
static bool MapViews(MemMapSetupFlags flags) {
	for (auto &view : views)
		*view.out_ptr = nullptr;
	const bool mapped = ForEachView(flags, [](MemoryView &view, size_t offset) {
		u8 *address = ViewAddress(view);
		if (!mem_arena_map(offset, view.size, address))
			return false;
		*view.out_ptr = address;
		return true;
	});
	if (!mapped)
		UnmapViews(flags);
	return mapped;
}

bool MemoryMap_Setup(MemMapSetupFlags flags) {
	g_setupFlags = flags;

	// Figure out how much memory we need to allocate in total.
	size_t total_mem = 0;
	ForEachView(flags, [&](MemoryView &view, size_t offset) {
		total_mem = std::max(total_mem, offset + mem_arena_round(view.size));
		return true;
	});
	if (!mem_arena_open(total_mem)) {
		// It'll already have logged.
		return false;
	}

	g_memBase = mem_arena_base();
	if (g_memBase) {
		if (MapViews(flags))
			return true;
	} else {
#if PPSSPP_ARCH(ARM64) && PPSSPP_PLATFORM(IOS)
		// Try a whole range of possible bases, until we get a valid one.
		for (uintptr_t address = 0x100000000ULL; address < 0x1FFFF0000ULL - 0x80000000ULL; address += 0x800000) {
			g_memBase = (u8 *)address;
			if (MapViews(flags)) {
				INFO_LOG(Log::MemMap, "Found valid memory base at %p", g_memBase);
				return true;
			}
		}
#endif
	}
	ERROR_LOG(Log::MemMap, "MemoryMap_Setup: Failed finding a memory base.");
	mem_arena_close();
	g_memBase = nullptr;
	return false;
}

void MemoryMap_Shutdown() {
	ResetVideoMemory();
	const MemMapSetupFlags flags = g_setupFlags;
	g_setupFlags = MemMapSetupFlags::Default;
	if (!g_memBase)
		return;
	UnmapViews(flags);
	mem_arena_close();
}

// On some 32 bit platforms (like old Android, old iOS, etc.), there are/were restrictions on memory map sizes.
// This particular size I can't find any sources for though.
static const int MAX_MMAP_SIZE = 31 * 1024 * 1024;

// Every size we actually use (32MB, 64MB, and the 76MB remasters) is a whole number of megabytes.
static bool IsPlausibleMemorySize(u32 size) {
	return size != 0 && size <= (u32)MAX_MMAP_SIZE * 3 && (size & 0xFFFFF) == 0;
}

bool Init(MemMapSetupFlags flags) {
	_dbg_assert_msg_(g_MemorySize <= MAX_MMAP_SIZE * 3, "ACK - too much memory for three mmap views.");
	for (size_t i = 0; i < ARRAY_SIZE(views); i++) {
		if (views[i].flags & MV_IS_PRIMARY_RAM)
			views[i].size = std::min((int)g_MemorySize, MAX_MMAP_SIZE);
		if (views[i].flags & MV_IS_EXTRA1_RAM)
			views[i].size = std::min(std::max((int)g_MemorySize - MAX_MMAP_SIZE, 0), MAX_MMAP_SIZE);
		if (views[i].flags & MV_IS_EXTRA2_RAM)
			views[i].size = std::min(std::max((int)g_MemorySize - MAX_MMAP_SIZE * 2, 0), MAX_MMAP_SIZE);
	}

	if (!MemoryMap_Setup(flags)) {
		return false;
	}

	INFO_LOG(Log::MemMap, "Memory system initialized. Base at %p (RAM at @ %p, uncached @ %p)",
		g_memBase, m_pPhysicalRAM, m_pUncachedRAM);

	MemFault_Init();
	return true;
}

// Returns false if the new map couldn't be set up - in which case there is no memory map at all,
// and base is null. Callers must not carry on writing to guest memory.
bool Reinit() {
	MemMapSetupFlags flags = g_setupFlags;
	Shutdown();
	const bool success = Init(flags);
	return success;
}

static void DoMemoryVoid(PointerWrap &p, uint32_t start, uint32_t size) {
	uint8_t *d = GetPointerWriteOrException(start);
	uint8_t *&storage = *p.ptr;

	// We only handle aligned data and sizes.
	if ((size & 0x3F) != 0 || ((uintptr_t)d & 0x3F) != 0)
		return p.DoVoid(d, size);

	if ((p.mode == PointerWrap::MODE_READ || p.mode == PointerWrap::MODE_VERIFY) && !p.CheckRead(size)) {
		return;
	}

	switch (p.mode) {
	case PointerWrap::MODE_READ:
		parallel_memcpy(d, storage, size);
		break;
	case PointerWrap::MODE_WRITE:
		parallel_memcpy(storage, d, size);
		break;
	case PointerWrap::MODE_MEASURE:
		// Nothing to do here.
		break;
	case PointerWrap::MODE_VERIFY:
		break;
	case PointerWrap::MODE_NOOP:
		break;
	}
	storage += size;
}

void DoState(PointerWrap &p) {
	if (p.mode != PointerWrap::MODE_MEASURE && p.mode != PointerWrap::MODE_NOOP && !ResolveAllVideoMemory()) {
		p.SetError(PointerWrap::ERROR_FAILURE);
		return;
	}
	auto s = p.Section("Memory", 1, 3);
	if (!s)
		return;

	if (s < 2) {
		if (!g_RemasterMode)
			g_MemorySize = RAM_NORMAL_SIZE;
		g_PSPModel = PSP_MODEL_FAT;
	} else if (s == 2) {
		// In version 2, we determine memory size based on PSP model.
		u32 oldMemorySize = g_MemorySize;
		Do(p, g_PSPModel);
		p.DoMarker("PSPModel");
		if (!g_RemasterMode) {
			g_MemorySize = g_PSPModel == PSP_MODEL_FAT ? RAM_NORMAL_SIZE : RAM_DOUBLE_SIZE;
			if (oldMemorySize < g_MemorySize && !Reinit()) {
				ERROR_LOG(Log::MemMap, "Failed to reinit memory to %08x bytes", g_MemorySize);
				p.SetError(PointerWrap::ERROR_FAILURE);
				return;
			}
		}
	} else {
		// In version 3, we started just saving the memory size directly.
		// It's no longer based strictly on the PSP model.
		u32 oldMemorySize = g_MemorySize;
		Do(p, g_PSPModel);
		p.DoMarker("PSPModel");
		Do(p, g_MemorySize);
		if (p.mode == PointerWrap::MODE_READ && !IsPlausibleMemorySize(g_MemorySize)) {
			// Straight out of the file, so don't hand it to Init() - a bogus size makes the map
			// fail to allocate, and we'd carry on writing RAM through a null base.
			ERROR_LOG(Log::MemMap, "Savestate specifies an implausible memory size: %08x", g_MemorySize);
			g_MemorySize = oldMemorySize;
			p.SetError(PointerWrap::ERROR_FAILURE);
			return;
		}
		if (oldMemorySize != g_MemorySize && !Reinit()) {
			ERROR_LOG(Log::MemMap, "Failed to reinit memory to %08x bytes, restoring %08x", g_MemorySize, oldMemorySize);
			g_MemorySize = oldMemorySize;
			Reinit();
			p.SetError(PointerWrap::ERROR_FAILURE);
			return;
		}
	}

	DoMemoryVoid(p, PSP_GetKernelMemoryBase(), g_MemorySize);
	p.DoMarker("RAM");

	DoMemoryVoid(p, PSP_GetVidMemBase(), VRAM_SIZE);
	p.DoMarker("VRAM");
	DoArray(p, m_pPhysicalScratchPad, SCRATCHPAD_SIZE);
	p.DoMarker("ScratchPad");
}

void Shutdown() {
	MemoryMap_Shutdown();
	g_memBase = nullptr;
	DEBUG_LOG(Log::MemMap, "Memory system shut down.");
}

bool IsActive() {
	return g_memBase != nullptr;
}

static Opcode Read_Instruction(u32 address, bool resolveReplacements, Opcode inst) {
	if (!MIPS_IS_EMUHACK(inst.encoding)) {
		return inst;
	}

	// No mutex on jit access here, but we assume the caller has locked, if necessary.
	if (MIPS_IS_RUNBLOCK(inst.encoding) && MIPSComp::jit) {
		inst = MIPSComp::jit->GetOriginalOp(inst);
		if (resolveReplacements && MIPS_IS_REPLACEMENT(inst)) {
			u32 op;
			if (replaced_instruction(address, &op)) {
				if (MIPS_IS_EMUHACK(op)) {
					ERROR_LOG(Log::MemMap, "WTF 1");
					return Opcode(op);
				} else {
					return Opcode(op);
				}
			} else {
				ERROR_LOG(Log::MemMap, "Replacement, but no replacement op? %08x", inst.encoding);
			}
		}
		return inst;
	} else if (resolveReplacements && MIPS_IS_REPLACEMENT(inst.encoding)) {
		u32 op;
		if (replaced_instruction(address, &op)) {
			if (MIPS_IS_EMUHACK(op)) {
				ERROR_LOG(Log::MemMap, "WTF 2");
				return Opcode(op);
			} else {
				return Opcode(op);
			}
		} else {
			return inst;
		}
	} else {
		return inst;
	}
}

Opcode Read_Instruction(u32 address, bool resolveReplacements) {
	if (!IsValid4AlignedAddress(address)) {
		// BAD!
		_dbg_assert_(false);
		return Opcode(0);
	}

	Opcode inst = Opcode(ReadUnchecked_U32(address));
	return Read_Instruction(address, resolveReplacements, inst);
}

Opcode ReadUnchecked_Instruction(u32 address, bool resolveReplacements) {
	_dbg_assert_((address & 3) == 0);
	Opcode inst = Opcode(ReadUnchecked_U32(address));
	return Read_Instruction(address, resolveReplacements, inst);
}

// WARNING! Caller checks that address is valid!
Opcode Read_Opcode_JIT(u32 address) {
	_dbg_assert_(Memory::IsValid4AlignedAddress(address));
	Opcode inst = Opcode(ReadUnchecked_U32(address));
	// No mutex around jit access here, but we assume caller has if necessary.
	if (MIPS_IS_RUNBLOCK(inst.encoding) && MIPSComp::jit) {
		return MIPSComp::jit->GetOriginalOp(inst);
	} else {
		return inst;
	}
}

// WARNING! No checks!
void Write_Opcode_JIT(const u32 address, const Opcode& _Value) {
	_dbg_assert_((address & 3) == 0);
	Memory::WriteUnchecked_U32(_Value.encoding, address);
}

} // namespace

u32 mips_instruction_at(u32 address, bool original) {
	return Memory::Read_Instruction(address, original).encoding;
}
