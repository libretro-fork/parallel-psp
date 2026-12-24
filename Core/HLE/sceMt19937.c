/* Copyright (c) 2012- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceMt19937.h"
#include "Common/Data/Random/MersenneTwister.h"

static u32 sceMt19937Init(u32 mt19937Addr, u32 seed)
{
	if (!IsValidAddress(mt19937Addr))
		return hleLogError(LOG_HLE, -1);
	mt_init((MersenneTwister *)GetPointerWriteUnchecked(mt19937Addr), seed);
	return hleLogInfo(LOG_HLE, 0);
}

static u32 sceMt19937UInt(u32 mt19937Addr)
{
	if (!IsValidAddress(mt19937Addr))
		return hleLogError(LOG_HLE, -1);
	return hleLogVerbose(LOG_HLE, mt_next((MersenneTwister *)GetPointerWriteUnchecked(mt19937Addr)));
}

HLE_WRAP2(HLE_RET, sceMt19937Init, N, N)
HLE_WRAP1(HLE_RET, sceMt19937UInt, N)

static const HLEFunction sceMt19937[] = {
	{0xECF5D379, &Wrap_sceMt19937Init, "sceMt19937Init", 'x', "xx"},
	{0xF40C98E6, &Wrap_sceMt19937UInt, "sceMt19937UInt", 'x', "x"},
};

void Register_sceMt19937(void)
{
	RegisterHLEModule("sceMt19937", ARRAY_SIZE(sceMt19937), sceMt19937);
}
