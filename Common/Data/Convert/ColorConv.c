/* Copyright (c) 2015- PPSSPP Project.

 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.

 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.

 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/

 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <string.h>

#include "Common/Data/Convert/ColorConv.h"

#if PPSSPP_ARCH(SSE2)
#include <emmintrin.h>
#define CONV_SSE2
#elif PPSSPP_ARCH(ARM_NEON)
#include <arm_neon.h>
#define CONV_NEON
#endif

/* Pixels that the vector loop has done go before those of the scalar one. */
#ifdef CONV_SSE2
#define LOADU(p)    _mm_loadu_si128((const __m128i*)(p))
#define STOREU(p, v) _mm_storeu_si128((__m128i*)(p), v)
#endif

void ConvertBGRA8888ToRGBA8888(u32 *dst, const u32 *src, u32 numPixels)
{
   u32 i = 0;
#ifdef CONV_SSE2
   const __m128i mask_ga = _mm_set1_epi32((int)0xFF00FF00);

   for (; numPixels - i >= 4; i += 4)
   {
      const __m128i c  = LOADU(src + i);
      const __m128i rb = _mm_andnot_si128(mask_ga, c);
      const __m128i br = _mm_or_si128(_mm_slli_epi32(rb, 16),
            _mm_srli_epi32(rb, 16));
      STOREU(dst + i, _mm_or_si128(_mm_and_si128(c, mask_ga), br));
   }
#endif
   for (; i < numPixels; i++)
   {
      const u32 c = src[i];
      dst[i] = ((c >> 16) & 0xFF) | (c & 0xFF00FF00) | ((c << 16) & 0xFF0000);
   }
}

void ConvertBGRA8888ToRGB888(u8 *dst, const u32 *src, u32 numPixels)
{
   u32 i;
   for (i = 0; i < numPixels; i++, dst += 3)
   {
      const u32 c = src[i];
      dst[0] = (u8)(c >> 16);
      dst[1] = (u8)(c >> 8);
      dst[2] = (u8)c;
   }
}

void ConvertRGBA8888ToRGB888(u8 *dst, const u32 *src, u32 numPixels)
{
   u32 i;
   for (i = 0; i < numPixels; i++, dst += 3)
   {
      const u32 c = src[i];
      dst[0] = (u8)c;
      dst[1] = (u8)(c >> 8);
      dst[2] = (u8)(c >> 16);
   }
}

void ConvertRGBA8888ToRGBA5551(u16 *dst, const u32 *src, u32 numPixels)
{
   u32 i = 0;
#ifdef CONV_SSE2
   /* fp64's, see #19751. */
   const __m128i mask_rb = _mm_set1_epi32(0x00F800F8);
   const __m128i mask_ga = _mm_set1_epi32((int)0x8000F800);
   const __m128i mul_rb  = _mm_set1_epi32(0x04000001);
   const __m128i mul_ga  = _mm_set1_epi32(0x00400001);

   for (; numPixels - i >= 8; i += 8)
   {
      const __m128i c0 = LOADU(src + i);
      const __m128i c1 = LOADU(src + i + 4);
      __m128i rb0      = _mm_srli_epi32(_mm_and_si128(c0, mask_rb), 3);
      __m128i rb1      = _mm_srli_epi32(_mm_and_si128(c1, mask_rb), 3);
      __m128i ga0      = _mm_srli_epi32(_mm_and_si128(c0, mask_ga), 11);
      __m128i ga1      = _mm_srli_epi32(_mm_and_si128(c1, mask_ga), 11);
      rb0              = _mm_madd_epi16(rb0, mul_rb);
      rb1              = _mm_madd_epi16(rb1, mul_rb);
      ga0              = _mm_madd_epi16(ga0, mul_ga);
      ga1              = _mm_madd_epi16(ga1, mul_ga);
      rb0              = _mm_packs_epi32(rb0, rb1);
      ga0              = _mm_slli_epi32(_mm_packs_epi32(ga0, ga1), 5);
      STOREU(dst + i, _mm_or_si128(ga0, rb0));
   }
#endif
   for (; i < numPixels; i++)
      dst[i] = RGBA8888toRGBA5551(src[i]);
}

#ifdef CONV_SSE2
static INLINE __m128i bgra8888_to_5551(__m128i c)
{
   const __m128i mask_ag = _mm_set1_epi32((int)0x8000F800);
   const __m128i mask_rb = _mm_set1_epi32(0x00F800F8);
   const __m128i ag      = _mm_and_si128(c, mask_ag);
   const __m128i rb      = _mm_and_si128(c, mask_rb);
   __m128i v             = _mm_or_si128(_mm_srli_epi32(ag, 16),
         _mm_srli_epi32(ag, 6));
   v = _mm_or_si128(v, _mm_srli_epi32(rb, 19));
   v = _mm_or_si128(v, _mm_slli_epi32(rb, 7));
   /* The low half with its sign, for a signed pack to keep the bits. */
   return _mm_srai_epi32(_mm_slli_epi32(v, 16), 16);
}
#endif

void ConvertBGRA8888ToRGBA5551(u16 *dst, const u32 *src, u32 numPixels)
{
   u32 i = 0;
#ifdef CONV_SSE2
   for (; numPixels - i >= 8; i += 8)
      STOREU(dst + i, _mm_packs_epi32(bgra8888_to_5551(LOADU(src + i)),
               bgra8888_to_5551(LOADU(src + i + 4))));
#endif
   for (; i < numPixels; i++)
      dst[i] = BGRA8888toRGBA5551(src[i]);
}

#define CONVERT_EACH(name, dst_t, src_t, expr) \
void name(dst_t *dst, const src_t *src, u32 numPixels) \
{ \
   u32 i; \
   for (i = 0; i < numPixels; i++) \
      dst[i] = expr(src[i]); \
}

CONVERT_EACH(ConvertBGRA8888ToRGB565,   u16, u32, BGRA8888toRGB565)
CONVERT_EACH(ConvertBGRA8888ToRGBA4444, u16, u32, BGRA8888toRGBA4444)
CONVERT_EACH(ConvertRGBA8888ToRGB565,   u16, u32, RGBA8888toRGB565)
CONVERT_EACH(ConvertRGBA8888ToRGBA4444, u16, u32, RGBA8888toRGBA4444)

static INLINE u32 rgba4444_to_bgra8888(u16 c)
{
   return ((u32)Convert4To8((c >> 12) & 0xf) << 24)
      | ((u32)Convert4To8(c & 0xf) << 16)
      | ((u32)Convert4To8((c >> 4) & 0xf) << 8)
      | Convert4To8((c >> 8) & 0xf);
}

static INLINE u32 rgba5551_to_bgra8888(u16 c)
{
   return ((c & 0x8000) ? 0xFF000000 : 0)
      | ((u32)Convert5To8(c & 0x1f) << 16)
      | ((u32)Convert5To8((c >> 5) & 0x1f) << 8)
      | Convert5To8((c >> 10) & 0x1f);
}

static INLINE u32 rgb565_to_bgra8888(u16 c)
{
   return 0xFF000000
      | ((u32)Convert5To8(c & 0x1f) << 16)
      | ((u32)Convert6To8((c >> 5) & 0x3f) << 8)
      | Convert5To8((c >> 11) & 0x1f);
}

#ifdef CONV_SSE2
/* Eight pixels from 16 bits each, whose channels are in bytes of their own:
 * r and b in the low ones, g and a in the high ones. */
static INLINE void store_8888(u32 *dst, __m128i r, __m128i g, __m128i b,
      __m128i a, int bgra)
{
   const __m128i lo = _mm_or_si128(bgra ? b : r, g);
   const __m128i hi = _mm_or_si128(bgra ? r : b, a);
   STOREU(dst,     _mm_unpacklo_epi16(lo, hi));
   STOREU(dst + 4, _mm_unpackhi_epi16(lo, hi));
}

static INLINE __m128i widen5(__m128i v)
{
   return _mm_or_si128(_mm_slli_epi16(v, 3), _mm_srli_epi16(v, 2));
}
#endif

static INLINE void convert_565(u32 *dst, const u16 *src, u32 numPixels,
      int bgra)
{
   u32 i = 0;
#ifdef CONV_SSE2
   const __m128i mask5 = _mm_set1_epi16(0x001f);
   const __m128i mask6 = _mm_set1_epi16(0x003f);
   const __m128i a     = _mm_set1_epi16((short)0xff00);

   for (; numPixels - i >= 8; i += 8)
   {
      const __m128i c = LOADU(src + i);
      __m128i g       = _mm_and_si128(_mm_srli_epi16(c, 5), mask6);
      g = _mm_or_si128(_mm_slli_epi16(g, 2), _mm_srli_epi16(g, 4));
      store_8888(dst + i, widen5(_mm_and_si128(c, mask5)),
            _mm_slli_epi16(g, 8), widen5(_mm_srli_epi16(c, 11)), a, bgra);
   }
#endif
   for (; i < numPixels; i++)
      dst[i] = bgra ? rgb565_to_bgra8888(src[i]) : RGB565ToRGBA8888(src[i]);
}

static INLINE void convert_5551(u32 *dst, const u16 *src, u32 numPixels,
      int bgra)
{
   u32 i = 0;
#ifdef CONV_SSE2
   const __m128i mask5 = _mm_set1_epi16(0x001f);

   for (; numPixels - i >= 8; i += 8)
   {
      const __m128i c = LOADU(src + i);
      const __m128i r = _mm_and_si128(c, mask5);
      const __m128i g = _mm_and_si128(_mm_srli_epi16(c, 5), mask5);
      const __m128i b = _mm_and_si128(_mm_srli_epi16(c, 10), mask5);
      const __m128i a = _mm_slli_epi16(_mm_srai_epi16(c, 15), 8);
      store_8888(dst + i, widen5(r), _mm_slli_epi16(widen5(g), 8),
            widen5(b), a, bgra);
   }
#endif
   for (; i < numPixels; i++)
      dst[i] = bgra ? rgba5551_to_bgra8888(src[i])
         : RGBA5551ToRGBA8888(src[i]);
}

static INLINE void convert_4444(u32 *dst, const u16 *src, u32 numPixels,
      int bgra)
{
   u32 i = 0;
#ifdef CONV_SSE2
   const __m128i mask = _mm_set1_epi16(0x0f0f);

   for (; numPixels - i >= 8; i += 8)
   {
      /* Each digit in a byte of its own, twice. */
      const __m128i c = LOADU(src + i);
      __m128i rb      = _mm_and_si128(c, mask);
      __m128i ga      = _mm_and_si128(_mm_srli_epi16(c, 4), mask);
      const __m128i m = _mm_set1_epi16(0x00ff);
      rb = _mm_or_si128(rb, _mm_slli_epi16(rb, 4));
      ga = _mm_or_si128(ga, _mm_slli_epi16(ga, 4));
      store_8888(dst + i, _mm_and_si128(rb, m), _mm_slli_epi16(ga, 8),
            _mm_srli_epi16(rb, 8), _mm_andnot_si128(m, ga), bgra);
   }
#endif
   for (; i < numPixels; i++)
      dst[i] = bgra ? rgba4444_to_bgra8888(src[i])
         : RGBA4444ToRGBA8888(src[i]);
}

#define CONVERT_BOTH(rgba, bgra, body) \
void rgba(u32 *dst, const u16 *src, u32 numPixels) \
{ \
   body(dst, src, numPixels, 0); \
} \
void bgra(u32 *dst, const u16 *src, u32 numPixels) \
{ \
   body(dst, src, numPixels, 1); \
}

CONVERT_BOTH(ConvertRGB565ToRGBA8888,   ConvertRGB565ToBGRA8888,   convert_565)
CONVERT_BOTH(ConvertRGBA5551ToRGBA8888, ConvertRGBA5551ToBGRA8888, convert_5551)
CONVERT_BOTH(ConvertRGBA4444ToRGBA8888, ConvertRGBA4444ToBGRA8888, convert_4444)

/* The 16-bit ones that turn a pixel's channels around. */

void ConvertRGBA4444ToABGR4444(u16 *dst, const u16 *src, u32 numPixels)
{
   u32 i = 0;
#ifdef CONV_SSE2
   const __m128i mask = _mm_set1_epi16(0x00F0);

   for (; numPixels - i >= 8; i += 8)
   {
      const __m128i c = LOADU(src + i);
      __m128i v       = _mm_or_si128(_mm_srli_epi16(c, 12),
            _mm_slli_epi16(c, 12));
      v = _mm_or_si128(v, _mm_and_si128(_mm_srli_epi16(c, 4), mask));
      v = _mm_or_si128(v, _mm_slli_epi16(_mm_and_si128(c, mask), 4));
      STOREU(dst + i, v);
   }
#elif defined(CONV_NEON)
   const uint16x8_t mask = vdupq_n_u16(0x00F0);

   for (; numPixels - i >= 8; i += 8)
   {
      const uint16x8_t c = vld1q_u16(src + i);
      uint16x8_t v       = vorrq_u16(vshrq_n_u16(c, 12), vshlq_n_u16(c, 12));
      v = vorrq_u16(v, vandq_u16(vshrq_n_u16(c, 4), mask));
      v = vorrq_u16(v, vshlq_n_u16(vandq_u16(c, mask), 4));
      vst1q_u16(dst + i, v);
   }
#endif
   for (; i < numPixels; i++)
   {
      const u32 c = src[i];
      dst[i] = (u16)((c >> 12) | ((c >> 4) & 0x00F0) | ((c << 4) & 0x0F00)
            | (c << 12));
   }
}

void ConvertRGBA5551ToABGR1555(u16 *dst, const u16 *src, u32 numPixels)
{
   u32 i = 0;
#ifdef CONV_SSE2
   const __m128i mask_b = _mm_set1_epi16(0x003E);
   const __m128i mask_g = _mm_set1_epi16(0x07C0);

   for (; numPixels - i >= 8; i += 8)
   {
      const __m128i c = LOADU(src + i);
      __m128i v       = _mm_or_si128(_mm_srli_epi16(c, 15),
            _mm_slli_epi16(c, 11));
      v = _mm_or_si128(v, _mm_and_si128(_mm_srli_epi16(c, 9), mask_b));
      v = _mm_or_si128(v, _mm_and_si128(_mm_slli_epi16(c, 1), mask_g));
      STOREU(dst + i, v);
   }
#elif defined(CONV_NEON)
   const uint16x8_t mask_b = vdupq_n_u16(0x003E);
   const uint16x8_t mask_g = vdupq_n_u16(0x07C0);

   for (; numPixels - i >= 8; i += 8)
   {
      const uint16x8_t c = vld1q_u16(src + i);
      uint16x8_t v       = vorrq_u16(vshrq_n_u16(c, 15), vshlq_n_u16(c, 11));
      v = vorrq_u16(v, vandq_u16(vshrq_n_u16(c, 9), mask_b));
      v = vorrq_u16(v, vandq_u16(vshlq_n_u16(c, 1), mask_g));
      vst1q_u16(dst + i, v);
   }
#endif
   for (; i < numPixels; i++)
   {
      const u32 c = src[i];
      dst[i] = (u16)((c >> 15) | ((c >> 9) & 0x003E) | ((c << 1) & 0x07C0)
            | (c << 11));
   }
}

void ConvertRGB565ToBGR565(u16 *dst, const u16 *src, u32 numPixels)
{
   u32 i = 0;
#ifdef CONV_SSE2
   const __m128i mask_g = _mm_set1_epi16(0x07E0);

   for (; numPixels - i >= 8; i += 8)
   {
      const __m128i c = LOADU(src + i);
      __m128i v       = _mm_or_si128(_mm_srli_epi16(c, 11),
            _mm_slli_epi16(c, 11));
      STOREU(dst + i, _mm_or_si128(v, _mm_and_si128(c, mask_g)));
   }
#elif defined(CONV_NEON)
   const uint16x8_t mask_g = vdupq_n_u16(0x07E0);

   for (; numPixels - i >= 8; i += 8)
   {
      const uint16x8_t c = vld1q_u16(src + i);
      const uint16x8_t v = vorrq_u16(vshrq_n_u16(c, 11), vshlq_n_u16(c, 11));
      vst1q_u16(dst + i, vorrq_u16(v, vandq_u16(c, mask_g)));
   }
#endif
   for (; i < numPixels; i++)
   {
      const u32 c = src[i];
      dst[i] = (u16)((c >> 11) | (c & 0x07E0) | (c << 11));
   }
}

void ConvertBGRA5551ToABGR1555(u16 *dst, const u16 *src, u32 numPixels)
{
   u32 i = 0;
#ifdef CONV_SSE2
   for (; numPixels - i >= 8; i += 8)
   {
      const __m128i c = LOADU(src + i);
      STOREU(dst + i, _mm_or_si128(_mm_srli_epi16(c, 15),
               _mm_slli_epi16(c, 1)));
   }
#endif
   for (; i < numPixels; i++)
   {
      const u32 c = src[i];
      dst[i] = (u16)((c >> 15) | (c << 1));
   }
}
