/* Copyright (c) 2013- PPSSPP Project.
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


#include <retro_posix_source.h>

#include <string.h>

#include "ppsspp_config.h"

#include "Common/Data/Convert/ColorConv.h"
#include "Common/Math/SIMDHeaders.h"
#include "Core/HDRemaster.h"
#include "GPU/Common/VertexDecoderHandwritten.h"

/* Vertex types that games use a lot, with the bytes and how many of them there were:
 *
 * Wipeout Pure:
 * [0400013f] P: s16 N: s8 C: 8888 T: f  (24b) (1495430)
 * Flatout:
 * [04000122] P: s16 N: s8 T: u16  (14b) (3901754)
 * [04000116] P: s16 C: 5551 T: u16  (12b) (2225841)
 * Test drive:
 * [05000100] P: s16  (6b) (2827872)
 * [050011ff] P: f N: f C: 8888 T: f I: u16  (36b) (3812112)
 * Burnout Dominator:
 * [04000122] P: s16 N: s8 T: u16  (14b) (1710813)
 * [04000116] P: s16 C: 5551 T: u16  (12b) (7688298) */

/* Input: 4 + 4 + 4 + 12 = 24 bytes */
typedef struct GOWVTX
{
	u16 uv[2];
	u32 packed_normal;
	u32 col;
	float pos[3];
} GOWVTX;

/* Output: 8 + 4 + 4 + 12 = 28 bytes */
typedef struct GOWOutVTX
{
	float uv[2];
	u32 packed_normal;
	u32 col;
	float pos[3];
} GOWOutVTX;

typedef struct GTAVTX
{
	u8 uv[2];
	u16 col;
	s16 pos[3];
} GTAVTX;

typedef struct GTAOutVTX
{
	float uv[2];
	u32 col;
	float pos[3];
} GTAOutVTX;

/* This is the first GoW one. TODO: Do two verts at a time.
 * God of War. */
void VtxDec_Tu16_C8888_Pfloat(const u8 *srcp, u8 *dstp, int count, const UVScale *uvScaleOffset)
{
	const GOWVTX *src = (const GOWVTX *)srcp;
	GOWOutVTX *dst    = (GOWOutVTX *)dstp;
	/* The HD Remasters double the texture coordinates, see Step_TcU16DoublePrescale. */
	const float uvDiv = g_DoubleTextureCoordinates ? (1.0f / 16384.0f) : (1.0f / 32768.0f);
	float scale[4];
	u32 alpha         = 0xFFFFFFFF;
	int i;
#if PPSSPP_ARCH(SSE2) || PPSSPP_ARCH(ARM_NEON)
	/* The position is loaded together with the color, as lanes 1-3. A NaN or infinite coordinate has
	 * to come out finite, so that the viewport scale can zero it later like the PSP does. Which finite
	 * value doesn't matter, so any lane with an all-ones exponent is zeroed. Lane 0 (the color) is
	 * left alone: its mask is 0, which never equals the exponent. */
	static const u32 expMask[4] = { 0, 0x7F800000, 0x7F800000, 0x7F800000 };
#endif

	scale[0] = uvScaleOffset->uScale * uvDiv;
	scale[1] = uvScaleOffset->vScale * uvDiv;
	scale[2] = uvScaleOffset->uOff;
	scale[3] = uvScaleOffset->vOff;

#if PPSSPP_ARCH(SSE2)
	{
		const __m128 uvScale     = _mm_loadu_ps(scale);
		const __m128 uvOff       = _mm_movehl_ps(uvScale, uvScale);
		const __m128i posExpMask = _mm_loadu_si128((const __m128i *)expMask);
		const __m128i expAllOnes = _mm_set1_epi32(0x7F800000);
		__m128i alphaMask        = _mm_set1_epi32(-1);

		for (i = 0; i < count; i++)
		{
			__m128i uv;
			__m128i colpos = _mm_loadu_si128((const __m128i *)&src[i].col);
			s32 packed_uv;

			memcpy(&packed_uv, src[i].uv, sizeof(packed_uv));
			uv        = _mm_unpacklo_epi16(_mm_cvtsi32_si128(packed_uv), _mm_setzero_si128());
			alphaMask = _mm_and_si128(alphaMask, colpos);
			colpos    = _mm_andnot_si128(_mm_cmpeq_epi32(_mm_and_si128(colpos, posExpMask), expAllOnes), colpos);
			_mm_storel_epi64((__m128i *)dst[i].uv, _mm_castps_si128(_mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(uv), uvScale), uvOff)));
			dst[i].packed_normal = src[i].packed_normal;
			_mm_storeu_si128((__m128i *)&dst[i].col, colpos);
		}
		alpha = _mm_cvtsi128_si32(alphaMask);
	}
#elif PPSSPP_ARCH(ARM_NEON)
	{
		const float32x2_t uvScale   = vld1_f32(scale);
		const float32x2_t uvOff     = vld1_f32(scale + 2);
		const uint32x4_t posExpMask = vld1q_u32(expMask);
		const uint32x4_t expAllOnes = vdupq_n_u32(0x7F800000);
		uint32x4_t alphaMask        = vdupq_n_u32(0xFFFFFFFF);

		for (i = 0; i < count; i++)
		{
			/* Only the first two of these four. TODO: maybe there's a better way? */
			const float32x2_t uv = vcvt_f32_u32(vget_low_u32(vmovl_u16(vld1_u16(src[i].uv))));
			uint32x4_t colpos    = vld1q_u32(&src[i].col);

			alphaMask = vandq_u32(alphaMask, colpos);
			colpos    = vbicq_u32(colpos, vceqq_u32(vandq_u32(colpos, posExpMask), expAllOnes));
#if PPSSPP_ARCH(ARM64_NEON)
			/* Fused, like the arm64 JIT and the steps as the compiler builds them. */
			vst1_f32(dst[i].uv, vfma_f32(uvOff, uv, uvScale));
#else
			vst1_f32(dst[i].uv, vadd_f32(vmul_f32(uv, uvScale), uvOff));
#endif
			dst[i].packed_normal = src[i].packed_normal;
			vst1q_u32(&dst[i].col, colpos);
		}
		alpha = vgetq_lane_u32(alphaMask, 0);
	}
#else
	for (i = 0; i < count; i++)
	{
		dst[i].uv[0]         = src[i].uv[0] * scale[0] + scale[2];
		dst[i].uv[1]         = src[i].uv[1] * scale[1] + scale[3];
		dst[i].packed_normal = src[i].packed_normal;
		dst[i].col           = src[i].col;
		dst[i].pos[0]        = src[i].pos[0];
		dst[i].pos[1]        = src[i].pos[1];
		dst[i].pos[2]        = src[i].pos[2];
		alpha &= src[i].col;
	}
#endif
	gstate_c.vertexFullAlpha = (alpha >> 24) == 0xFF;
}

void VtxDec_Tu8_C5551_Ps16(const u8 *srcp, u8 *dstp, int count, const UVScale *uvScaleOffset)
{
	const GTAVTX *src  = (const GTAVTX *)srcp;
	GTAOutVTX *dst     = (GTAOutVTX *)dstp;
	const float uscale = uvScaleOffset->uScale * (1.0f / 128.0f);
	const float vscale = uvScaleOffset->vScale * (1.0f / 128.0f);
	const float uoff   = uvScaleOffset->uOff;
	const float voff   = uvScaleOffset->vOff;
	/* The colors, ANDed */
	u32 alpha          = 0xFFFFFFFF;

	/* Two vertices at a time, we can share some calculations.
	 * Doing four vertices at a time might be even better, can share more of the pesky color format conversion. */
#if PPSSPP_ARCH(SSE2)
	{
		const __m128 uvOff    = _mm_setr_ps(uoff, voff, uoff, voff);
		const __m128 uvScale  = _mm_setr_ps(uscale, vscale, uscale, vscale);
		const __m128 posScale = _mm_set1_ps(1.0f / 32768.0f);
		const __m128i rmask   = _mm_set1_epi32(0x001F);
		const __m128i gmask   = _mm_set1_epi32(0x03E0);
		const __m128i bmask   = _mm_set1_epi32(0x7c00);
		const __m128i amask   = _mm_set1_epi32(0x8000);
		const __m128i lowbits = _mm_set1_epi32(0x00070707);

		for (; count >= 2; count -= 2, src += 2, dst += 2)
		{
			__m128i pos0 = _mm_loadl_epi64((const __m128i *)src[0].pos);
			__m128i pos1 = _mm_loadl_epi64((const __m128i *)src[1].pos);
			/* U, V and the color of both. TODO: Can possibly shuffle them together. */
			__m128i uv, col, rgb;
			__m128 uvf;
			s32 uvcol0, uvcol1;

			memcpy(&uvcol0, src[0].uv, sizeof(uvcol0));
			memcpy(&uvcol1, src[1].uv, sizeof(uvcol1));
			alpha &= src[0].col & src[1].col;

			col = _mm_unpacklo_epi32(_mm_cvtsi32_si128(uvcol0), _mm_cvtsi32_si128(uvcol1));
			uv  = _mm_unpacklo_epi8(col, _mm_setzero_si128());
			/* u0 v0 . . u1 v1 . . as 16 bits */
			uv  = _mm_unpacklo_epi16(_mm_shuffle_epi32(uv, _MM_SHUFFLE(3, 1, 2, 0)), _mm_setzero_si128());
			uvf = _mm_add_ps(_mm_mul_ps(_mm_cvtepi32_ps(uv), uvScale), uvOff);
			col = _mm_srli_epi32(col, 16);

			pos0 = _mm_srai_epi32(_mm_unpacklo_epi16(pos0, pos0), 16);
			pos1 = _mm_srai_epi32(_mm_unpacklo_epi16(pos1, pos1), 16);

			/* Combined 5551 -> 8888 RGBA. Nasty. */
			rgb = _mm_or_si128(_mm_or_si128(
				_mm_slli_epi32(_mm_and_si128(col, rmask), 8 - 5),
				_mm_slli_epi32(_mm_and_si128(col, gmask), 16 - 10)),
				_mm_slli_epi32(_mm_and_si128(col, bmask), 24 - 15));
			rgb = _mm_or_si128(rgb, _mm_and_si128(_mm_srli_epi32(rgb, 5), lowbits));
			col = _mm_or_si128(rgb, _mm_srai_epi32(_mm_slli_epi32(_mm_and_si128(col, amask), 16), 7));

			/* TODO: Mix into fewer stores. */
			_mm_storeu_ps(dst[0].pos, _mm_mul_ps(_mm_cvtepi32_ps(pos0), posScale));
			_mm_storel_epi64((__m128i *)dst[1].uv, _mm_castps_si128(_mm_movehl_ps(uvf, uvf)));
			_mm_storeu_ps(dst[1].pos, _mm_mul_ps(_mm_cvtepi32_ps(pos1), posScale));
			_mm_storel_epi64((__m128i *)dst[0].uv, _mm_castps_si128(uvf));
			dst[0].col = _mm_cvtsi128_si32(col);
			dst[1].col = _mm_cvtsi128_si32(_mm_shuffle_epi32(col, _MM_SHUFFLE(1, 1, 1, 1)));
		}
	}
#elif PPSSPP_ARCH(ARM_NEON)
	{
		const float32x4_t uvScaleOff = vld1q_f32(&uvScaleOffset->uScale);
		const float32x4_t uvScale    = vmulq_f32(vcombine_f32(vget_low_f32(uvScaleOff), vget_low_f32(uvScaleOff)), vdupq_n_f32(1.0f / 128.0f));
		const float32x4_t uvOffset   = vcombine_f32(vget_high_f32(uvScaleOff), vget_high_f32(uvScaleOff));
		const float32x4_t posScale   = vdupq_n_f32(1.0f / 32768.0f);
		const uint32x2_t rmask       = vdup_n_u32(0x001F);
		const uint32x2_t gmask       = vdup_n_u32(0x03E0);
		const uint32x2_t bmask       = vdup_n_u32(0x7c00);
		const uint32x2_t amask       = vdup_n_u32(0x8000);
		const uint32x2_t lowbits     = vdup_n_u32(0x00070707);

		for (; count >= 2; count -= 2, src += 2, dst += 2)
		{
			const int16x4_t pos0 = vld1_s16(src[0].pos);
			const int16x4_t pos1 = vld1_s16(src[1].pos);
			const u32 uv0        = src[0].uv[0] | (src[0].uv[1] << 8) | (src[1].uv[0] << 16) | ((u32)src[1].uv[1] << 24);
			const u64 col0       = src[0].col | ((u64)src[1].col << 32);
			const float32x4_t uv = vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vreinterpret_u8_u64(vdup_n_u64(uv0))))));
			uint32x2_t col       = vreinterpret_u32_u64(vdup_n_u64(col0));
			uint32x2_t rgb;
			float32x4_t uvf;

			alpha &= src[0].col & src[1].col;
#if PPSSPP_ARCH(ARM64_NEON)
			uvf = vfmaq_f32(uvOffset, uv, uvScale);
#else
			uvf = vaddq_f32(vmulq_f32(uv, uvScale), uvOffset);
#endif

			/* Combined RGBA */
			rgb = vorr_u32(vorr_u32(
				vshl_n_u32(vand_u32(col, rmask), 8 - 5),
				vshl_n_u32(vand_u32(col, gmask), 16 - 10)),
				vshl_n_u32(vand_u32(col, bmask), 24 - 15));
			rgb = vorr_u32(rgb, vand_u32(vshr_n_u32(rgb, 5), lowbits));
			col = vorr_u32(rgb, vreinterpret_u32_s32(vshr_n_s32(vreinterpret_s32_u32(vshl_n_u32(vand_u32(col, amask), 16)), 7)));

			/* TODO: Mix into fewer stores. */
			vst1q_f32(dst[0].pos, vmulq_f32(vcvtq_f32_s32(vmovl_s16(pos0)), posScale));
			vst1_f32(dst[1].uv, vget_high_f32(uvf));
			vst1q_f32(dst[1].pos, vmulq_f32(vcvtq_f32_s32(vmovl_s16(pos1)), posScale));
			vst1_f32(dst[0].uv, vget_low_f32(uvf));
			dst[0].col = vget_lane_u32(col, 0);
			dst[1].col = vget_lane_u32(col, 1);
		}
	}
#endif

	for (; count > 0; count--, src++, dst++)
	{
		dst->uv[0]  = src->uv[0] * uscale + uoff;
		dst->uv[1]  = src->uv[1] * vscale + voff;
		dst->col    = RGBA5551ToRGBA8888(src->col);
		dst->pos[0] = src->pos[0] * (1.0f / 32768.0f);
		dst->pos[1] = src->pos[1] * (1.0f / 32768.0f);
		dst->pos[2] = src->pos[2] * (1.0f / 32768.0f);
		alpha &= src->col;
	}

	gstate_c.vertexFullAlpha = (alpha >> 15) & 1;
}
