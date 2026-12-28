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

#pragma once

#include <retro_inline.h>

#include "Common/CommonTypes.h"

#ifdef _MSC_VER
#include <intrin.h>
#endif

/* The number of zero bits above the highest one. The value can't be zero. */
static INLINE int clz32_nonzero(u32 value)
{
#ifdef _MSC_VER
	unsigned long index;

	_BitScanReverse(&index, value);
	return 31 - (int)index;
#else
	return __builtin_clz(value);
#endif
}

static INLINE int clz32(u32 value)
{
	return value ? clz32_nonzero(value) : 32;
}
