// Copyright (c) 2012- PPSSPP Project.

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

#pragma once

#include "Common/CommonTypes.h"
#include "Common/Data/Convert/SmallDataConvert.h"
#include "Core/MIPS/MIPS.h"

inline int32_t SignExtend8ToS32(MIPSOpcode op) {
	return SignExtend8ToS32(op.encoding);
}

inline uint32_t SignExtend8ToU32(MIPSOpcode op) {
	return SignExtend8ToU32(op.encoding);
}

inline int32_t SignExtend16ToS32(MIPSOpcode op) {
	return SignExtend16ToS32(op.encoding);
}

inline uint32_t SignExtend16ToU32(MIPSOpcode op) {
	return SignExtend16ToU32(op.encoding);
}
