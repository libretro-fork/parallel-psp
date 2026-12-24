// Copyright (C) 2003 Dolphin Project / 2012 PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.	See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official SVN repository and contact information can be found at
// http://code.google.com/p/dolphin-emu/

#pragma once

#include <cstring>

#include "Common/CommonTypes.h"
#include "Common/StringUtils.h"
#include "Core/MemMap.h"
#include "Core/MIPS/MIPS.h"

// To avoid pulling in the entire HLE.h.

namespace Memory
{

// These log and do nothing where the guest's range isn't valid.
inline void Memcpy(const u32 to_address, const void *from_data, const u32 len) {
	MemcpyToGuest(to_address, from_data, len);
}

inline void Memcpy(void *to_data, const u32 from_address, const u32 len) {
	MemcpyFromGuest(to_data, from_address, len);
}

inline void Memcpy(const u32 to_address, const u32 from_address, const u32 len) {
	u8 *to = GetPointerWriteRangeOrException(to_address, len);
	const u8 *from = to ? GetPointerRangeOrException(from_address, len) : nullptr;
	if (from)
		memcpy(to, from, len);
}

void Memset(const u32 _Address, const u8 _Data, const u32 _iLength);

}
