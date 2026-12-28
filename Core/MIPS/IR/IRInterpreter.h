#pragma once

#include "Common/CommonTypes.h"
#include "Core/Core.h"
#include "Core/MemMapC.h"

struct MIPSState;
struct IRInst;

u32 IRInterpret(MIPSState *ms, const IRInst *inst);

template<int A>
inline bool IsValidNAlignedAddress(const u32 address) {
	if ((address & (0x3E000000 | (A - 1))) == 0x08000000) {
		return true;
	} else if ((address & (0xBF800000 | (A - 1))) == 0x04000000) {
		return true;  // 0xBxx above: Let's disallow kernel-flagged VRAM. We don't have it mapped and I am not sure if it's accessible.
	} else if ((address & (0x3FFFC000 | (A - 1))) == 0x00010000) {
		return true;
	} else if ((address & 0x3FFFFFFF) >= 0x08000000 && (address & 0x3FFFFFFF) < 0x08000000 + g_MemorySize) {
		return (address & (A - 1)) == 0;
	} else {
		return false;
	}
}

template <uint32_t alignment>
u32 RunValidateAddress(u32 pc, u32 addr, u32 isWrite) {
	static_assert(alignment <= 16);
	const auto toss = [&](int t) {
		Core_MemoryException(addr, alignment, pc, t, NULL);
		return CORE_STATE() != CORE_RUNNING_CPU ? 1 : 0;
	};

	if (!IsValidNAlignedAddress<alignment>(addr)) {
		int t = isWrite == 1 ? MEMORY_EXCEPTION_WRITE_WORD : MEMORY_EXCEPTION_READ_WORD;
		if constexpr (alignment > 4)
			t = isWrite ? MEMORY_EXCEPTION_WRITE_BLOCK : MEMORY_EXCEPTION_READ_BLOCK;
		return toss(t);
	}

	if constexpr (alignment > 1)
		if ((addr & (alignment - 1)) != 0)
			return toss(MEMORY_EXCEPTION_ALIGNMENT);
	return 0;
}
