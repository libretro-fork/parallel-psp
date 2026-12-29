#pragma once

#include <math.h>
#include <stdint.h>
#include <string.h>
#include <retro_inline.h>

#include "ppsspp_config.h"
#include "Common/Math/SIMDHeaders.h"

/* Utilities useful for filling in std140-layout uniform buffers, and similar. */

/* LSBs in f[0], etc. */
static INLINE void Uint8x4ToFloat4(float *f, uint32_t u)
{
#ifdef _M_SSE
	const __m128i zero = _mm_setzero_si128();
	const __m128i value32 = _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128((int)u), zero), zero);

	_mm_storeu_ps(f, _mm_mul_ps(_mm_cvtepi32_ps(value32), _mm_set1_ps(1.0f / 255.0f)));
#elif PPSSPP_ARCH(ARM_NEON)
	const uint16x8_t value16 = vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(u)));
	const uint32x4_t value32 = vmovl_u16(vget_low_u16(value16));

	vst1q_f32(f, vmulq_f32(vcvtq_f32_u32(value32), vdupq_n_f32(1.0f / 255.0f)));
#else
	f[0] = ((u >> 0) & 0xFF) * (1.0f / 255.0f);
	f[1] = ((u >> 8) & 0xFF) * (1.0f / 255.0f);
	f[2] = ((u >> 16) & 0xFF) * (1.0f / 255.0f);
	f[3] = ((u >> 24) & 0xFF) * (1.0f / 255.0f);
#endif
}

static INLINE uint32_t Float4ToUint8x4(const float *f)
{
#ifdef _M_SSE
	const __m128i zero = _mm_setzero_si128();
	const __m128i value = _mm_cvtps_epi32(_mm_mul_ps(_mm_loadu_ps(f), _mm_set1_ps(255.0f)));

	return (uint32_t)_mm_cvtsi128_si32(_mm_packus_epi16(_mm_packs_epi32(value, zero), zero));
#elif PPSSPP_ARCH(ARM_NEON)
	const uint32x4_t value = vcvtq_u32_f32(vmulq_f32(vld1q_f32(f), vdupq_n_f32(255.0f)));
	const uint16x4_t value16 = vqmovn_u32(value);

	return vget_lane_u32(vreinterpret_u32_u8(vqmovn_u16(vcombine_u16(value16, value16))), 0);
#else
	uint32_t u = 0;
	int i;

	for (i = 0; i < 4; i++)
	{
		uint32_t value = 0;

		if (f[i] > 1.0f)
			value = 255;
		else if (f[i] >= 0.0f)
			value = (uint32_t)(f[i] * 255.0f);
		u |= value << (i * 8);
	}
	return u;
#endif
}

static INLINE void Uint8x3ToFloat4_AlphaUint8(float *f, uint32_t u, uint8_t alpha)
{
	Uint8x4ToFloat4(f, (u & 0xFFFFFF) | ((uint32_t)alpha << 24));
}

static INLINE void Uint8x3ToFloat4(float *f, uint32_t u)
{
	Uint8x4ToFloat4(f, u & 0xFFFFFF);
}

static INLINE void Uint8x3ToFloat3(float *f, uint32_t u)
{
	float temp[4];

	Uint8x4ToFloat4(temp, u);
	f[0] = temp[0];
	f[1] = temp[1];
	f[2] = temp[2];
}

static INLINE void CopyFloat4(float *dest, const float *src)
{
	memcpy(dest, src, sizeof(float) * 4);
}

/* WARNING: This can quietly "over-load" src by 4 bytes. */
static INLINE void ExpandFloat24x3ToFloat4(float *dest, const uint32_t *src)
{
#ifdef _M_SSE
	_mm_storeu_si128((__m128i *)dest, _mm_slli_epi32(_mm_loadu_si128((const __m128i *)src), 8));
#elif PPSSPP_ARCH(ARM_NEON)
	vst1q_u32((uint32_t *)dest, vshlq_n_u32(vld1q_u32(src), 8));
#else
	uint32_t temp[4];

	temp[0] = src[0] << 8;
	temp[1] = src[1] << 8;
	temp[2] = src[2] << 8;
	temp[3] = 0;
	memcpy(dest, temp, sizeof(temp));
#endif
}

/* Note: If length is 0.0, it's gonna be left as 0.0 instead of trying to normalize. This is important. */
static INLINE void ExpandFloat24x3ToFloat4AndNormalize(float *dest, const uint32_t *src)
{
	float temp[4];
	float len;

	ExpandFloat24x3ToFloat4(temp, src);
	len = sqrtf(temp[0] * temp[0] + temp[1] * temp[1] + temp[2] * temp[2]);
	if (len != 0.0f)
		len = 1.0f / len;
	dest[0] = temp[0] * len;
	dest[1] = temp[1] * len;
	dest[2] = temp[2] * len;
	dest[3] = 0.0f;
}

/* These extend the sign at the 8th or 16th bit to the other bits. */

static INLINE uint32_t SignExtend8ToU32(uint32_t value)
{
	return (uint32_t)(int8_t)(value & 0xFF);
}

static INLINE int32_t SignExtend16ToS32(uint32_t value)
{
	return (int16_t)(value & 0xFFFF);
}

static INLINE uint32_t SignExtend16ToU32(uint32_t value)
{
	return (uint32_t)SignExtend16ToS32(value);
}
