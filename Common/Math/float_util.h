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

#include <math.h>

#include <boolean.h>
#include <retro_inline.h>

#include "Common/CommonTypes.h"

typedef union
{
	u32 u;
	float f;
} float_bits_t;

static INLINE u32 float_to_bits(float f)
{
	float_bits_t bits;

	bits.f = f;
	return bits.u;
}

static INLINE float float_from_bits(u32 u)
{
	float_bits_t bits;

	bits.u = u;
	return bits.f;
}

/* By the bits, for what a compiler may assume of floats */
static INLINE bool my_isinf(float f)
{
	return (float_to_bits(f) & 0x7FFFFFFF) == 0x7F800000;
}

static INLINE bool my_isnan(float f)
{
	return (float_to_bits(f) & 0x7FFFFFFF) > 0x7F800000;
}

static INLINE bool my_isnanorinf(float f)
{
	return (float_to_bits(f) & 0x7F800000) == 0x7F800000;
}

/* Float to int the way the PSP's FPU does it: at or past the int32 range the result is the nearest
 * limit, and a NaN gives INT_MAX whatever its sign (cpu/fpu/roundmode). The plain cast is undefined
 * there, and x86 makes it INT_MIN. Takes a value that's already been rounded. */
static INLINE s32 SaturatedFloatToInt(double d)
{
	if (d >= 2147483648.0)
		return 0x7FFFFFFF;
	if (d <= -2147483648.0)
		return (s32)0x80000000;
	if (d != d)
		return 0x7FFFFFFF;
	return (s32)d;
}

/* Rounds *.5 to closest even number */
static INLINE double round_ieee_754(double d)
{
	float i = (float)floor(d);

	d -= i;
	if (d < 0.5f)
		return i;
	if (d > 0.5f)
		return i + 1.0f;
	/* It is even. */
	if (floor(i * 0.5) * 2.0 == i)
		return i;
	return i + 1.0f;
}
