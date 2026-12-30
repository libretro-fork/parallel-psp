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

#include <retro_posix_source.h>

#include <string.h>

#include <retro_inline.h>

#include "Core/MemMapC.h"
#include "Common/Math/SIMDHeaders.h"
#include "GPU/GPUState.h"
#include "GPU/Common/TextureDecoder.h"

const u8 textureBitsPerPixel[16] = {
	16, /* GE_TFMT_5650, */
	16, /* GE_TFMT_5551, */
	16, /* GE_TFMT_4444, */
	32, /* GE_TFMT_8888, */
	4, /* GE_TFMT_CLUT4, */
	8, /* GE_TFMT_CLUT8, */
	16, /* GE_TFMT_CLUT16, */
	32, /* GE_TFMT_CLUT32, */
	4, /* GE_TFMT_DXT1, */
	8, /* GE_TFMT_DXT3, */
	8, /* GE_TFMT_DXT5, */
	0, /* INVALID, */
	0, /* INVALID, */
	0, /* INVALID, */
	0, /* INVALID, */
	0, /* INVALID, */
};

#ifdef _M_SSE

u32 StableQuickTexHash(const void *checkp, u32 size)
{
	u32 check = 0;

	if (((intptr_t)checkp & 0xf) == 0 && (size & 0x3f) == 0)
	{
		__m128i cursor = _mm_set1_epi32(0);
		__m128i cursor2 = _mm_set_epi32(0x00010083, 0x43094d9b, (int)0xb6514b73U, (int)0x9bd9c00bU);
		__m128i update = _mm_set1_epi16(0x2455U);
		const __m128i *p = (const __m128i *)checkp;
		u32 i;

		for (i = 0; i < size / 16; i += 4)
		{
			__m128i chunk = _mm_mullo_epi16(_mm_load_si128(&p[i]), cursor2);

			cursor = _mm_add_epi16(cursor, chunk);
			cursor = _mm_xor_si128(cursor, _mm_load_si128(&p[i + 1]));
			cursor = _mm_add_epi32(cursor, _mm_load_si128(&p[i + 2]));
			chunk = _mm_mullo_epi16(_mm_load_si128(&p[i + 3]), cursor2);
			cursor = _mm_xor_si128(cursor, chunk);
			cursor2 = _mm_add_epi16(cursor2, update);
		}
		cursor = _mm_add_epi32(cursor, cursor2);
		/* Add the four parts into the low i32. */
		cursor = _mm_add_epi32(cursor, _mm_srli_si128(cursor, 8));
		cursor = _mm_add_epi32(cursor, _mm_srli_si128(cursor, 4));
		check = _mm_cvtsi128_si32(cursor);
	}
	else
	{
		const u32 *p = (const u32 *)checkp;
		u32 i;

		for (i = 0; i < size / 8; ++i)
		{
			check += *p++;
			check ^= *p++;
		}
	}

	return check;
}

#else

static const u16 QuickTexHashInitial[8] = { 0xc00bU, 0x9bd9U, 0x4b73U, 0xb651U, 0x4d9bU, 0x4309U, 0x0083U, 0x0001U };

#if PPSSPP_ARCH(ARM_NEON)

u32 StableQuickTexHash(const void *checkp, u32 size)
{
	u32 check = 0;

	if (((intptr_t)checkp & 0xf) == 0 && (size & 0x3f) == 0)
	{
#if PPSSPP_PLATFORM(IOS) || PPSSPP_ARCH(ARM64) || defined(_MSC_VER) || !PPSSPP_ARCH(ARMV7)
		uint32x4_t cursor = vdupq_n_u32(0);
		uint16x8_t cursor2 = vld1q_u16(QuickTexHashInitial);
		uint16x8_t update = vdupq_n_u16(0x2455U);

		const u32 *p = (const u32 *)checkp;
		const u32 *pend = p + size / 4;
		uint32x2_t mixed;

		while (p < pend)
		{
			cursor = vreinterpretq_u32_u16(vmlaq_u16(vreinterpretq_u16_u32(cursor), vreinterpretq_u16_u32(vld1q_u32(&p[4 * 0])), cursor2));
			cursor = veorq_u32(cursor, vld1q_u32(&p[4 * 1]));
			cursor = vaddq_u32(cursor, vld1q_u32(&p[4 * 2]));
			cursor = veorq_u32(cursor, vreinterpretq_u32_u16(vmulq_u16(vreinterpretq_u16_u32(vld1q_u32(&p[4 * 3])), cursor2)));
			cursor2 = vaddq_u16(cursor2, update);

			p += 4 * 4;
		}

		cursor = vaddq_u32(cursor, vreinterpretq_u32_u16(cursor2));
		mixed = vadd_u32(vget_high_u32(cursor), vget_low_u32(cursor));
		check = vget_lane_u32(mixed, 0) + vget_lane_u32(mixed, 1);
#else
		/* TODO: Why does this crash on iOS, but only certain devices?
		 * It's faster than the above, but I guess it sucks to be using an iPhone.
		 * As of 2020 clang, it's still faster by ~1.4%. */

		/* d0/d1 (q0) - cursor
		 * d2/d3 (q1) - cursor2
		 * d4/d5 (q2) - update
		 * d16-d23 (q8-q11) - memory transfer */
		__asm__ volatile(
			/* Initialize cursor. */
			"vmov.i32 q0, #0\n"

			/* Initialize cursor2. */
			"movw r0, 0xc00b\n"
			"movt r0, 0x9bd9\n"
			"movw r1, 0x4b73\n"
			"movt r1, 0xb651\n"
			"vmov d2, r0, r1\n"
			"movw r0, 0x4d9b\n"
			"movt r0, 0x4309\n"
			"movw r1, 0x0083\n"
			"movt r1, 0x0001\n"
			"vmov d3, r0, r1\n"

			/* Initialize update. */
			"movw r0, 0x2455\n"
			"vdup.i16 q2, r0\n"

			/* This is where we end. */
			"add r0, %1, %2\n"

			/* Okay, do the memory hashing. */
			"QuickTexHashNEON_next:\n"
			"pld [%2, #0xc0]\n"
			"vldmia %2!, {d16-d23}\n"
			"vmla.i16 q0, q1, q8\n"
			"vmul.i16 q11, q11, q1\n"
			"veor.i32 q0, q0, q9\n"
			"cmp %2, r0\n"
			"vadd.i32 q0, q0, q10\n"
			"vadd.i16 q1, q1, q2\n"
			"veor.i32 q0, q0, q11\n"
			"blo QuickTexHashNEON_next\n"

			/* Now let's get the result. */
			"vadd.i32 q0, q0, q1\n"
			"vadd.i32 d0, d0, d1\n"
			"vmov r0, r1, d0\n"
			"add %0, r0, r1\n"

			: "=r"(check)
			: "r"(size), "r"(checkp)
			: "r0", "r1", "d0", "d1", "d2", "d3", "d4", "d5", "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "cc");
#endif
	}
	else
	{
		const u32 size_u32 = size / 4;
		const u32 *p = (const u32 *)checkp;
		u32 i;

		for (i = 0; i < size_u32; i += 4)
		{
			check += p[i + 0];
			check ^= p[i + 1];
			check += p[i + 2];
			check ^= p[i + 3];
		}
	}

	return check;
}

#elif PPSSPP_ARCH(LOONGARCH64_LSX)

u32 StableQuickTexHash(const void *checkp, u32 size)
{
	u32 check = 0;

	if (((intptr_t)checkp & 0xf) == 0 && (size & 0x3f) == 0)
	{
		__m128i cursor = __lsx_vrepli_d(0);
		__m128i cursor2 = __lsx_vld(QuickTexHashInitial, 0);
		__m128i update = __lsx_vreplgr2vr_h(0x2455U);
		const __m128i *p = (const __m128i *)checkp;
		u32 i;

		for (i = 0; i < size / 16; i += 4)
		{
			__m128i chunk = __lsx_vmul_h(__lsx_vld(&p[i], 0), cursor2);

			cursor = __lsx_vadd_h(cursor, chunk);
			cursor = __lsx_vxor_v(cursor, __lsx_vld(&p[i + 1], 0));
			cursor = __lsx_vadd_w(cursor, __lsx_vld(&p[i + 2], 0));
			chunk = __lsx_vmul_h(__lsx_vld(&p[i + 3], 0), cursor2);
			cursor = __lsx_vxor_v(cursor, chunk);
			cursor2 = __lsx_vadd_h(cursor2, update);
		}
		cursor = __lsx_vadd_w(cursor, cursor2);
		/* Add the four parts into the low i32. */
		cursor = __lsx_vadd_w(cursor, __lsx_vbsrl_v(cursor, 8));
		cursor = __lsx_vadd_w(cursor, __lsx_vbsrl_v(cursor, 4));
		check = __lsx_vpickve2gr_w(cursor, 0);
	}
	else
	{
		const u32 *p = (const u32 *)checkp;
		u32 i;

		for (i = 0; i < size / 8; ++i)
		{
			check += *p++;
			check ^= *p++;
		}
	}

	return check;
}

#else

typedef union u32x4_u16x8
{
#if defined(__GNUC__)
	u32 x32 __attribute__((vector_size(16)));
	u16 x16 __attribute__((vector_size(16)));
#else
	u32 x32[4];
	u16 x16[8];
#endif
} u32x4_u16x8;

/* The same as those with SIMD, see #7029. */
u32 StableQuickTexHash(const void *checkp, u32 size)
{
	u32 check = 0;

	if (((intptr_t)checkp & 0xf) == 0 && (size & 0x3f) == 0)
	{

		u32x4_u16x8 cursor;
		u32x4_u16x8 cursor2;
		u32 j;
		const u32x4_u16x8 *p;
		u32 i;

		memset(&cursor, 0, sizeof(cursor));
		for (j = 0; j < 8; ++j)
			cursor2.x16[j] = QuickTexHashInitial[j];

		p = (const u32x4_u16x8 *)checkp;
		for (i = 0; i < size / 16; i += 4)
		{
			for (j = 0; j < 8; ++j)
			{
				const u16 temp = p[i + 0].x16[j] * cursor2.x16[j];

				cursor.x16[j] += temp;
			}
			for (j = 0; j < 4; ++j)
			{
				cursor.x32[j] ^= p[i + 1].x32[j];
				cursor.x32[j] += p[i + 2].x32[j];
			}
			for (j = 0; j < 8; ++j)
			{
				const u16 temp = p[i + 3].x16[j] * cursor2.x16[j];

				cursor.x16[j] ^= temp;
			}
			for (j = 0; j < 8; ++j)
				cursor2.x16[j] += 0x2455U;
		}

		for (j = 0; j < 4; ++j)
			cursor.x32[j] += cursor2.x32[j];
		check = cursor.x32[0] + cursor.x32[1] + cursor.x32[2] + cursor.x32[3];
	}
	else
	{
		const u32 *p = (const u32 *)checkp;
		u32 i;

		for (i = 0; i < size / 8; ++i)
		{
			check += *p++;
			check ^= *p++;
		}
	}

	return check;
}

#endif

#endif

/* Masks to downalign bufw to 16 bytes, and wrap at 2048. */
static const u32 textureAlignMask16[16] = {
	0x7FF & ~(((8 * 16) / 16) - 1), /* GE_TFMT_5650, */
	0x7FF & ~(((8 * 16) / 16) - 1), /* GE_TFMT_5551, */
	0x7FF & ~(((8 * 16) / 16) - 1), /* GE_TFMT_4444, */
	0x7FF & ~(((8 * 16) / 32) - 1), /* GE_TFMT_8888, */
	0x7FF & ~(((8 * 16) / 4) - 1), /* GE_TFMT_CLUT4, */
	0x7FF & ~(((8 * 16) / 8) - 1), /* GE_TFMT_CLUT8, */
	0x7FF & ~(((8 * 16) / 16) - 1), /* GE_TFMT_CLUT16, */
	0x7FF & ~(((8 * 16) / 32) - 1), /* GE_TFMT_CLUT32, */
	0x7FF, /* GE_TFMT_DXT1, */
	0x7FF, /* GE_TFMT_DXT3, */
	0x7FF, /* GE_TFMT_DXT5, */
	0, /* INVALID, */
	0, /* INVALID, */
	0, /* INVALID, */
	0, /* INVALID, */
	0, /* INVALID, */
};

u32 GetTextureBufw(int level, u32 texaddr, GETextureFormat format)
{
	u32 bufw;
	/* This is a hack to allow for us to draw the huge PPGe texture, which is always in kernel ram.
	 * Without this, the bufwidth gets masked away improperly. */
	if (IsPPGEAtlasFakeAddress(texaddr, NULL))
		return gstate.texbufwidth[level] & 0x1FFF;

	bufw = gstate.texbufwidth[level] & textureAlignMask16[format];
	if (bufw == 0 && format <= GE_TFMT_DXT5)
	{
		/* If it's less than 16 bytes, use 16 bytes. */
		bufw = (8 * 16) / textureBitsPerPixel[format];
	}
	return bufw;
}

void DoUnswizzleTex16(const u8 *texptr, u32 *ydestp, int bxc, int byc, u32 pitch)
{
	/* ydestp is in 32-bits, so this is convenient. */
	const u32 pitchBy32 = pitch >> 2;

#ifdef _M_SSE
	/* This check is pretty much a given, right? */
	if (((uintptr_t)ydestp & 0xF) == 0 && (pitch & 0xF) == 0)
	{
		const __m128i *src = (const __m128i *)texptr;
		/* The pitch parameter is in bytes, so shift down for 128-bit.
		 * Note: it's always aligned to 16 bytes, so this is safe. */
		const u32 pitchBy128 = pitch >> 4;
		int by;

		for (by = 0; by < byc; by++)
		{
			__m128i *xdest = (__m128i *)ydestp;
			int bx;

			for (bx = 0; bx < bxc; bx++)
			{
				__m128i *dest = xdest;
				int n;

				for (n = 0; n < 2; n++)
				{
					/* Textures are always 16-byte aligned so this is fine. */
					__m128i temp1 = _mm_load_si128(src);
					__m128i temp2 = _mm_load_si128(src + 1);
					__m128i temp3 = _mm_load_si128(src + 2);
					__m128i temp4 = _mm_load_si128(src + 3);

					_mm_store_si128(dest, temp1);
					dest += pitchBy128;
					_mm_store_si128(dest, temp2);
					dest += pitchBy128;
					_mm_store_si128(dest, temp3);
					dest += pitchBy128;
					_mm_store_si128(dest, temp4);
					dest += pitchBy128;
					src += 4;
				}
				xdest++;
			}
			ydestp += pitchBy32 * 8;
		}
	}
	else
#elif PPSSPP_ARCH(ARM_NEON)
	if (((uintptr_t)ydestp & 0xF) == 0 && (pitch & 0xF) == 0)
	{
		const u32 *src = (const u32 *)texptr;
		int by;

		for (by = 0; by < byc; by++)
		{
			u32 *xdest = ydestp;
			int bx;

			for (bx = 0; bx < bxc; bx++)
			{
				u32 *dest = xdest;
				int n;

				for (n = 0; n < 2; n++)
				{
					/* Textures are always 16-byte aligned so this is fine. */
					uint32x4_t temp1 = vld1q_u32(src);
					uint32x4_t temp2 = vld1q_u32(src + 4);
					uint32x4_t temp3 = vld1q_u32(src + 8);
					uint32x4_t temp4 = vld1q_u32(src + 12);

					vst1q_u32(dest, temp1);
					dest += pitchBy32;
					vst1q_u32(dest, temp2);
					dest += pitchBy32;
					vst1q_u32(dest, temp3);
					dest += pitchBy32;
					vst1q_u32(dest, temp4);
					dest += pitchBy32;
					src += 16;
				}
				xdest += 4;
			}
			ydestp += pitchBy32 * 8;
		}
	}
	else
#endif
	{
		const u32 *src = (const u32 *)texptr;
		int by;

		for (by = 0; by < byc; by++)
		{
			u32 *xdest = ydestp;
			int bx;

			for (bx = 0; bx < bxc; bx++)
			{
				u32 *dest = xdest;
				int n;

				for (n = 0; n < 8; n++)
				{
					memcpy(dest, src, 16);
					dest += pitchBy32;
					src += 4;
				}
				xdest += 4;
			}
			ydestp += pitchBy32 * 8;
		}
	}
}

/* The colors of a block, and which alpha it has */
typedef struct
{
	u32 colors[4];
	bool alpha_mode; /* color 3 is clear */
} dxt_colors_t;

static INLINE u32 makecol(int r, int g, int b, u32 a)
{
	return (a << 24) | (b << 16) | (g << 8) | r;
}

#define MIX_2_3(c1, c2) (((c1) * 2 + (c2)) / 3)

/* alpha is 255 for DXT1, and 0 for the others so that theirs can be put in. */
static INLINE void decode_colors(dxt_colors_t *dxt, const DXT1Block *src, u32 alpha)
{
	const u16 c1 = src->color1;
	const u16 c2 = src->color2;
	const int blue1 = (c1 << 3) & 0xF8;
	const int blue2 = (c2 << 3) & 0xF8;
	const int green1 = (c1 >> 3) & 0xFC;
	const int green2 = (c2 >> 3) & 0xFC;
	const int red1 = (c1 >> 8) & 0xF8;
	const int red2 = (c2 >> 8) & 0xF8;

	dxt->alpha_mode = c1 <= c2;
	dxt->colors[0] = makecol(red1, green1, blue1, alpha);
	dxt->colors[1] = makecol(red2, green2, blue2, alpha);
	if (c1 > c2)
	{
		dxt->colors[2] = makecol(MIX_2_3(red1, red2), MIX_2_3(green1, green2), MIX_2_3(blue1, blue2), alpha);
		dxt->colors[3] = makecol(MIX_2_3(red2, red1), MIX_2_3(green2, green1), MIX_2_3(blue2, blue1), alpha);
	}
	else
	{
		/* These are always left shifted, so no need to worry about ties. */
		dxt->colors[2] = makecol((red1 + red2) / 2, (green1 + green2) / 2, (blue1 + blue2) / 2, alpha);
		dxt->colors[3] = 0;
	}
}

/* Of the steps parts there are between the two. The weights make it fixed 8.8 point. */
static INLINE u8 lerp_alpha(const DXT5Block *src, int n, int steps)
{
	const int alpha1 = (src->alpha1 * ((steps - n) << 8)) / steps;
	const int alpha2 = (src->alpha2 * (n << 8)) / steps;

	return (u8)((alpha1 + alpha2 + 31) >> 8);
}

static INLINE u8 dxt5_alpha(const DXT5Block *src, int index)
{
	if (index == 0)
		return src->alpha1;
	if (index == 1)
		return src->alpha2;
	if (src->alpha1 > src->alpha2)
		return lerp_alpha(src, index - 1, 7);
	if (index >= 6)
		return index == 6 ? 0 : 255;
	return lerp_alpha(src, index - 1, 5);
}

/* 48 bits, 3 bit index per pixel, 12 bits per line */
static INLINE u64 dxt5_alpha_bits(const DXT5Block *src)
{
	return ((u64)src->alphadata1 << 32) | src->alphadata2;
}

u32 GetDXT1Texel(const void *block, int x, int y)
{
	const DXT1Block *src = (const DXT1Block *)block;
	dxt_colors_t dxt;

	decode_colors(&dxt, src, 255);
	return dxt.colors[(src->lines[y] >> (x * 2)) & 3];
}

u32 GetDXT3Texel(const void *block, int x, int y)
{
	const DXT3Block *src = (const DXT3Block *)block;
	const u32 alpha = (src->alphaLines[y] >> (x * 4)) & 0xF;
	dxt_colors_t dxt;

	decode_colors(&dxt, &src->color, 0);
	return dxt.colors[(src->color.lines[y] >> (x * 2)) & 3] | (alpha << 28);
}

u32 GetDXT5Texel(const void *block, int x, int y)
{
	const DXT5Block *src = (const DXT5Block *)block;
	const int index = (int)(dxt5_alpha_bits(src) >> (y * 12 + x * 3)) & 7;
	dxt_colors_t dxt;

	decode_colors(&dxt, &src->color, 0);
	return dxt.colors[(src->color.lines[y] >> (x * 2)) & 3] | ((u32)dxt5_alpha(src, index) << 24);
}

bool DecodeDXT1Block(u32 *dst, const DXT1Block *src, int pitch, int width, int height)
{
	bool any_color3 = false;
	dxt_colors_t dxt;
	int y;

	decode_colors(&dxt, src, 255);
	for (y = 0; y < height; y++)
	{
		u32 colordata = src->lines[y];
		int x;

		for (x = 0; x < width; x++)
		{
			any_color3 |= (colordata & 3) == 3;
			dst[x] = dxt.colors[colordata & 3];
			colordata >>= 2;
		}
		dst += pitch;
	}
	return !(dxt.alpha_mode && any_color3);
}

void DecodeDXT3Block(u32 *dst, const DXT3Block *src, int pitch, int width, int height)
{
	dxt_colors_t dxt;
	int y;

	decode_colors(&dxt, &src->color, 0);
	for (y = 0; y < height; y++)
	{
		u32 colordata = src->color.lines[y];
		u32 alphadata = src->alphaLines[y];
		int x;

		for (x = 0; x < width; x++)
		{
			dst[x] = dxt.colors[colordata & 3] | (alphadata << 28);
			colordata >>= 2;
			alphadata >>= 4;
		}
		dst += pitch;
	}
}

void DecodeDXT5Block(u32 *dst, const DXT5Block *src, int pitch, int width, int height)
{
	const u64 all_alpha = dxt5_alpha_bits(src);
	u32 alphas[8];
	dxt_colors_t dxt;
	int i;
	int y;

	decode_colors(&dxt, &src->color, 0);
	for (i = 0; i < 8; i++)
		alphas[i] = (u32)dxt5_alpha(src, i) << 24;
	for (y = 0; y < height; y++)
	{
		u32 colordata = src->color.lines[y];
		u32 alphadata = (u32)(all_alpha >> (12 * y));
		int x;

		for (x = 0; x < width; x++)
		{
			dst[x] = dxt.colors[colordata & 3] | alphas[alphadata & 7];
			colordata >>= 2;
			alphadata >>= 3;
		}
		dst += pitch;
	}
}

#ifdef _M_SSE
static INLINE u32 SSEReduce32And(__m128i value)
{
	value = _mm_and_si128(value, _mm_shuffle_epi32(value, _MM_SHUFFLE(1, 0, 3, 2)));
	value = _mm_and_si128(value, _mm_shuffle_epi32(value, _MM_SHUFFLE(1, 1, 1, 1)));
	return _mm_cvtsi128_si32(value);
}
static INLINE u32 SSEReduce16And(__m128i value)
{
	u32 mask = SSEReduce32And(value);

	return mask & (mask >> 16);
}
#endif

#if PPSSPP_ARCH(ARM_NEON)
static INLINE u32 NEONReduce32And(uint32x4_t value)
{
	/* TODO: Maybe a shuffle and a vector and, or something? */
	return vgetq_lane_u32(value, 0) & vgetq_lane_u32(value, 1) & vgetq_lane_u32(value, 2) & vgetq_lane_u32(value, 3);
}
static INLINE u32 NEONReduce16And(uint16x8_t value)
{
	uint32x4_t value32 = vreinterpretq_u32_u16(value);
	/* TODO: Maybe a shuffle and a vector and, or something? */
	u32 mask = vgetq_lane_u32(value32, 0) & vgetq_lane_u32(value32, 1) & vgetq_lane_u32(value32, 2) & vgetq_lane_u32(value32, 3);

	return mask & (mask >> 16);
}
#endif

void CopyAndSumMask16(u16 *dst, const u16 *src, int width, u32 *outMask)
{
	u16 mask = 0xFFFF;
	int i;
#ifdef _M_SSE
	if (width >= 8)
	{
		__m128i wideMask = _mm_set1_epi32(0xFFFFFFFF);

		while (width >= 8)
		{
			__m128i color = _mm_loadu_si128((__m128i *)src);

			wideMask = _mm_and_si128(wideMask, color);
			_mm_storeu_si128((__m128i *)dst, color);
			src += 8;
			dst += 8;
			width -= 8;
		}
		mask = SSEReduce16And(wideMask);
	}
#elif PPSSPP_ARCH(ARM_NEON)
	if (width >= 8)
	{
		uint16x8_t wideMask = vdupq_n_u16(0xFFFF);

		while (width >= 8)
		{
			uint16x8_t colors = vld1q_u16(src);

			wideMask = vandq_u16(wideMask, colors);
			vst1q_u16(dst, colors);
			src += 8;
			dst += 8;
			width -= 8;
		}
		mask = NEONReduce16And(wideMask);
	}
#endif

	DO_NOT_VECTORIZE_LOOP
	for (i = 0; i < width; i++)
	{
		u16 color = src[i];

		mask &= color;
		dst[i] = color;
	}
	*outMask &= (u32)mask;
}

void CopyAndSumMask32(u32 *dst, const u32 *src, int width, u32 *outMask)
{
	u32 mask = 0xFFFFFFFF;
	int i;
#ifdef _M_SSE
	if (width >= 4)
	{
		__m128i wideMask = _mm_set1_epi32(0xFFFFFFFF);

		while (width >= 4)
		{
			__m128i color = _mm_loadu_si128((__m128i *)src);

			wideMask = _mm_and_si128(wideMask, color);
			_mm_storeu_si128((__m128i *)dst, color);
			src += 4;
			dst += 4;
			width -= 4;
		}
		mask = SSEReduce32And(wideMask);
	}
#elif PPSSPP_ARCH(ARM_NEON)
	if (width >= 4)
	{
		uint32x4_t wideMask = vdupq_n_u32(0xFFFFFFFF);

		while (width >= 4)
		{
			uint32x4_t colors = vld1q_u32(src);

			wideMask = vandq_u32(wideMask, colors);
			vst1q_u32(dst, colors);
			src += 4;
			dst += 4;
			width -= 4;
		}
		mask = NEONReduce32And(wideMask);
	}
#endif

	DO_NOT_VECTORIZE_LOOP
	for (i = 0; i < width; i++)
	{
		u32 color = src[i];

		mask &= color;
		dst[i] = color;
	}
	*outMask &= (u32)mask;
}

void CheckMask16(const u16 *src, int width, u32 *outMask)
{
	u16 mask = 0xFFFF;
	int i;
#ifdef _M_SSE
	if (width >= 8)
	{
		__m128i wideMask = _mm_set1_epi32(0xFFFFFFFF);

		while (width >= 8)
		{
			wideMask = _mm_and_si128(wideMask, _mm_loadu_si128((__m128i *)src));
			src += 8;
			width -= 8;
		}
		mask = SSEReduce16And(wideMask);
	}
#elif PPSSPP_ARCH(ARM_NEON)
	if (width >= 8)
	{
		uint16x8_t wideMask = vdupq_n_u16(0xFFFF);

		while (width >= 8)
		{
			wideMask = vandq_u16(wideMask, vld1q_u16(src));
			src += 8;
			width -= 8;
		}
		mask = NEONReduce16And(wideMask);
	}
#endif

	DO_NOT_VECTORIZE_LOOP
	for (i = 0; i < width; i++)
		mask &= src[i];
	*outMask &= (u32)mask;
}

void CheckMask32(const u32 *src, int width, u32 *outMask)
{
	u32 mask = 0xFFFFFFFF;
	int i;
#ifdef _M_SSE
	if (width >= 4)
	{
		__m128i wideMask = _mm_set1_epi32(0xFFFFFFFF);

		while (width >= 4)
		{
			wideMask = _mm_and_si128(wideMask, _mm_loadu_si128((__m128i *)src));
			src += 4;
			width -= 4;
		}
		mask = SSEReduce32And(wideMask);
	}
#elif PPSSPP_ARCH(ARM_NEON)
	if (width >= 4)
	{
		uint32x4_t wideMask = vdupq_n_u32(0xFFFFFFFF);

		while (width >= 4)
		{
			wideMask = vandq_u32(wideMask, vld1q_u32(src));
			src += 4;
			width -= 4;
		}
		mask = NEONReduce32And(wideMask);
	}
#endif

	DO_NOT_VECTORIZE_LOOP
	for (i = 0; i < width; i++)
		mask &= src[i];
	*outMask &= (u32)mask;
}

/* gstate_transform_clut_index(), with what is the same for all indices */
#define INDEX_TRANSFORM() \
	const int shift  = gstate_clut_index_shift(); \
	const u32 keep   = gstate_clut_index_mask(); \
	const u32 offset = gstate_transform_clut_index(0)
#define TRANSFORM_INDEX(index) ((((u32)(index) >> shift) & keep) | offset)

/* Usually there is no special offset, mask or shift. */
#define DEINDEX_ROW(index_t, clut_t, simple) \
	do \
	{ \
		const index_t *index = (const index_t *)indexed; \
		if (gstate_is_clut_index_simple()) \
		{ \
			for (i = 0; i < length; i++) \
			{ \
				const clut_t color = clut[simple]; \
				sum &= color; \
				dest[i] = color; \
			} \
		} \
		else \
		{ \
			for (i = 0; i < length; i++) \
			{ \
				const clut_t color = clut[TRANSFORM_INDEX(index[i])]; \
				sum &= color; \
				dest[i] = color; \
			} \
		} \
	} while (0)

/* What there may be of one at the end is of textures of width 1. */
#define DEINDEX_ROW4(clut_t, low, high) \
	do \
	{ \
		for (i = 0; i + 1 < length; i += 2) \
		{ \
			const u32 index = indexed[i >> 1]; \
			const clut_t color0 = clut[low]; \
			const clut_t color1 = clut[high]; \
			dest[i] = color0; \
			dest[i + 1] = color1; \
			sum &= color0 & color1; \
		} \
		if (i < length) \
		{ \
			const u32 index = indexed[i >> 1]; \
			const clut_t color0 = clut[low]; \
			dest[i] = color0; \
			sum &= color0; \
		} \
	} while (0)

void deindex_row16(u16 *dest, const void *indexed, int index_size, int length, const u16 *clut, u32 *mask)
{
	u16 sum = 0xFFFF;
	int i;
	INDEX_TRANSFORM();

	if (index_size == 1)
		DEINDEX_ROW(u8, u16, index[i]);
	else if (index_size == 2)
		DEINDEX_ROW(u16, u16, index[i] & 0xFF);
	else
		DEINDEX_ROW(u32, u16, index[i] & 0xFF);
	*mask &= sum;
}

void deindex_row32(u32 *dest, const void *indexed, int index_size, int length, const u32 *clut, u32 *mask)
{
	u32 sum = 0xFFFFFFFF;
	int i;
	INDEX_TRANSFORM();

	if (index_size == 1)
		DEINDEX_ROW(u8, u32, index[i]);
	else if (index_size == 2)
		DEINDEX_ROW(u16, u32, index[i] & 0xFF);
	else
		DEINDEX_ROW(u32, u32, index[i] & 0xFF);
	*mask &= sum;
}

void deindex4_row16(u16 *dest, const u8 *indexed, int length, const u16 *clut, u32 *mask)
{
	u16 sum = 0xFFFF;
	int i;
	INDEX_TRANSFORM();

	if (gstate_is_clut_index_simple())
		DEINDEX_ROW4(u16, index & 0xF, index >> 4);
	else
		DEINDEX_ROW4(u16, TRANSFORM_INDEX(index & 0xF), TRANSFORM_INDEX(index >> 4));
	*mask &= sum;
}

void deindex4_row32(u32 *dest, const u8 *indexed, int length, const u32 *clut, u32 *mask)
{
	u32 sum = 0xFFFFFFFF;
	int i;
	INDEX_TRANSFORM();

	if (gstate_is_clut_index_simple())
		DEINDEX_ROW4(u32, index & 0xF, index >> 4);
	else
		DEINDEX_ROW4(u32, TRANSFORM_INDEX(index & 0xF), TRANSFORM_INDEX(index >> 4));
	*mask &= sum;
}

void deindex4_row_ramp(u16 *dest, const u8 *indexed, int length, u16 color, bool alpha_high)
{
	const u16 *indexed16 = (const u16 *)indexed;
	const u32 color32 = ((u32)color << 16) | color;
	u32 *dest32 = (u32 *)dest;
	int i;

	if (alpha_high)
	{
		for (i = 0; i < length / 2; i += 2)
		{
			const u32 index = *indexed16++;

			dest32[i + 0] = color32 | ((index & 0x00f0) << 24) | ((index & 0x000f) << 12);
			dest32[i + 1] = color32 | ((index & 0xf000) << 16) | ((index & 0x0f00) << 4);
		}
	}
	else
	{
		for (i = 0; i < length / 2; i += 2)
		{
			const u32 index = *indexed16++;

			dest32[i + 0] = color32 | ((index & 0x00f0) << 12) | ((index & 0x000f) >> 0);
			dest32[i + 1] = color32 | ((index & 0xf000) << 4) | ((index & 0x0f00) >> 8);
		}
	}
}
