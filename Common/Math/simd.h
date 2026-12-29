/* Copyright (c) 2026- PPSSPP Project.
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

/* Four floats at once, with SSE2, NEON, LSX or without any, and four integers. What reads or writes eight bits a lane may touch eight bytes. */

#include <math.h>
#include <retro_inline.h>

#include "ppsspp_config.h"

#include "Common/CommonTypes.h"
#include "Common/Math/SIMDHeaders.h"

#if PPSSPP_ARCH(SSE2)

typedef __m128 v4f;

static INLINE v4f v4f_zero(void) { return _mm_setzero_ps(); }
static INLINE v4f v4f_splat(float x) { return _mm_set1_ps(x); }
static INLINE v4f v4f_set(float x, float y, float z, float w) { return _mm_setr_ps(x, y, z, w); }
static INLINE v4f v4f_load(const float *src) { return _mm_loadu_ps(src); }
static INLINE void v4f_store(float *dst, v4f v) { _mm_storeu_ps(dst, v); }
static INLINE v4f v4f_add(v4f a, v4f b) { return _mm_add_ps(a, b); }
static INLINE v4f v4f_mul(v4f a, v4f b) { return _mm_mul_ps(a, b); }
static INLINE float v4f_lane3(v4f v) { return _mm_cvtss_f32(_mm_shuffle_ps(v, v, _MM_SHUFFLE(3, 3, 3, 3))); }
#define v4f_mul_lane(a, b, lane) _mm_mul_ps(a, _mm_shuffle_ps(b, b, _MM_SHUFFLE(lane, lane, lane, lane)))

static INLINE void v4f_store3(float *dst, v4f v)
{
	_mm_storel_epi64((__m128i *)dst, _mm_castps_si128(v));
	_mm_store_ss(dst + 2, _mm_shuffle_ps(v, v, _MM_SHUFFLE(2, 2, 2, 2)));
}

static INLINE v4f v4f_from_u8(const u8 *src)
{
	const __m128i zero = _mm_setzero_si128();
	s32 bits;

	memcpy(&bits, src, sizeof(bits));
	return _mm_cvtepi32_ps(_mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128(bits), zero), zero));
}

static INLINE v4f v4f_from_s8(const s8 *src)
{
	__m128i v;
	s32 bits;

	memcpy(&bits, src, sizeof(bits));
	v = _mm_cvtsi32_si128(bits);
	v = _mm_unpacklo_epi8(v, v);
	return _mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(v, v), 24));
}

static INLINE v4f v4f_from_s16(const s16 *src)
{
	const __m128i v = _mm_loadl_epi64((const __m128i *)src);
	return _mm_cvtepi32_ps(_mm_srai_epi32(_mm_unpacklo_epi16(v, v), 16));
}

/* Truncates, and stays within 0 and 255. */
static INLINE void v4f_to_u8(u8 *dst, v4f v)
{
	const __m128i zero = _mm_setzero_si128();
	const s32 bits     = _mm_cvtsi128_si32(_mm_packus_epi16(_mm_packs_epi32(_mm_cvttps_epi32(v), zero), zero));

	memcpy(dst, &bits, sizeof(bits));
}

/* Something finite instead of infinity and NaN, not the same everywhere */
static INLINE v4f v4f_finite(v4f v) { return clean_nan_inf_sse(v); }

/* Four floats that the GE has as 24 bits each */
static INLINE v4f v4f_from_f24(const u32 *src) { return _mm_castsi128_ps(_mm_slli_epi32(_mm_loadu_si128((const __m128i *)src), 8)); }
static INLINE v4f v4f_sub(v4f a, v4f b) { return _mm_sub_ps(a, b); }
static INLINE v4f v4f_min(v4f a, v4f b) { return _mm_min_ps(a, b); }
static INLINE v4f v4f_max(v4f a, v4f b) { return _mm_max_ps(a, b); }
static INLINE v4f v4f_recip(v4f v) { return _mm_div_ps(_mm_set1_ps(1.0f), v); }
/* Only the first 11 bits or so are right. */
static INLINE v4f v4f_recip_approx(v4f v) { return _mm_rcp_ps(v); }
#define v4f_lane(v, i) _mm_cvtss_f32(_mm_shuffle_ps(v, v, _MM_SHUFFLE(i, i, i, i)))
#define v4f_splat_lane(v, i) _mm_shuffle_ps(v, v, _MM_SHUFFLE(i, i, i, i))
/* x, x, y, y */
static INLINE v4f v4f_xxyy(v4f v) { return _mm_shuffle_ps(v, v, _MM_SHUFFLE(1, 1, 0, 0)); }

/* The first three lanes of one, and the last of another */
static INLINE v4f v4f_with_lane3(v4f v, v4f last)
{
	const __m128 mask = _mm_castsi128_ps(_mm_setr_epi32(-1, -1, -1, 0));
	return _mm_or_ps(_mm_and_ps(mask, v), _mm_andnot_ps(mask, last));
}

static INLINE void v4f_transpose(v4f *a, v4f *b, v4f *c, v4f *d)
{
	const __m128 ab0 = _mm_unpacklo_ps(*a, *b);
	const __m128 cd0 = _mm_unpacklo_ps(*c, *d);
	const __m128 ab2 = _mm_unpackhi_ps(*a, *b);
	const __m128 cd2 = _mm_unpackhi_ps(*c, *d);

	*a = _mm_movelh_ps(ab0, cd0);
	*b = _mm_movehl_ps(cd0, ab0);
	*c = _mm_movelh_ps(ab2, cd2);
	*d = _mm_movehl_ps(cd2, ab2);
}

#elif PPSSPP_ARCH(ARM_NEON)

typedef float32x4_t v4f;

static INLINE v4f v4f_zero(void) { return vdupq_n_f32(0.0f); }
static INLINE v4f v4f_splat(float x) { return vdupq_n_f32(x); }
static INLINE v4f v4f_load(const float *src) { return vld1q_f32(src); }
static INLINE void v4f_store(float *dst, v4f v) { vst1q_f32(dst, v); }
static INLINE v4f v4f_add(v4f a, v4f b) { return vaddq_f32(a, b); }
static INLINE v4f v4f_mul(v4f a, v4f b) { return vmulq_f32(a, b); }
static INLINE float v4f_lane3(v4f v) { return vgetq_lane_f32(v, 3); }
#define v4f_mul_lane(a, b, lane) vmulq_n_f32(a, vgetq_lane_f32(b, lane))

static INLINE v4f v4f_set(float x, float y, float z, float w)
{
	float v[4];

	v[0] = x;
	v[1] = y;
	v[2] = z;
	v[3] = w;
	return vld1q_f32(v);
}

static INLINE void v4f_store3(float *dst, v4f v)
{
	vst1_f32(dst, vget_low_f32(v));
	vst1q_lane_f32(dst + 2, v, 2);
}

static INLINE v4f v4f_from_u8(const u8 *src) { return vcvtq_f32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vld1_u8(src))))); }
static INLINE v4f v4f_from_s8(const s8 *src) { return vcvtq_f32_s32(vmovl_s16(vget_low_s16(vmovl_s8(vld1_s8(src))))); }
static INLINE v4f v4f_from_s16(const s16 *src) { return vcvtq_f32_s32(vmovl_s16(vld1_s16(src))); }

static INLINE void v4f_to_u8(u8 *dst, v4f v)
{
	const uint16x4_t v16 = vqmovn_u32(vcvtq_u32_f32(v));
	const u32 bits       = vget_lane_u32(vreinterpret_u32_u8(vqmovn_u16(vcombine_u16(v16, v16))), 0);

	memcpy(dst, &bits, sizeof(bits));
}

static INLINE v4f v4f_finite(v4f v) { return clean_inf_and_nan_neon(v); }

static INLINE v4f v4f_from_f24(const u32 *src) { return vreinterpretq_f32_u32(vshlq_n_u32(vld1q_u32(src), 8)); }
static INLINE v4f v4f_sub(v4f a, v4f b) { return vsubq_f32(a, b); }
static INLINE v4f v4f_min(v4f a, v4f b) { return vminq_f32(a, b); }
static INLINE v4f v4f_max(v4f a, v4f b) { return vmaxq_f32(a, b); }
#define v4f_lane(v, i) vgetq_lane_f32(v, i)
#define v4f_splat_lane(v, i) vdupq_n_f32(vgetq_lane_f32(v, i))
static INLINE v4f v4f_with_lane3(v4f v, v4f last) { return vsetq_lane_f32(vgetq_lane_f32(last, 3), v, 3); }

static INLINE v4f v4f_recip_approx(v4f v)
{
	const float32x4_t recip = vrecpeq_f32(v);
	return vmulq_f32(vrecpsq_f32(v, recip), recip);
}

static INLINE v4f v4f_recip(v4f v)
{
	const float32x4_t recip = v4f_recip_approx(v);
	return vmulq_f32(vrecpsq_f32(v, recip), recip);
}

static INLINE v4f v4f_xxyy(v4f v)
{
	const float32x2x2_t pairs = vzip_f32(vget_low_f32(v), vget_low_f32(v));
	return vcombine_f32(pairs.val[0], pairs.val[1]);
}

static INLINE void v4f_transpose(v4f *a, v4f *b, v4f *c, v4f *d)
{
	const float32x4x2_t ac = vzipq_f32(*a, *c);
	const float32x4x2_t bd = vzipq_f32(*b, *d);
	const float32x4x2_t ab = vzipq_f32(ac.val[0], bd.val[0]);
	const float32x4x2_t cd = vzipq_f32(ac.val[1], bd.val[1]);

	*a = ab.val[0];
	*b = ab.val[1];
	*c = cd.val[0];
	*d = cd.val[1];
}

#elif PPSSPP_ARCH(LOONGARCH64_LSX)

typedef __m128 v4f;

static INLINE v4f v4f_zero(void) { return (v4f)__lsx_vreplgr2vr_w(0); }
static INLINE v4f v4f_splat(float x) { return __lsx_vreplfr2vr_s(x); }
static INLINE v4f v4f_load(const float *src) { return (v4f)__lsx_vld(src, 0); }
static INLINE void v4f_store(float *dst, v4f v) { __lsx_vst((__m128i)v, dst, 0); }
static INLINE v4f v4f_add(v4f a, v4f b) { return __lsx_vfadd_s(a, b); }
static INLINE v4f v4f_mul(v4f a, v4f b) { return __lsx_vfmul_s(a, b); }
#define v4f_mul_lane(a, b, lane) __lsx_vfmul_s(a, (__m128)__lsx_vreplvei_w((__m128i)(b), lane))

static INLINE v4f v4f_set(float x, float y, float z, float w)
{
	float v[4];

	v[0] = x;
	v[1] = y;
	v[2] = z;
	v[3] = w;
	return v4f_load(v);
}

static INLINE float v4f_lane3(v4f v)
{
	float f;

	__lsx_vstelm_w((__m128i)v, &f, 0, 3);
	return f;
}

static INLINE void v4f_store3(float *dst, v4f v)
{
	__lsx_vstelm_d((__m128i)v, dst, 0, 0);
	__lsx_vstelm_w((__m128i)v, dst, 8, 2);
}

static INLINE v4f v4f_from_u8(const u8 *src)
{
	return __lsx_vffint_s_w(__lsx_vsllwil_wu_hu(__lsx_vsllwil_hu_bu(__lsx_vldrepl_w(src, 0), 0), 0));
}

static INLINE v4f v4f_from_s8(const s8 *src)
{
	return __lsx_vffint_s_w(__lsx_vsllwil_w_h(__lsx_vsllwil_h_b(__lsx_vldrepl_w(src, 0), 0), 0));
}

static INLINE v4f v4f_from_s16(const s16 *src) { return __lsx_vffint_s_w(__lsx_vsllwil_w_h(__lsx_vldrepl_d(src, 0), 0)); }

static INLINE void v4f_to_u8(u8 *dst, v4f v)
{
	/* To signed ones first, or something negative becomes 255. */
	const __m128i v32 = __lsx_vftintrz_w_s(v);
	const __m128i v16 = __lsx_vssrani_h_w(v32, v32, 0);

	__lsx_vstelm_w(__lsx_vssrani_bu_h(v16, v16, 0), dst, 0, 0);
}

static INLINE v4f v4f_finite(v4f v) { return clean_nan_inf_lsx(v); }

static INLINE v4f v4f_from_f24(const u32 *src) { return (v4f)__lsx_vslli_w(__lsx_vld(src, 0), 8); }
static INLINE v4f v4f_sub(v4f a, v4f b) { return __lsx_vfsub_s(a, b); }
static INLINE v4f v4f_min(v4f a, v4f b) { return __lsx_vfmin_s(a, b); }
static INLINE v4f v4f_max(v4f a, v4f b) { return __lsx_vfmax_s(a, b); }
static INLINE v4f v4f_recip(v4f v) { return __lsx_vfrecip_s(v); }
static INLINE v4f v4f_recip_approx(v4f v) { return __lsx_vfrecip_s(v); }
#define v4f_splat_lane(v, i) (v4f)__lsx_vreplvei_w((__m128i)(v), i)
static INLINE v4f v4f_xxyy(v4f v) { return (v4f)__lsx_vilvl_w((__m128i)v, (__m128i)v); }
static INLINE v4f v4f_with_lane3(v4f v, v4f last) { return (v4f)__lsx_vinsgr2vr_w((__m128i)v, __lsx_vpickve2gr_w((__m128i)last, 3), 3); }

static INLINE float v4f_lane0(v4f v)
{
	float f;

	__lsx_vstelm_w((__m128i)v, &f, 0, 0);
	return f;
}
#define v4f_lane(v, i) v4f_lane0(v4f_splat_lane(v, i))

static INLINE void v4f_transpose(v4f *a, v4f *b, v4f *c, v4f *d)
{
	const __m128i ab0 = __lsx_vilvl_w((__m128i)*b, (__m128i)*a);
	const __m128i cd0 = __lsx_vilvl_w((__m128i)*d, (__m128i)*c);
	const __m128i ab2 = __lsx_vilvh_w((__m128i)*b, (__m128i)*a);
	const __m128i cd2 = __lsx_vilvh_w((__m128i)*d, (__m128i)*c);

	*a = (v4f)__lsx_vilvl_d(cd0, ab0);
	*b = (v4f)__lsx_vilvh_d(cd0, ab0);
	*c = (v4f)__lsx_vilvl_d(cd2, ab2);
	*d = (v4f)__lsx_vilvh_d(cd2, ab2);
}

#else

typedef struct v4f { float v[4]; } v4f;

static INLINE v4f v4f_set(float x, float y, float z, float w)
{
	v4f r;

	r.v[0] = x;
	r.v[1] = y;
	r.v[2] = z;
	r.v[3] = w;
	return r;
}

static INLINE v4f v4f_zero(void) { return v4f_set(0.0f, 0.0f, 0.0f, 0.0f); }
static INLINE v4f v4f_splat(float x) { return v4f_set(x, x, x, x); }
static INLINE v4f v4f_load(const float *src) { return v4f_set(src[0], src[1], src[2], src[3]); }
static INLINE void v4f_store(float *dst, v4f v) { memcpy(dst, v.v, sizeof(v.v)); }
static INLINE void v4f_store3(float *dst, v4f v) { memcpy(dst, v.v, 3 * sizeof(v.v[0])); }
static INLINE float v4f_lane3(v4f v) { return v.v[3]; }
static INLINE v4f v4f_from_u8(const u8 *src) { return v4f_set(src[0], src[1], src[2], src[3]); }
static INLINE v4f v4f_from_s8(const s8 *src) { return v4f_set(src[0], src[1], src[2], src[3]); }
static INLINE v4f v4f_from_s16(const s16 *src) { return v4f_set(src[0], src[1], src[2], src[3]); }
static INLINE v4f v4f_add(v4f a, v4f b) { return v4f_set(a.v[0] + b.v[0], a.v[1] + b.v[1], a.v[2] + b.v[2], a.v[3] + b.v[3]); }
static INLINE v4f v4f_mul(v4f a, v4f b) { return v4f_set(a.v[0] * b.v[0], a.v[1] * b.v[1], a.v[2] * b.v[2], a.v[3] * b.v[3]); }
#define v4f_mul_lane(a, b, lane) v4f_mul(a, v4f_splat((b).v[lane]))

static INLINE void v4f_to_u8(u8 *dst, v4f v)
{
	int i;

	for (i = 0; i < 4; i++)
		dst[i] = v.v[i] >= 255.0f ? 255 : v.v[i] > 0.0f ? (u8)v.v[i] : 0;
}

static INLINE v4f v4f_finite(v4f v)
{
	int i;

	for (i = 0; i < 4; i++)
		if (!(fabs(v.v[i]) <= FLT_MAX))
			v.v[i] = 0.0f;
	return v;
}

#define V4F_EACH(name, expr) static INLINE v4f name(v4f a, v4f b) \
{ \
	int i; \
	for (i = 0; i < 4; i++) \
		a.v[i] = expr; \
	return a; \
}
V4F_EACH(v4f_sub, a.v[i] - b.v[i])
V4F_EACH(v4f_min, a.v[i] < b.v[i] ? a.v[i] : b.v[i])
V4F_EACH(v4f_max, a.v[i] > b.v[i] ? a.v[i] : b.v[i])
#undef V4F_EACH

static INLINE v4f v4f_recip(v4f v) { return v4f_set(1.0f / v.v[0], 1.0f / v.v[1], 1.0f / v.v[2], 1.0f / v.v[3]); }
static INLINE v4f v4f_recip_approx(v4f v) { return v4f_recip(v); }
#define v4f_lane(a, i) ((a).v[i])
#define v4f_splat_lane(a, i) v4f_splat((a).v[i])
static INLINE v4f v4f_xxyy(v4f v) { return v4f_set(v.v[0], v.v[0], v.v[1], v.v[1]); }
static INLINE v4f v4f_with_lane3(v4f v, v4f last) { return v4f_set(v.v[0], v.v[1], v.v[2], last.v[3]); }

static INLINE v4f v4f_from_f24(const u32 *src)
{
	v4f r;
	u32 bits;
	int i;

	for (i = 0; i < 4; i++)
	{
		bits = src[i] << 8;
		memcpy(&r.v[i], &bits, sizeof(bits));
	}
	return r;
}

static INLINE void v4f_transpose(v4f *a, v4f *b, v4f *c, v4f *d)
{
	const v4f x = v4f_set(a->v[0], b->v[0], c->v[0], d->v[0]);
	const v4f y = v4f_set(a->v[1], b->v[1], c->v[1], d->v[1]);
	const v4f z = v4f_set(a->v[2], b->v[2], c->v[2], d->v[2]);
	const v4f w = v4f_set(a->v[3], b->v[3], c->v[3], d->v[3]);

	*a = x;
	*b = y;
	*c = z;
	*d = w;
}

#endif

static INLINE v4f v4f_scale(v4f v, float x) { return v4f_mul(v, v4f_splat(x)); }

/* A position by a 4x3 matrix. Reads one float past it. */
static INLINE v4f v4f_transform_43(v4f v, const float *m)
{
	const v4f xy = v4f_add(v4f_mul_lane(v4f_load(m), v, 0), v4f_mul_lane(v4f_load(m + 3), v, 1));

#if PPSSPP_ARCH(SSE2) || PPSSPP_ARCH(ARM_NEON)
	return v4f_add(xy, v4f_add(v4f_mul_lane(v4f_load(m + 6), v, 2), v4f_load(m + 9)));
#else
	return v4f_add(v4f_add(xy, v4f_mul_lane(v4f_load(m + 6), v, 2)), v4f_load(m + 9));
#endif
}

/* By a 4x4 matrix, to a position with w */
static INLINE v4f v4f_transform_44(v4f v, const float *m)
{
	const v4f xy = v4f_add(v4f_mul_lane(v4f_load(m), v, 0), v4f_mul_lane(v4f_load(m + 4), v, 1));
	return v4f_add(xy, v4f_add(v4f_mul_lane(v4f_load(m + 8), v, 2), v4f_load(m + 12)));
}

/* The same as v4f_transform_43() without what it adds, for a normal. */
static INLINE v4f v4f_transform_33(v4f v, const float *m)
{
	return v4f_add(v4f_add(v4f_mul_lane(v4f_load(m), v, 0), v4f_mul_lane(v4f_load(m + 3), v, 1)), v4f_mul_lane(v4f_load(m + 6), v, 2));
}

/* Four integers. v4s_mul16() needs one that is positive and both within 16 bits; v4s_lane() a constant lane. v4s_from_rgba()
 * takes eight bits a lane, the lowest first, and v4s_to_rgba() clamps to that. Comparisons give -1 where they're true.
 * v4s_signs() has a bit for each lane below 0, and v4s_highest() is the highest lane. */
#if PPSSPP_ARCH(SSE2)

typedef __m128i v4s;

static INLINE v4s v4s_splat(int x) { return _mm_set1_epi32(x); }
static INLINE v4s v4s_set(int x, int y, int z, int w) { return _mm_setr_epi32(x, y, z, w); }
static INLINE v4s v4s_load(const s32 *src) { return _mm_loadu_si128((const __m128i *)src); }
static INLINE void v4s_store(s32 *dst, v4s v) { _mm_storeu_si128((__m128i *)dst, v); }
static INLINE v4s v4s_add(v4s a, v4s b) { return _mm_add_epi32(a, b); }
static INLINE v4s v4s_sub(v4s a, v4s b) { return _mm_sub_epi32(a, b); }
static INLINE v4s v4s_mul16(v4s a, v4s b) { return _mm_madd_epi16(a, b); }
static INLINE v4s v4s_and(v4s a, v4s b) { return _mm_and_si128(a, b); }
static INLINE v4s v4s_or(v4s a, v4s b) { return _mm_or_si128(a, b); }
static INLINE v4s v4s_eq(v4s a, v4s b) { return _mm_cmpeq_epi32(a, b); }
static INLINE v4s v4s_gt(v4s a, v4s b) { return _mm_cmpgt_epi32(a, b); }
static INLINE int v4s_signs(v4s v) { return _mm_movemask_ps(_mm_castsi128_ps(v)); }
#define v4s_shr(v, n) _mm_srai_epi32(v, n)
#define v4s_shl(v, n) _mm_slli_epi32(v, n)
#define v4s_lane(v, i) _mm_cvtsi128_si32(_mm_shuffle_epi32(v, _MM_SHUFFLE(i, i, i, i)))
#define v4s_splat_lane(v, i) _mm_shuffle_epi32(v, _MM_SHUFFLE(i, i, i, i))

static INLINE v4s v4s_select(v4s mask, v4s a, v4s b) { return _mm_or_si128(_mm_and_si128(mask, a), _mm_andnot_si128(mask, b)); }
static INLINE v4s v4s_min(v4s a, v4s b) { return v4s_select(_mm_cmpgt_epi32(b, a), a, b); }
static INLINE v4s v4s_max(v4s a, v4s b) { return v4s_select(_mm_cmpgt_epi32(a, b), a, b); }

static INLINE int v4s_highest(v4s v)
{
	v = v4s_max(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(3, 2, 3, 2)));
	v = v4s_max(v, _mm_shuffle_epi32(v, _MM_SHUFFLE(1, 1, 1, 1)));
	return _mm_cvtsi128_si32(v);
}

static INLINE v4s v4s_from_rgba(u32 rgba)
{
	const __m128i zero = _mm_setzero_si128();
	return _mm_unpacklo_epi16(_mm_unpacklo_epi8(_mm_cvtsi32_si128((int)rgba), zero), zero);
}

static INLINE u32 v4s_to_rgba(v4s v)
{
	v = _mm_packs_epi32(v, v);
	return (u32)_mm_cvtsi128_si32(_mm_packus_epi16(v, v));
}

/* The first three lanes of one, and the last of another */
static INLINE v4s v4s_with_lane3(v4s v, v4s last) { return v4s_select(_mm_setr_epi32(-1, -1, -1, 0), v, last); }

#elif PPSSPP_ARCH(ARM_NEON)

typedef int32x4_t v4s;

static INLINE v4s v4s_splat(int x) { return vdupq_n_s32(x); }
static INLINE v4s v4s_load(const s32 *src) { return vld1q_s32(src); }
static INLINE void v4s_store(s32 *dst, v4s v) { vst1q_s32(dst, v); }
static INLINE v4s v4s_add(v4s a, v4s b) { return vaddq_s32(a, b); }
static INLINE v4s v4s_sub(v4s a, v4s b) { return vsubq_s32(a, b); }
static INLINE v4s v4s_mul16(v4s a, v4s b) { return vmulq_s32(a, b); }
static INLINE v4s v4s_and(v4s a, v4s b) { return vandq_s32(a, b); }
static INLINE v4s v4s_or(v4s a, v4s b) { return vorrq_s32(a, b); }
static INLINE v4s v4s_eq(v4s a, v4s b) { return vreinterpretq_s32_u32(vceqq_s32(a, b)); }
static INLINE v4s v4s_gt(v4s a, v4s b) { return vreinterpretq_s32_u32(vcgtq_s32(a, b)); }
static INLINE v4s v4s_min(v4s a, v4s b) { return vminq_s32(a, b); }
static INLINE v4s v4s_max(v4s a, v4s b) { return vmaxq_s32(a, b); }
#define v4s_shr(v, n) vshrq_n_s32(v, n)
#define v4s_shl(v, n) vshlq_n_s32(v, n)
#define v4s_lane(v, i) vgetq_lane_s32(v, i)
#define v4s_splat_lane(v, i) vdupq_n_s32(vgetq_lane_s32(v, i))

static INLINE v4s v4s_set(int x, int y, int z, int w)
{
	s32 v[4];

	v[0] = x;
	v[1] = y;
	v[2] = z;
	v[3] = w;
	return vld1q_s32(v);
}

static INLINE int v4s_signs(v4s v)
{
	const uint64x2_t pairs = vreinterpretq_u64_u32(vshrq_n_u32(vreinterpretq_u32_s32(v), 31));
	const u64 low          = vgetq_lane_u64(pairs, 0);
	const u64 high         = vgetq_lane_u64(pairs, 1);

	return (int)((low | (low >> 31) | ((high | (high >> 31)) << 2)) & 15);
}

static INLINE int v4s_highest(v4s v)
{
	int32x2_t highest = vpmax_s32(vget_low_s32(v), vget_high_s32(v));

	highest = vpmax_s32(highest, highest);
	return vget_lane_s32(highest, 0);
}

static INLINE v4s v4s_from_rgba(u32 rgba)
{
	return vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(vmovl_u8(vreinterpret_u8_u32(vdup_n_u32(rgba))))));
}

static INLINE u32 v4s_to_rgba(v4s v)
{
	const uint16x4_t v16 = vqmovun_s32(v);
	return vget_lane_u32(vreinterpret_u32_u8(vqmovn_u16(vcombine_u16(v16, v16))), 0);
}

static INLINE v4s v4s_with_lane3(v4s v, v4s last) { return vsetq_lane_s32(vgetq_lane_s32(last, 3), v, 3); }

#elif PPSSPP_ARCH(LOONGARCH64_LSX)

typedef __m128i v4s;

static INLINE v4s v4s_splat(int x) { return __lsx_vreplgr2vr_w(x); }
static INLINE v4s v4s_load(const s32 *src) { return __lsx_vld(src, 0); }
static INLINE void v4s_store(s32 *dst, v4s v) { __lsx_vst(v, dst, 0); }
static INLINE v4s v4s_add(v4s a, v4s b) { return __lsx_vadd_w(a, b); }
static INLINE v4s v4s_sub(v4s a, v4s b) { return __lsx_vsub_w(a, b); }
static INLINE v4s v4s_mul16(v4s a, v4s b) { return __lsx_vmul_w(a, b); }
static INLINE v4s v4s_and(v4s a, v4s b) { return __lsx_vand_v(a, b); }
static INLINE v4s v4s_or(v4s a, v4s b) { return __lsx_vor_v(a, b); }
static INLINE v4s v4s_eq(v4s a, v4s b) { return __lsx_vseq_w(a, b); }
static INLINE v4s v4s_gt(v4s a, v4s b) { return __lsx_vslt_w(b, a); }
static INLINE v4s v4s_min(v4s a, v4s b) { return __lsx_vmin_w(a, b); }
static INLINE v4s v4s_max(v4s a, v4s b) { return __lsx_vmax_w(a, b); }
static INLINE int v4s_signs(v4s v) { return __lsx_vpickve2gr_w(__lsx_vmskltz_w(v), 0); }
#define v4s_shr(v, n) __lsx_vsrai_w(v, n)
#define v4s_shl(v, n) __lsx_vslli_w(v, n)
#define v4s_lane(v, i) __lsx_vpickve2gr_w(v, i)
#define v4s_splat_lane(v, i) __lsx_vreplvei_w(v, i)

static INLINE v4s v4s_set(int x, int y, int z, int w)
{
	s32 v[4];

	v[0] = x;
	v[1] = y;
	v[2] = z;
	v[3] = w;
	return __lsx_vld(v, 0);
}

static INLINE int v4s_highest(v4s v)
{
	v = __lsx_vmax_w(v, __lsx_vreplvei_d(v, 1));
	v = __lsx_vmax_w(v, __lsx_vreplvei_w(v, 1));
	return __lsx_vpickve2gr_w(v, 0);
}

static INLINE v4s v4s_from_rgba(u32 rgba)
{
	return __lsx_vsllwil_wu_hu(__lsx_vsllwil_hu_bu(__lsx_vreplgr2vr_w((int)rgba), 0), 0);
}

static INLINE u32 v4s_to_rgba(v4s v)
{
	v = __lsx_vssrani_h_w(v, v, 0);
	return __lsx_vpickve2gr_wu(__lsx_vssrani_bu_h(v, v, 0), 0);
}

static INLINE v4s v4s_with_lane3(v4s v, v4s last) { return __lsx_vinsgr2vr_w(v, __lsx_vpickve2gr_w(last, 3), 3); }

#else

typedef struct v4s { s32 v[4]; } v4s;

static INLINE v4s v4s_set(int x, int y, int z, int w)
{
	v4s r;

	r.v[0] = x;
	r.v[1] = y;
	r.v[2] = z;
	r.v[3] = w;
	return r;
}

#define V4S_EACH(name, expr) static INLINE v4s name(v4s a, v4s b) \
{ \
	int i; \
	for (i = 0; i < 4; i++) \
		a.v[i] = expr; \
	return a; \
}
V4S_EACH(v4s_add, (s32)((u32)a.v[i] + (u32)b.v[i]))
V4S_EACH(v4s_sub, (s32)((u32)a.v[i] - (u32)b.v[i]))
V4S_EACH(v4s_mul16, a.v[i] * b.v[i])
V4S_EACH(v4s_and, a.v[i] & b.v[i])
V4S_EACH(v4s_or, a.v[i] | b.v[i])
V4S_EACH(v4s_eq, a.v[i] == b.v[i] ? -1 : 0)
V4S_EACH(v4s_gt, a.v[i] > b.v[i] ? -1 : 0)
V4S_EACH(v4s_min, a.v[i] < b.v[i] ? a.v[i] : b.v[i])
V4S_EACH(v4s_max, a.v[i] > b.v[i] ? a.v[i] : b.v[i])
#undef V4S_EACH

static INLINE v4s v4s_splat(int x) { return v4s_set(x, x, x, x); }
static INLINE v4s v4s_load(const s32 *src) { return v4s_set(src[0], src[1], src[2], src[3]); }
static INLINE void v4s_store(s32 *dst, v4s v) { memcpy(dst, v.v, sizeof(v.v)); }
static INLINE v4s v4s_shr(v4s v, int n) { return v4s_set(v.v[0] >> n, v.v[1] >> n, v.v[2] >> n, v.v[3] >> n); }
static INLINE v4s v4s_shl(v4s v, int n) { return v4s_set(v.v[0] * (1 << n), v.v[1] * (1 << n), v.v[2] * (1 << n), v.v[3] * (1 << n)); }
static INLINE int v4s_signs(v4s v) { return (v.v[0] < 0) | (v.v[1] < 0) << 1 | (v.v[2] < 0) << 2 | (v.v[3] < 0) << 3; }
#define v4s_lane(a, i) ((a).v[i])
#define v4s_splat_lane(a, i) v4s_splat((a).v[i])

static INLINE int v4s_highest(v4s v)
{
	const int a = v.v[0] > v.v[1] ? v.v[0] : v.v[1];
	const int b = v.v[2] > v.v[3] ? v.v[2] : v.v[3];
	return a > b ? a : b;
}

static INLINE v4s v4s_from_rgba(u32 rgba)
{
	return v4s_set(rgba & 0xFF, (rgba >> 8) & 0xFF, (rgba >> 16) & 0xFF, rgba >> 24);
}

static INLINE u32 v4s_to_rgba(v4s v)
{
	v = v4s_max(v4s_min(v, v4s_splat(255)), v4s_splat(0));
	return (u32)v.v[0] | ((u32)v.v[1] << 8) | ((u32)v.v[2] << 16) | ((u32)v.v[3] << 24);
}

static INLINE v4s v4s_with_lane3(v4s v, v4s last)
{
	v.v[3] = last.v[3];
	return v;
}

#endif

/* Divided by 1 << n, towards zero as in C */
#define v4s_div_pow2(v, n) v4s_shr(v4s_add(v, v4s_and(v4s_shr(v, 31), v4s_splat((1 << (n)) - 1))), n)

/* Between floats and integers: truncated the one way. v4f_and() keeps the lanes whose bits are set. */
#if PPSSPP_ARCH(SSE2)

static INLINE v4s v4s_from_v4f(v4f v) { return _mm_cvttps_epi32(v); }
static INLINE v4f v4f_from_v4s(v4s v) { return _mm_cvtepi32_ps(v); }
static INLINE v4s v4f_ge(v4f a, v4f b) { return _mm_castps_si128(_mm_cmpge_ps(a, b)); }
static INLINE v4s v4f_lt(v4f a, v4f b) { return _mm_castps_si128(_mm_cmplt_ps(a, b)); }
static INLINE v4f v4f_and(v4f v, v4s mask) { return _mm_and_ps(v, _mm_castsi128_ps(mask)); }
static INLINE int v4f_signs(v4f v) { return _mm_movemask_ps(v); }

/* 0 to 1 as eight bits a lane, clamped, and to the nearest */
static INLINE u32 v4f_to_rgba(v4f v)
{
	return v4s_to_rgba(_mm_cvtps_epi32(_mm_mul_ps(v, _mm_set1_ps(255.0f))));
}

#elif PPSSPP_ARCH(ARM_NEON)

static INLINE v4s v4s_from_v4f(v4f v) { return vcvtq_s32_f32(v); }
static INLINE v4f v4f_from_v4s(v4s v) { return vcvtq_f32_s32(v); }
static INLINE v4s v4f_ge(v4f a, v4f b) { return vreinterpretq_s32_u32(vcgeq_f32(a, b)); }
static INLINE v4s v4f_lt(v4f a, v4f b) { return vreinterpretq_s32_u32(vcltq_f32(a, b)); }
static INLINE v4f v4f_and(v4f v, v4s mask) { return vreinterpretq_f32_s32(vandq_s32(vreinterpretq_s32_f32(v), mask)); }
static INLINE int v4f_signs(v4f v) { return v4s_signs(vreinterpretq_s32_f32(v)); }

static INLINE u32 v4f_to_rgba(v4f v)
{
	v = vmulq_f32(v, vdupq_n_f32(255.0f));
#if PPSSPP_ARCH(ARM64_NEON)
	return v4s_to_rgba(vcvtnq_s32_f32(v));
#else
	return v4s_to_rgba(vcvtq_s32_f32(vaddq_f32(v, vdupq_n_f32(0.5f))));
#endif
}

#elif PPSSPP_ARCH(LOONGARCH64_LSX)

static INLINE v4s v4s_from_v4f(v4f v) { return __lsx_vftintrz_w_s(v); }
static INLINE v4f v4f_from_v4s(v4s v) { return __lsx_vffint_s_w(v); }
static INLINE v4s v4f_ge(v4f a, v4f b) { return __lsx_vfcmp_cle_s(b, a); }
static INLINE v4s v4f_lt(v4f a, v4f b) { return __lsx_vfcmp_clt_s(a, b); }
static INLINE v4f v4f_and(v4f v, v4s mask) { return (v4f)__lsx_vand_v((__m128i)v, mask); }
static INLINE int v4f_signs(v4f v) { return v4s_signs((__m128i)v); }
static INLINE u32 v4f_to_rgba(v4f v) { return v4s_to_rgba(__lsx_vftintrne_w_s(__lsx_vfmul_s(v, __lsx_vreplfr2vr_s(255.0f)))); }

#else

static INLINE v4f v4f_from_v4s(v4s v) { return v4f_set((float)v.v[0], (float)v.v[1], (float)v.v[2], (float)v.v[3]); }
static INLINE v4s v4f_ge(v4f a, v4f b) { return v4s_set(-(a.v[0] >= b.v[0]), -(a.v[1] >= b.v[1]), -(a.v[2] >= b.v[2]), -(a.v[3] >= b.v[3])); }
static INLINE v4s v4f_lt(v4f a, v4f b) { return v4s_set(-(a.v[0] < b.v[0]), -(a.v[1] < b.v[1]), -(a.v[2] < b.v[2]), -(a.v[3] < b.v[3])); }

static INLINE v4s v4s_from_v4f(v4f v)
{
	v4s r;
	int i;

	for (i = 0; i < 4; i++)
		r.v[i] = v.v[i] >= -2147483648.0f && v.v[i] < 2147483648.0f ? (s32)v.v[i] : -0x7FFFFFFF - 1;
	return r;
}

static INLINE v4f v4f_and(v4f v, v4s mask)
{
	v4s bits;

	memcpy(&bits, &v, sizeof(bits));
	bits = v4s_and(bits, mask);
	memcpy(&v, &bits, sizeof(v));
	return v;
}

static INLINE int v4f_signs(v4f v)
{
	v4s bits;

	memcpy(&bits, &v, sizeof(bits));
	return v4s_signs(bits);
}

static INLINE u32 v4f_to_rgba(v4f v)
{
	v4s bytes;
	int i;

	for (i = 0; i < 4; i++)
		bytes.v[i] = !(v.v[i] > 0.0f) ? 0 : v.v[i] >= 1.0f ? 255 : (s32)(v.v[i] * 255.0f + 0.5f);
	return v4s_to_rgba(bytes);
}

#endif

/* Eight bits a lane as 0 to 1 */
static INLINE v4f v4f_from_rgba(u32 rgba) { return v4f_mul(v4f_from_v4s(v4s_from_rgba(rgba)), v4f_splat(1.0f / 255.0f)); }
