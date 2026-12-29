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

#pragma once

/* The GE's own arithmetic, as measured on a PSP (gpu/probe experiments; see unittest/TestGEMath.cpp).
 * float24s are floats with the low 8 mantissa bits clear. */

#include <limits.h>
#include <math.h>
#include <string.h>
#include <boolean.h>
#include <retro_miscellaneous.h>

#include "Common/CommonTypes.h"
#include "Common/Math/simd.h"

#ifdef __cplusplus
extern "C" {
#endif

static INLINE float TruncateToFloat24(float f)
{
	u32 bits;

	memcpy(&bits, &f, sizeof(bits));
	bits &= 0xFFFFFF00;
	memcpy(&f, &bits, sizeof(f));
	return f;
}

/* A product of two float24s has up to 32 significant bits: form it in a double, and truncate it
 * there, since rounding it to a float first could round up across the truncation. */
static INLINE float ProductToFloat24(double d)
{
	u64 bits;

	memcpy(&bits, &d, sizeof(bits));
	if (((bits >> 52) & 0x7FF) != 0x7FF)
		bits &= ~((1ULL << (52 - 15)) - 1);
	memcpy(&d, &bits, sizeof(d));
	return (float)d;
}

/* ldexpf((float)q, k) for 0 <= q < 2^24: the exponent field moved by k while the result stays
 * normal, which is exactly what ldexpf gives. Only the denormal and overflow ends take the libm
 * call, which costs as much as the rest of a reciprocal. */
static INLINE float GEScaleInt(s32 q, int k)
{
	float f = (float)q;
	u32 bits;
	int exp;

	memcpy(&bits, &f, sizeof(bits));
	exp = (int)((bits >> 23) & 0xFF) + k;
	if (q <= 0 || exp < 1 || exp > 254)
		return ldexpf(f, k);
	bits = (bits & ~(0xFFu << 23)) | ((u32)exp << 23);
	memcpy(&f, &bits, sizeof(f));
	return f;
}

/* The GE's reciprocal and reciprocal square root (TransformUnit, depth, UVs, lighting). */
float GERecip(float w);
float GERsqrt(float d);

/* How the GE adds two float24s, such as a product and a matrix translation or the viewport center:
 * the adder has no guard bits, so the smaller term is truncated to the precision of the larger one.
 * Clearing the low 8 + (exponent difference) bits of each does that, and the float sum is then exact. */
static INLINE float GEAdd(float a, float b)
{
	u32 ba, bb;
	int ea, eb, emax, na, nb;

	memcpy(&ba, &a, sizeof(ba));
	memcpy(&bb, &b, sizeof(bb));
	ea = (ba >> 23) & 0xFF;
	eb = (bb >> 23) & 0xFF;
	if (ea == 0 || eb == 0)
	{
		/* Zero (or denormal, which the GE treats as zero) leaves the other term alone. */
		return ea == 0 ? (eb == 0 ? 0.0f : TruncateToFloat24(b)) : TruncateToFloat24(a);
	}
	emax = MAX(ea, eb);
	na = 8 + emax - ea;
	nb = 8 + emax - eb;
	ba = na >= 24 ? (ba & 0x80000000) : (ba & ~((1U << na) - 1));
	bb = nb >= 24 ? (bb & 0x80000000) : (bb & ~((1U << nb) - 1));
	memcpy(&a, &ba, sizeof(a));
	memcpy(&b, &bb, sizeof(b));
	return a + b;
}

/* Truncating conversions as x86 does them, wherever this runs: NaN and anything out of range give the
 * most negative value. A plain cast of those is undefined, and ARM saturates instead. */
static INLINE s32 GEToInt32(float f)
{
	return f >= -2147483648.0f && f < 2147483648.0f ? (s32)f : (-0x7FFFFFFF - 1);
}
static INLINE s64 GEToInt64(double d)
{
	return d >= -9223372036854775808.0 && d < 9223372036854775808.0 ? (s64)d : (-9223372036854775807LL - 1);
}

/* Two's complement arithmetic that wraps on overflow, as the hardware's does, instead of being undefined. */
static INLINE s64 GEWrapAdd(s64 a, s64 b)
{
	return (s64)((u64)a + (u64)b);
}
static INLINE s64 GEWrapSub(s64 a, s64 b)
{
	return (s64)((u64)a - (u64)b);
}
static INLINE s64 GEWrapMul(s64 a, s64 b)
{
	return (s64)((u64)a * (u64)b);
}

/* One term of a matrix row as the GE keeps it: the exact product, truncated at a fixed bit weight,
 * 2^-15 below the inputs' exponents combined. A significand product of 2 or more keeps a 17th bit. */
typedef struct GERowTerm
{
	s32 mantissa; /* The term is mantissa * 2^lsbExp. */
	int lsbExp;
} GERowTerm;

/* Zero and denormals (which the GE treats as zero) give a zero term. */
static INLINE GERowTerm GEProduct(float a, float b)
{
	GERowTerm term;
	u32 ba, bb;
	int ea, eb;

	memcpy(&ba, &a, sizeof(ba));
	memcpy(&bb, &b, sizeof(bb));
	ea = (ba >> 23) & 0xFF;
	eb = (bb >> 23) & 0xFF;
	if (ea == 0 || eb == 0)
	{
		term.mantissa = 0;
		term.lsbExp = INT_MIN;
		return term;
	}
	/* The 24-bit significands make a 48-bit product with 46 fraction bits, of which we keep 15. */
	term.mantissa = (s32)(((u64)((ba & 0x007FFFFF) | 0x00800000) * ((bb & 0x007FFFFF) | 0x00800000)) >> 31);
	if ((ba ^ bb) & 0x80000000)
		term.mantissa = -term.mantissa;
	term.lsbExp = (ea - 127) + (eb - 127) - 15;
	return term;
}

/* The GE sums a matrix row in one go, with no order: every term is truncated to the bit weight of the
 * term with the largest one, then they're added exactly, and the result becomes a float24. */
static INLINE float GERowSum(const GERowTerm *terms, int count)
{
	int lsbExp = INT_MIN;
	int i;
	s32 sum;

	for (i = 0; i < count; ++i)
		lsbExp = MAX(lsbExp, terms[i].lsbExp);
	sum = 0;
	for (i = 0; i < count; ++i)
	{
		const s32 m = terms[i].mantissa;
		int shift;

		/* A zero term's exponent is INT_MIN. */
		if (m == 0)
			continue;
		shift = lsbExp - terms[i].lsbExp;
		if (shift < 32)
			sum += m < 0 ? -(-m >> shift) : (m >> shift);
	}
	if (sum == 0)
		return 0.0f;
	return TruncateToFloat24(ldexpf((float)sum, lsbExp));
}

float GEAddFloat24(float a, float b);
/* Three components each */
float GEDot(const float *a, const float *b);
float GENormalize(float *v);

/* The reciprocal triangle setup uses for its planes: q ~ 2^(e + 16) / absDet, e = floor(log2(absDet)). */
s64 GESetupRecip(u64 absDet, int *e);

/* The float-bits log2 the mip level selection uses, in 1/16 (a signed 1.27.4 value): the exponent and
 * the top 4 mantissa bits, a piecewise linear log2 floored to 1/16 (gpu/probe exp58-60). */
static INLINE int GELog16(float delta)
{
	u32 bits;

	memcpy(&bits, &delta, sizeof(bits));
	return (int)((bits >> 19) & 0x0FFF) - 127 * 16;
}

/* 15 significant bits, truncated: what a UV plane keeps of a lone value (gpu/probe exp83). */
static INLINE float GETruncateTexCoord(float f)
{
	u32 bits;

	memcpy(&bits, &f, 4);
	bits &= 0xFFFFFE00;
	memcpy(&f, &bits, 4);
	return f;
}

/* u = s * R(q) keeps 24 significant bits, truncated: a float32 product without rounding, not a float24
 * (gpu/probe exp82: 23 or 24 bits match, 22 and 25 don't). */
static INLINE float GEUVProduct(double d)
{
	u64 bits;

	memcpy(&bits, &d, sizeof(bits));
	if (((bits >> 52) & 0x7FF) != 0x7FF)
		bits &= ~((1ULL << (52 - 23)) - 1);
	memcpy(&d, &bits, sizeof(d));
	return (float)d;
}

/* The lighting pow (gpu/probe exp98, exp102): Mitchell's approximation on the float's bits, with the
 * product exact and truncated toward zero to units of 16 in the bits. e <= 0 gives 1, and a non-positive v is returned as is. */
float GELightPow(float v, float e);

/* How the GE scales light by a factor (gpu/probe exp61-63): the light and material colors make an
 * 8-bit product x = ((2l + 1) * (2m + 1)) >> 10, and each factor (N.L or the specular power, then the
 * attenuation and spot) becomes an 8-bit s = floor(256 * f), 0 for a negative f, that is expanded like a color:
 * ((2x + 1) * (2s + 1)) >> 10. A factor of 1 (s = 256) leaves x as it is. */
static INLINE v4s GELightColorProduct(v4s lightFactor, v4s materialFactor)
{
	return v4s_shr(v4s_mul16(lightFactor, materialFactor), 10);
}

static INLINE v4s GELightColorScale(v4s x, float f)
{
	const int s = (int)(256.0f * f);
	const int factor = s < 0 ? 0 : s > 256 ? 256
										   : s;

	return v4s_shr(v4s_mul16(v4s_add(v4s_shl(x, 1), v4s_splat(1)), v4s_splat(2 * factor + 1)), 10);
}

/* The alpha of pixel (px, py) of an antialiased line between two points in screen subpixels (gpu/probe
 * exp112, 1735 of 1744 pixels). Antialiased lines light the same pixels as plain ones, and this replaces the
 * vertex alpha: 128 - |v|, v the floor of 16 times the pixel center's offset from the line along the minor
 * axis in subpixels, with the line's minor position from the triangle setup's reciprocal of its length. */
int GELineCoverageAlpha(s64 x0, s64 y0, s64 x1, s64 y1, int px, int py);

/* The exponent of the GE's lighting pow (specular and spot): the top 4 bits of the mantissa, truncated, and
 * saturated below 512, so 512 and up, infinity and NaN all act as 496 (gpu/probe exp221-223). */
static INLINE float PSPLightExponent(float e)
{
	u32 bits;

	if (e != e)
	{
		u32 sign;

		memcpy(&sign, &e, sizeof(sign));
		return (sign >> 31) ? 0.0f : 496.0f;
	}
	if (e >= 512.0f)
		return 496.0f;
	memcpy(&bits, &e, sizeof(bits));
	bits &= 0xFFF80000;
	memcpy(&e, &bits, sizeof(bits));
	return e;
}

/* The GE converts the fog factor to 8 bits per vertex, min(floor(256 * f), 255), and interpolates that
 * linearly in screen space. NaN and inf go by sign, like other values (measured with gpu/probe). */
static INLINE int GEFogFactor(float f)
{
	u32 bits;
	u32 exp, mantissa;

	memcpy(&bits, &f, sizeof(bits));
	exp = bits >> 23;
	if ((bits & 0x80000000) != 0 || exp <= 126 - 8)
		return 0;
	if (exp > 126)
		return 255;
	mantissa = (bits & 0x007FFFFF) | 0x00800000;
	return mantissa >> (16 + 126 - exp);
}

/* Neither infinite nor NaN */
static INLINE bool GEIsFinite(float f)
{
	u32 bits;

	memcpy(&bits, &f, sizeof(bits));
	return (bits & 0x7F800000) != 0x7F800000;
}

static INLINE bool GEIsNegative(float f)
{
	u32 bits;

	memcpy(&bits, &f, sizeof(bits));
	return bits >> 31;
}

#ifdef __cplusplus
}
#endif
