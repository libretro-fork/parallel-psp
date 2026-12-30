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

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "ppsspp_config.h"

#include "Common/Data/Convert/ColorConv.h"
#include "Common/LogC.h"
#include "Common/Math/simd.h"
#include "Core/HDRemaster.h"
#include "Core/Util/AudioFormat.h" /* for clamp_u8 */
#include "GPU/Common/VertexDecoderCommon.h"
#include "GPU/Common/VertexDecoderHandwritten.h"
#include "GPU/GPUState.h"
#include "GPU/ge_constants.h"

static const u8 tcsize[4] = { 0, 2, 4, 8 }, tcalign[4] = { 0, 1, 2, 4 };
static const u8 colsize[8] = { 0, 0, 0, 0, 2, 2, 2, 4 }, colalign[8] = { 0, 0, 0, 0, 2, 2, 2, 4 };
static const u8 nrmsize[4] = { 0, 3, 6, 12 }, nrmalign[4] = { 0, 1, 2, 4 };
static const u8 possize[4] = { 3, 3, 6, 12 }, posalign[4] = { 1, 1, 2, 4 };
static const u8 wtsize[4] = { 0, 1, 2, 4 }, wtalign[4] = { 0, 1, 2, 4 };

/* This array might only be used when non-jitted - when jitted, the matrix is kept in registers whenever possible.
 * Twelve floats, and four more: Vec3ByMatrix43 loads four at a time, the last load from [9]. */
static MEM_ALIGNED16(float, skinMatrix[16]);

/* What vertex_decoder_decode() got for its steps. */
static const UVScale *step_uv;

static INLINE int align_to(int n, int align)
{
	return (n + (align - 1)) & ~(align - 1);
}

static int dec_fmt_size(u8 fmt)
{
	switch (fmt)
	{
	case DEC_NONE: return 0;
	case DEC_FLOAT_1: return 4;
	case DEC_FLOAT_2: return 8;
	case DEC_FLOAT_3: return 12;
	case DEC_FLOAT_4: return 16;
	case DEC_S8_3: return 4;
	case DEC_S16_3: return 8;
	case DEC_U8_1: return 4;
	case DEC_U8_2: return 4;
	case DEC_U8_3: return 4;
	case DEC_U8_4: return 4;
	case DEC_U16_1: return 4;
	case DEC_U16_2: return 4;
	case DEC_U16_3: return 8;
	case DEC_U16_4: return 8;
	default:
		return 0;
	}
}

static void dec_vtx_format_compute_id(DecVtxFormat *fmt)
{
	fmt->id = fmt->w0fmt | (fmt->w1fmt << 4) | (fmt->uvfmt << 8) | (fmt->c0fmt << 12) | (fmt->c1fmt << 16) | (fmt->nrmfmt << 20);
}

void dec_vtx_format_from_id(DecVtxFormat *fmt, u32 id)
{
	fmt->id = id;
	fmt->w0fmt = id & 0xF;
	fmt->w1fmt = (id >> 4) & 0xF;
	fmt->uvfmt = (id >> 8) & 0xF;
	fmt->c0fmt = (id >> 12) & 0xF;
	fmt->c1fmt = (id >> 16) & 0xF;
	fmt->nrmfmt = (id >> 20) & 0xF;
	fmt->w0off = 0;
	fmt->w1off = fmt->w0off + dec_fmt_size(fmt->w0fmt);
	fmt->uvoff = fmt->w1off + dec_fmt_size(fmt->w1fmt);
	fmt->c0off = fmt->uvoff + dec_fmt_size(fmt->uvfmt);
	fmt->c1off = fmt->c0off + dec_fmt_size(fmt->c0fmt);
	fmt->nrmoff = fmt->c1off + dec_fmt_size(fmt->c1fmt);
	fmt->posoff = fmt->nrmoff + dec_fmt_size(fmt->nrmfmt);
	fmt->stride = fmt->posoff + dec_fmt_size(DEC_FLOAT_3);
}

/* The smallest and largest of count indices. Every indexed draw scans its indices for these,
 * so the 8 and 16-bit ones go eight or sixteen at a time. */
static void index_bounds16(const u16 *ind16, int count, u16 *lower, u16 *upper)
{
	int i = 0;
	u16 upperBound = 0;
	u16 lowerBound = 0xFFFF;

#if PPSSPP_ARCH(SSE2)
	if (count >= 16)
	{
		/* SSE2 only compares signed words: flip the top bit to order unsigned ones that way. */
		const __m128i bias = _mm_set1_epi16((short)0x8000);
		__m128i mn0 = _mm_set1_epi16(0x7FFF), mn1 = mn0;
		__m128i mx0 = bias, mx1 = bias;
		__m128i mn, mx;

		for (; i + 16 <= count; i += 16)
		{
			const __m128i a = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(ind16 + i)), bias);
			const __m128i b = _mm_xor_si128(_mm_loadu_si128((const __m128i *)(ind16 + i + 8)), bias);

			mn0 = _mm_min_epi16(mn0, a);
			mx0 = _mm_max_epi16(mx0, a);
			mn1 = _mm_min_epi16(mn1, b);
			mx1 = _mm_max_epi16(mx1, b);
		}
		mn = _mm_min_epi16(mn0, mn1);
		mx = _mm_max_epi16(mx0, mx1);
		mn = _mm_min_epi16(mn, _mm_shuffle_epi32(mn, _MM_SHUFFLE(1, 0, 3, 2)));
		mx = _mm_max_epi16(mx, _mm_shuffle_epi32(mx, _MM_SHUFFLE(1, 0, 3, 2)));
		mn = _mm_min_epi16(mn, _mm_shuffle_epi32(mn, _MM_SHUFFLE(2, 3, 0, 1)));
		mx = _mm_max_epi16(mx, _mm_shuffle_epi32(mx, _MM_SHUFFLE(2, 3, 0, 1)));
		mn = _mm_min_epi16(mn, _mm_srli_epi32(mn, 16));
		mx = _mm_max_epi16(mx, _mm_srli_epi32(mx, 16));
		lowerBound = (u16)(_mm_cvtsi128_si32(mn) ^ 0x8000);
		upperBound = (u16)(_mm_cvtsi128_si32(mx) ^ 0x8000);
	}
#elif PPSSPP_ARCH(ARM_NEON)
	if (count >= 16)
	{
		uint16x8_t mn0 = vdupq_n_u16(0xFFFF), mn1 = mn0;
		uint16x8_t mx0 = vdupq_n_u16(0), mx1 = mx0;
		uint16x8_t mn, mx;

		for (; i + 16 <= count; i += 16)
		{
			const uint16x8_t a = vld1q_u16((const u16 *)(ind16 + i));
			const uint16x8_t b = vld1q_u16((const u16 *)(ind16 + i + 8));

			mn0 = vminq_u16(mn0, a);
			mx0 = vmaxq_u16(mx0, a);
			mn1 = vminq_u16(mn1, b);
			mx1 = vmaxq_u16(mx1, b);
		}
		mn = vminq_u16(mn0, mn1);
		mx = vmaxq_u16(mx0, mx1);
#if PPSSPP_ARCH(ARM64_NEON)
		lowerBound = vminvq_u16(mn);
		upperBound = vmaxvq_u16(mx);
#else
		{
			uint16x4_t mn4 = vpmin_u16(vget_low_u16(mn), vget_high_u16(mn));
			uint16x4_t mx4 = vpmax_u16(vget_low_u16(mx), vget_high_u16(mx));

			mn4 = vpmin_u16(mn4, mn4);
			mx4 = vpmax_u16(mx4, mx4);
			mn4 = vpmin_u16(mn4, mn4);
			mx4 = vpmax_u16(mx4, mx4);
			lowerBound = vget_lane_u16(mn4, 0);
			upperBound = vget_lane_u16(mx4, 0);
		}
#endif
	}
#endif
	for (; i < count; i++)
	{
		const u16 value = ind16[i];

		if (value > upperBound)
			upperBound = value;
		if (value < lowerBound)
			lowerBound = value;
	}
	*lower = lowerBound;
	*upper = upperBound;
}

static void index_bounds8(const u8 *ind8, int count, u16 *lower, u16 *upper)
{
	int i = 0;
	u8 upperBound = 0;
	u8 lowerBound = 0xFF;

#if PPSSPP_ARCH(SSE2)
	if (count >= 16)
	{
		__m128i mn = _mm_set1_epi8((char)0xFF);
		__m128i mx = _mm_setzero_si128();

		for (; i + 16 <= count; i += 16)
		{
			const __m128i a = _mm_loadu_si128((const __m128i *)(ind8 + i));

			mn = _mm_min_epu8(mn, a);
			mx = _mm_max_epu8(mx, a);
		}
		mn = _mm_min_epu8(mn, _mm_shuffle_epi32(mn, _MM_SHUFFLE(1, 0, 3, 2)));
		mx = _mm_max_epu8(mx, _mm_shuffle_epi32(mx, _MM_SHUFFLE(1, 0, 3, 2)));
		mn = _mm_min_epu8(mn, _mm_shuffle_epi32(mn, _MM_SHUFFLE(2, 3, 0, 1)));
		mx = _mm_max_epu8(mx, _mm_shuffle_epi32(mx, _MM_SHUFFLE(2, 3, 0, 1)));
		mn = _mm_min_epu8(mn, _mm_srli_epi32(mn, 16));
		mx = _mm_max_epu8(mx, _mm_srli_epi32(mx, 16));
		mn = _mm_min_epu8(mn, _mm_srli_epi16(mn, 8));
		mx = _mm_max_epu8(mx, _mm_srli_epi16(mx, 8));
		lowerBound = (u8)_mm_cvtsi128_si32(mn);
		upperBound = (u8)_mm_cvtsi128_si32(mx);
	}
#elif PPSSPP_ARCH(ARM_NEON)
	if (count >= 16)
	{
		uint8x16_t mn = vdupq_n_u8(0xFF);
		uint8x16_t mx = vdupq_n_u8(0);
#if !PPSSPP_ARCH(ARM64_NEON)
		uint8x8_t mn8, mx8;
#endif

		for (; i + 16 <= count; i += 16)
		{
			const uint8x16_t a = vld1q_u8(ind8 + i);

			mn = vminq_u8(mn, a);
			mx = vmaxq_u8(mx, a);
		}
#if PPSSPP_ARCH(ARM64_NEON)
		lowerBound = vminvq_u8(mn);
		upperBound = vmaxvq_u8(mx);
#else
		mn8 = vpmin_u8(vget_low_u8(mn), vget_high_u8(mn));
		mx8 = vpmax_u8(vget_low_u8(mx), vget_high_u8(mx));
		mn8 = vpmin_u8(mn8, mn8);
		mx8 = vpmax_u8(mx8, mx8);
		mn8 = vpmin_u8(mn8, mn8);
		mx8 = vpmax_u8(mx8, mx8);
		mn8 = vpmin_u8(mn8, mn8);
		mx8 = vpmax_u8(mx8, mx8);
		lowerBound = vget_lane_u8(mn8, 0);
		upperBound = vget_lane_u8(mx8, 0);
#endif
	}
#endif
	for (; i < count; i++)
	{
		const u8 value = ind8[i];

		if (value > upperBound)
			upperBound = value;
		if (value < lowerBound)
			lowerBound = value;
	}
	*lower = lowerBound;
	*upper = upperBound;
}

void GetIndexBounds(const void *inds, int count, u32 vertType, u16 *indexLowerBound, u16 *indexUpperBound)
{
	u32 idx = vertType & GE_VTYPE_IDX_MASK;

	if (idx == GE_VTYPE_IDX_16BIT)
		index_bounds16((const u16 *)inds, count, indexLowerBound, indexUpperBound);
	else if (idx == GE_VTYPE_IDX_8BIT)
		index_bounds8((const u8 *)inds, count, indexLowerBound, indexUpperBound);
	else if (idx == GE_VTYPE_IDX_32BIT)
	{
		int lowerBound = 0x7FFFFFFF;
		int upperBound = 0;
		bool oob = false;
		const u32 *ind32 = (const u32 *)inds;
		int i;

		for (i = 0; i < count; i++)
		{
			/* The PSP ignores the upper 16 bits, so only the low ones count. */
			const u16 value = (u16)ind32[i];

			/* Games setting the upper bits should be rare, so report them. */
			if (ind32[i] != value)
				oob = true;
			if (value > upperBound)
				upperBound = value;
			if (value < lowerBound)
				lowerBound = value;
		}
		*indexLowerBound = (u16)lowerBound;
		*indexUpperBound = (u16)upperBound;
		if (oob)
		{
			static bool reported;
			if (!reported)
				ERROR_LOG(LOG_G3D, "GetIndexBounds: Index outside 16-bit range");
			reported = true;
		}
	}
	else
	{
		*indexLowerBound = 0;
		if (count > 0)
			*indexUpperBound = count - 1;
		else
			*indexUpperBound = 0;
	}
}

static void compute_skin_matrix(const float *weights, const int count)
{
	v4f rows[3];
	int i, j;

	for (i = 0; i < 3; i++)
		rows[i] = v4f_zero();
	for (j = 0; j < count; j++)
	{
		const float *bone = &gstate.boneMatrix[j * 12];

		if (weights[j] == 0.0f)
			continue;
		for (i = 0; i < 3; i++)
			rows[i] = v4f_add(rows[i], v4f_scale(v4f_load(bone + 4 * i), weights[j]));
	}
	for (i = 0; i < 3; i++)
		v4f_store(skinMatrix + 4 * i, rows[i]);
}

static INLINE void grow_bounds(u16 *min, u16 *max, u16 value)
{
	if (value < *min)
		*min = value;
	if (value > *max)
		*max = value;
}

/* v and out must be different memory. */
static INLINE void transform_position(float *out, v4f v, const float *m)
{
	v4f_store3(out, v4f_transform_43(v, m));
}

static INLINE void transform_normal(float *out, v4f v, const float *m)
{
	v4f_store3(out, v4f_transform_33(v, m));
}

void Step_WeightsU8Skin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	const u8 *wdata = (const u8 *)(ptr);
	float weights[8];
	const int nweights = dec->nweights;
	int j;

	for (j = 0; j < nweights; j++)
		weights[j] = wdata[j] * (1.0f / 128.0f);
	compute_skin_matrix(weights, nweights);
}

void Step_WeightsU16Skin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	const u16 *wdata = (const u16 *)(ptr);
	float weights[8];
	const int nweights = dec->nweights;
	int j;

	for (j = 0; j < nweights; j++)
		weights[j] = wdata[j] * (1.0f / 32768.0f);
	compute_skin_matrix(weights, nweights);
}

void Step_WeightsFloatSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	const float *wdata = (const float *)(ptr);

	compute_skin_matrix(wdata, dec->nweights);
}

void Step_TcU8ToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	/* u32 to write two bytes of zeroes for free. */
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const u8 *uvdata = (const u8 *)(ptr + dec->tcoff);

	uv[0] = uvdata[0] * (1.0f / 128.0f);
	uv[1] = uvdata[1] * (1.0f / 128.0f);
}

void Step_TcU16ToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const u16 *uvdata = (const u16 *)(ptr + dec->tcoff);

	uv[0] = uvdata[0] * (1.0f / 32768.0f);
	uv[1] = uvdata[1] * (1.0f / 32768.0f);
}

void Step_TcU16DoubleToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const u16 *uvdata = (const u16 *)(ptr + dec->tcoff);

	uv[0] = uvdata[0] * (1.0f / 16384.0f);
	uv[1] = uvdata[1] * (1.0f / 16384.0f);
}

void Step_TcU16ThroughToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const u16 *uvdata = (const u16 *)(ptr + dec->tcoff);

	uv[0] = uvdata[0];
	uv[1] = uvdata[1];

	grow_bounds(&gstate_c.vertBounds.minU, &gstate_c.vertBounds.maxU, (u16)uvdata[0]);
	grow_bounds(&gstate_c.vertBounds.minV, &gstate_c.vertBounds.maxV, (u16)uvdata[1]);
}

void Step_TcU16ThroughDoubleToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const u16 *uvdata = (const u16 *)(ptr + dec->tcoff);

	uv[0] = uvdata[0] * 2;
	uv[1] = uvdata[1] * 2;
}

void Step_TcFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const float *uvdata = (const float *)(ptr + dec->tcoff);

	uv[0] = uvdata[0];
	uv[1] = uvdata[1];
}

void Step_TcFloatThrough(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const float *uvdata = (const float *)(ptr + dec->tcoff);

	uv[0] = uvdata[0];
	uv[1] = uvdata[1];

	grow_bounds(&gstate_c.vertBounds.minU, &gstate_c.vertBounds.maxU, (u16)uvdata[0]);
	grow_bounds(&gstate_c.vertBounds.minV, &gstate_c.vertBounds.maxV, (u16)uvdata[1]);
}

/* The arm64 JIT and the NEON handwritten decoders fuse the UV prescale (FMLA), the x86 ones don't
 * (MULPS + ADDPS). Spell out which one happens here instead of leaving it to the compiler's
 * contraction setting: clang contracts this by default and MSVC doesn't, so relying on it makes the
 * steps disagree with the JIT on Windows on ARM only. */
static INLINE float PrescaleUV(float value, float scale, float offset)
{
#if PPSSPP_ARCH(ARM64_NEON) || PPSSPP_ARCH(RISCV64) || PPSSPP_ARCH(LOONGARCH64)
	/* The riscv64 and loongarch64 JITs fuse this too - and on those the compiler would contract
	 * the plain expression below into an FMA anyway, so say so rather than leaving it to chance. */
	return fmaf(value, scale, offset);
#else
	/* Safe as long as x86 stays on the SSE2 baseline, which has nothing to contract into. A build
	 * targeting FMA would need this spelled out too, the other way around from the arm64 one. */
	return value * scale + offset;
#endif
}

void Step_TcU8Prescale(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const u8 *uvdata = (const u8 *)(ptr + dec->tcoff);

	uv[0] = PrescaleUV((float)uvdata[0] * (1.f / 128.f), step_uv->uScale, step_uv->uOff);
	uv[1] = PrescaleUV((float)uvdata[1] * (1.f / 128.f), step_uv->vScale, step_uv->vOff);
}

void Step_TcU16Prescale(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const u16 *uvdata = (const u16 *)(ptr + dec->tcoff);

	uv[0] = PrescaleUV((float)uvdata[0] * (1.f / 32768.f), step_uv->uScale, step_uv->uOff);
	uv[1] = PrescaleUV((float)uvdata[1] * (1.f / 32768.f), step_uv->vScale, step_uv->vOff);
}

void Step_TcU16DoublePrescale(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const u16 *uvdata = (const u16 *)(ptr + dec->tcoff);

	uv[0] = PrescaleUV((float)uvdata[0] * (1.f / 16384.f), step_uv->uScale, step_uv->uOff);
	uv[1] = PrescaleUV((float)uvdata[1] * (1.f / 16384.f), step_uv->vScale, step_uv->vOff);
}

void Step_TcFloatPrescale(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *uv = (float *)(decoded + dec->decFmt.uvoff);
	const float *uvdata = (const float *)(ptr + dec->tcoff);

	uv[0] = PrescaleUV(uvdata[0], step_uv->uScale, step_uv->uOff);
	uv[1] = PrescaleUV(uvdata[1], step_uv->vScale, step_uv->vOff);
}

void Step_TcU8MorphToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float uv[2] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	const u8 *uvdata = (const u8 *)(ptr + dec->tcoff);
	int n;
	float *out;

	for (n = 0; n < morphcount; n++)
	{
		const float w = gstate_c.morphWeights[n];

		uv[0] += (float)uvdata[0] * w;
		uv[1] += (float)uvdata[1] * w;

		uvdata += onesize;
	}

	out = (float *)(decoded + dec->decFmt.uvoff);
	out[0] = uv[0] * (1.f / 128.f);
	out[1] = uv[1] * (1.f / 128.f);
}

/* Just two channels, barely worth SIMD. */
void Step_TcU16MorphToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float uv[2] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	const u8 *b_uvdata = ptr + dec->tcoff;
	int n;
	float *out;

	for (n = 0; n < morphcount; n++)
	{
		const float w = gstate_c.morphWeights[n];
		const u16 *uvdata = (const u16 *)(b_uvdata);

		uv[0] += (float)uvdata[0] * w;
		uv[1] += (float)uvdata[1] * w;
		b_uvdata += onesize;
	}

	out = (float *)(decoded + dec->decFmt.uvoff);
	out[0] = uv[0] * (1.f / 32768.f);
	out[1] = uv[1] * (1.f / 32768.f);
}

void Step_TcU16DoubleMorphToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float uv[2] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *out;

	for (n = 0; n < morphcount; n++)
	{
		const float w = gstate_c.morphWeights[n];
		const u16 *uvdata = (const u16 *)(ptr + onesize * n + dec->tcoff);

		uv[0] += (float)uvdata[0] * w;
		uv[1] += (float)uvdata[1] * w;
	}

	out = (float *)(decoded + dec->decFmt.uvoff);
	out[0] = uv[0] * (1.f / 16384.f);
	out[1] = uv[1] * (1.f / 16384.f);
}

void Step_TcFloatMorph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float uv[2] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *out;

	for (n = 0; n < morphcount; n++)
	{
		const float w = gstate_c.morphWeights[n];
		const float *uvdata = (const float *)(ptr + onesize * n + dec->tcoff);

		uv[0] += (float)uvdata[0] * w;
		uv[1] += (float)uvdata[1] * w;
	}

	out = (float *)(decoded + dec->decFmt.uvoff);
	out[0] = uv[0];
	out[1] = uv[1];
}

void Step_TcU8PrescaleMorph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float uv[2] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	const u8 *uvdata = (const u8 *)(ptr + dec->tcoff);
	int n;
	float *out;

	for (n = 0; n < morphcount; n++)
	{
		const float w = gstate_c.morphWeights[n];

		uv[0] += (float)uvdata[0] * w;
		uv[1] += (float)uvdata[1] * w;

		uvdata += onesize;
	}
	out = (float *)(decoded + dec->decFmt.uvoff);
	out[0] = uv[0] * step_uv->uScale * (1.f / 128.f) + step_uv->uOff;
	out[1] = uv[1] * step_uv->vScale * (1.f / 128.f) + step_uv->vOff;
}

void Step_TcU16PrescaleMorph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float uv[2] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	const u8 *b_uvdata = ptr + dec->tcoff;
	int n;
	float *out;

	for (n = 0; n < morphcount; n++)
	{
		const float w = gstate_c.morphWeights[n];
		const u16 *uvdata = (const u16 *)(b_uvdata);

		uv[0] += (float)uvdata[0] * w;
		uv[1] += (float)uvdata[1] * w;

		b_uvdata += onesize;
	}

	out = (float *)(decoded + dec->decFmt.uvoff);
	out[0] = uv[0] * step_uv->uScale * (1.f / 32768.f) + step_uv->uOff;
	out[1] = uv[1] * step_uv->vScale * (1.f / 32768.f) + step_uv->vOff;
}

void Step_TcU16DoublePrescaleMorph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float uv[2] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *out;

	for (n = 0; n < morphcount; n++)
	{
		const float w = gstate_c.morphWeights[n];
		const u16 *uvdata = (const u16 *)(ptr + onesize * n + dec->tcoff);

		uv[0] += (float)uvdata[0] * w;
		uv[1] += (float)uvdata[1] * w;
	}

	out = (float *)(decoded + dec->decFmt.uvoff);
	out[0] = uv[0] * step_uv->uScale * (1.f / 16384.f) + step_uv->uOff;
	out[1] = uv[1] * step_uv->vScale * (1.f / 16384.f) + step_uv->vOff;
}

void Step_TcFloatPrescaleMorph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float uv[2] = { 0, 0 };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *out;

	for (n = 0; n < morphcount; n++)
	{
		const float w = gstate_c.morphWeights[n];
		const float *uvdata = (const float *)(ptr + onesize * n + dec->tcoff);

		uv[0] += (float)uvdata[0] * w;
		uv[1] += (float)uvdata[1] * w;
	}

	out = (float *)(decoded + dec->decFmt.uvoff);
	out[0] = uv[0] * step_uv->uScale + step_uv->uOff;
	out[1] = uv[1] * step_uv->vScale + step_uv->vOff;
}

void Step_ColorInvalid(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	/* Do nothing.  This is only here to prevent crashes. */
}

void Step_Color565(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	u16 cdata = *(const u16 *)(ptr + dec->coloff);
	u32 *c = (u32 *)(decoded + dec->decFmt.c0off);

	*c = RGB565ToRGBA8888(cdata);
}

void Step_Color5551(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	u16 cdata = *(const u16 *)(ptr + dec->coloff);
	int alpha = (cdata >> 15);
	u32 *c;

	if (!alpha)
		gstate_c.vertexFullAlpha = false;
	c = (u32 *)(decoded + dec->decFmt.c0off);
	*c = RGBA5551ToRGBA8888(cdata);
}

void Step_Color4444(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	u16 cdata = *(const u16 *)(ptr + dec->coloff);
	u32 *c;

	if ((cdata >> 12) != 0xF)
		gstate_c.vertexFullAlpha = false;
	c = (u32 *)(decoded + dec->decFmt.c0off);
	*c = RGBA4444ToRGBA8888(cdata);
}

void Step_Color8888(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	const u8 *cdata = (const u8 *)(ptr + dec->coloff);
	u8 *c;

	if (cdata[3] != 255)
		gstate_c.vertexFullAlpha = false;
	c = decoded + dec->decFmt.c0off;
	memcpy(c, cdata, sizeof(u8) * 4);
}

void Step_Color565Morph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float col[3] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n, i;
	u8 *c;

	for (n = 0; n < morphcount; n++)
	{
		float w = gstate_c.morphWeights[n];
		u16 cdata = *(const u16 *)(ptr + onesize * n + dec->coloff);

		col[0] += w * (cdata & 0x1f) * (255.0f / 31.0f);
		col[1] += w * ((cdata >> 5) & 0x3f) * (255.0f / 63.0f);
		col[2] += w * ((cdata >> 11) & 0x1f) * (255.0f / 31.0f);
	}
	c = decoded + dec->decFmt.c0off;
	for (i = 0; i < 3; i++)
		c[i] = clamp_u8((int)col[i]);
	c[3] = 255;
	/* Always full alpha. (Is this true??) */
}

void Step_Color5551Morph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float col[4] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n, i;
	u8 *c;

	for (n = 0; n < morphcount; n++)
	{
		float w = gstate_c.morphWeights[n];
		u16 cdata = *(const u16 *)(ptr + onesize * n + dec->coloff);

		col[0] += w * (cdata & 0x1f) * (255.0f / 31.0f);
		col[1] += w * ((cdata >> 5) & 0x1f) * (255.0f / 31.0f);
		col[2] += w * ((cdata >> 10) & 0x1f) * (255.0f / 31.0f);
		col[3] += w * ((cdata >> 15) ? 255.0f : 0.0f);
	}
	c = decoded + dec->decFmt.c0off;
	for (i = 0; i < 4; i++)
		c[i] = clamp_u8((int)col[i]);
	gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && col[3] >= 255.0f;
}

void Step_Color4444Morph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float col[4] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n, i;
	u8 *c;

	for (n = 0; n < morphcount; n++)
	{
		float w = gstate_c.morphWeights[n];
		u16 cdata = *(const u16 *)(ptr + onesize * n + dec->coloff);
		int j;

		for (j = 0; j < 4; j++)
			col[j] += w * ((cdata >> (j * 4)) & 0xF) * (255.0f / 15.0f);
	}
	c = decoded + dec->decFmt.c0off;
	for (i = 0; i < 4; i++)
		c[i] = clamp_u8((int)col[i]);
	gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && col[3] >= 255.0f;
}

void Step_Color8888Morph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	const int onesize = dec->onesize_;
	const int morphcount = dec->morphcount;
	const int coloff = dec->coloff;
	const u8 *cdata = (const u8 *)(ptr + coloff);
	const float *weights = gstate_c.morphWeights;
	v4f sum = v4f_zero();
	int n;
	u8 *c;

	for (n = 0; n < morphcount; n++)
	{
		sum = v4f_add(sum, v4f_scale(v4f_from_u8(cdata), weights[n]));
		cdata += onesize;
	}

	c = decoded + dec->decFmt.c0off;
	v4f_to_u8(c, sum);

	gstate_c.vertexFullAlpha = gstate_c.vertexFullAlpha && v4f_lane3(sum) >= 255.0f;
}

void Step_NormalS8(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	s8 *normal = (s8 *)(decoded + dec->decFmt.nrmoff);
	const s8 *sv = (const s8 *)(ptr + dec->nrmoff);
	int j;

	for (j = 0; j < 3; j++)
		normal[j] = sv[j];
	normal[3] = 0;
}

void Step_NormalS8ToFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *normal = (float *)(decoded + dec->decFmt.nrmoff);
	const s8 *sv = (const s8 *)(ptr + dec->nrmoff);

	normal[0] = (float)sv[0] * (1.0f / 128.0f);
	normal[1] = (float)sv[1] * (1.0f / 128.0f);
	normal[2] = (float)sv[2] * (1.0f / 128.0f);
}

void Step_NormalS16(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	s16 *normal = (s16 *)(decoded + dec->decFmt.nrmoff);
	const s16 *sv = (const s16 *)(ptr + dec->nrmoff);
	int j;

	for (j = 0; j < 3; j++)
		normal[j] = sv[j];
	normal[3] = 0;
}

void Step_NormalFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	u32 *normal = (u32 *)(decoded + dec->decFmt.nrmoff);
	const u32 *fv = (const u32 *)(ptr + dec->nrmoff);
	int j;

	for (j = 0; j < 3; j++)
		normal[j] = fv[j];
}

void Step_NormalS8Skin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *normal = (float *)(decoded + dec->decFmt.nrmoff);
	const s8 *sv = (const s8 *)(ptr + dec->nrmoff);

	transform_normal(normal, v4f_scale(v4f_from_s8(sv), 1.0f / 128.0f), skinMatrix);
}

void Step_NormalS16Skin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *normal = (float *)(decoded + dec->decFmt.nrmoff);
	const s16 *sv = (const s16 *)(ptr + dec->nrmoff);

	transform_normal(normal, v4f_scale(v4f_from_s16(sv), 1.0f / 32768.0f), skinMatrix);
}

void Step_NormalFloatSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *normal = (float *)(decoded + dec->decFmt.nrmoff);
	const float *fn = (const float *)(ptr + dec->nrmoff);

	transform_normal(normal, v4f_load(fn), skinMatrix);
}

void Step_NormalS8Morph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	v4f sum = v4f_zero();
	const float *weights = gstate_c.morphWeights;
	const int morphcount = dec->morphcount;
	const s8 *bv = (const s8 *)(ptr + dec->nrmoff);
	const int onesize = dec->onesize_;
	int n;
	float *normal;

	for (n = 0; n < morphcount; n++)
	{
		v4f w = v4f_splat(weights[n]);

		sum = v4f_add(sum, v4f_mul(v4f_from_s8(bv), w));
		bv += onesize;
	}
	sum = v4f_scale(sum, 1.0f / 128.0f);
	normal = (float *)(decoded + dec->decFmt.nrmoff);
	v4f_store3(normal, sum);
}

void Step_NormalS16Morph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float acc[3] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *normal;

	for (n = 0; n < morphcount; n++)
	{
		const s16 *sv = (const s16 *)(ptr + onesize * n + dec->nrmoff);
		const float multiplier = gstate_c.morphWeights[n] * (1.0f / 32768.0f);
		int j;

		for (j = 0; j < 3; j++)
			acc[j] += sv[j] * multiplier;
	}
	normal = (float *)(decoded + dec->decFmt.nrmoff);
	memcpy(normal, acc, sizeof(float) * 3);
}

void Step_NormalFloatMorph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	const int morphcount = dec->morphcount;
	v4f sum = v4f_zero();
	const float *weights = gstate_c.morphWeights;
	const u8 *bv = (ptr + dec->nrmoff);
	const int onesize = dec->onesize_;
	int n;
	float *normal;

	for (n = 0; n < morphcount; n++)
	{
		v4f w = v4f_splat(weights[n]);

		sum = v4f_add(sum, v4f_mul(v4f_load((const float *)bv), w));
		bv += onesize;
	}
	normal = (float *)(decoded + dec->decFmt.nrmoff);
	v4f_store3(normal, sum);
}

void Step_NormalS8MorphSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float nrm[4] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *normal;

	for (n = 0; n < morphcount; n++)
	{
		const s8 *bv = (const s8 *)(ptr + onesize * n + dec->nrmoff);
		const float multiplier = gstate_c.morphWeights[n] * (1.0f / 128.0f);
		int j;

		for (j = 0; j < 3; j++)
			nrm[j] += bv[j] * multiplier;
	}
	normal = (float *)(decoded + dec->decFmt.nrmoff);
	transform_normal(normal, v4f_load(nrm), skinMatrix);
}

void Step_NormalS16MorphSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float nrm[4] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *normal;

	for (n = 0; n < morphcount; n++)
	{
		const s16 *sv = (const s16 *)(ptr + onesize * n + dec->nrmoff);
		const float multiplier = gstate_c.morphWeights[n] * (1.0f / 32768.0f);
		int j;

		for (j = 0; j < 3; j++)
			nrm[j] += sv[j] * multiplier;
	}
	normal = (float *)(decoded + dec->decFmt.nrmoff);
	transform_normal(normal, v4f_load(nrm), skinMatrix);
}

void Step_NormalFloatMorphSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float nrm[4] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *normal;

	for (n = 0; n < morphcount; n++)
	{
		float multiplier = gstate_c.morphWeights[n];
		const float *fv = (const float *)(ptr + onesize * n + dec->nrmoff);
		int j;

		for (j = 0; j < 3; j++)
			nrm[j] += fv[j] * multiplier;
	}
	normal = (float *)(decoded + dec->decFmt.nrmoff);
	transform_normal(normal, v4f_load(nrm), skinMatrix);
}

void Step_PosS8(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *pos = (float *)(decoded + dec->decFmt.posoff);
	const s8 *sv = (const s8 *)(ptr + dec->posoff);
	int j;

	for (j = 0; j < 3; j++)
		pos[j] = sv[j] * (1.0f / 128.0f);
}

void Step_PosS16(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *pos = (float *)(decoded + dec->decFmt.posoff);
	const s16 *sv = (const s16 *)(ptr + dec->posoff);
	int j;

	for (j = 0; j < 3; j++)
		pos[j] = sv[j] * (1.0f / 32768.0f);
}

void Step_PosFloat(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	v4f v = v4f_load((const float *)(ptr + dec->posoff));

	/* NaN and infinity only have to come out finite, so that the viewport scale can zero them later
	 * like the PSP does (0 * NaN == 0 there). The platforms differ in how (SSE clamps, NEON zeroes),
	 * and so do the JITs, which is fine. */
	v4f_store((float *)(decoded + dec->decFmt.posoff), v4f_finite(v));
}

void Step_PosS8Skin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *pos = (float *)(decoded + dec->decFmt.posoff);
	const s8 *sv = (const s8 *)(ptr + dec->posoff);

	transform_position(pos, v4f_scale(v4f_from_s8(sv), 1.0f / 128.0f), skinMatrix);
}

void Step_PosS16Skin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *pos = (float *)(decoded + dec->decFmt.posoff);
	const s16 *sv = (const s16 *)(ptr + dec->posoff);

	transform_position(pos, v4f_scale(v4f_from_s16(sv), 1.0f / 32768.0f), skinMatrix);
}

void Step_PosFloatSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	/* TODO: Clean for NaN/INF here. */
	float *pos = (float *)(decoded + dec->decFmt.posoff);
	const float *fn = (const float *)(ptr + dec->posoff);

	transform_position(pos, v4f_load(fn), skinMatrix);
}

void Step_PosInvalid(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	/* Invalid positions are just culled.  Simulate by forcing invalid values. */
	float *v = (float *)(decoded + dec->decFmt.posoff);

	v[0] = INFINITY;
	v[1] = INFINITY;
	v[2] = INFINITY;
}

void Step_PosS8Through(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	/* 8-bit positions in throughmode always decode to 0, depth included. */
	float *v = (float *)(decoded + dec->decFmt.posoff);

	v[0] = 0;
	v[1] = 0;
	v[2] = 0;
}

void Step_PosS16Through(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *v = (float *)(decoded + dec->decFmt.posoff);
	const s16 *sv = (const s16 *)(ptr + dec->posoff);
	const u16 *uv = (const u16 *)(ptr + dec->posoff);

	v[0] = sv[0];
	v[1] = sv[1];
	v[2] = uv[2];
}

void Step_PosFloatThrough(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float *v = (float *)(decoded + dec->decFmt.posoff);
	const float *fv = (const float *)(ptr + dec->posoff);
	float z;

	memcpy(v, fv, 8);
	/* Depth is an integer in through mode: truncate, and clamp to 16 bits (NaN becomes 0). */
	z = fv[2];
	v[2] = z >= 65535.0f ? 65535.0f : (z > 0.0f ? (float)(int)z : 0.0f);
}

void Step_PosS8Morph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float acc[3] = { 0.0f };
	const int morphcount = dec->morphcount;
	int n;
	float *v;

	for (n = 0; n < morphcount; n++)
	{
		const float multiplier = 1.0f / 128.0f;
		const s8 *sv = (const s8 *)(ptr + dec->onesize_ * n + dec->posoff);
		int j;

		for (j = 0; j < 3; j++)
			acc[j] += (float)sv[j] * (multiplier * gstate_c.morphWeights[n]);
	}
	v = (float *)(decoded + dec->decFmt.posoff);
	memcpy(v, acc, 12);
}

/* TODO: If we want to squeeze a little more performance here, we can specialize this
 * for some low morph counts, MotorStorm likes to use 1 and 2 (1 is almost nonsensical as a morph count,
 * but it will multiply the vertices with the morphweight[0]... So we could check that morphweight[0] == 1.0
 * and if so use the normal path, although not sure how expensive that check would be). Or just assume
 * that it's 1.0 in that case, but that seems dangerous. */
void Step_PosS16Morph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	const int onesize = dec->onesize_;
	v4f sum = v4f_zero();
	const float *weights = gstate_c.morphWeights;
	const int morphcount = dec->morphcount;
	const s8 *bv = (const s8 *)(ptr + dec->posoff);
	int n;
	float *v;

	for (n = 0; n < morphcount; n++)
	{
		v4f w = v4f_splat(weights[n]);

		sum = v4f_add(sum, v4f_mul(v4f_from_s16((const s16 *)bv), w)); /* ARM could bake the 1/32768 factor in here. */
		bv += onesize;
	}
	sum = v4f_scale(sum, 1.0f / 32768.0f); /* Could bake this factor into the weights, but perf gain would probably be meaningless. */
	v = (float *)(decoded + dec->decFmt.posoff);
	/* It would be fine to "Store4" here actually as the last component will end up being overwritten. */
	v4f_store3(v, sum);
}

void Step_PosFloatMorph(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float acc[3] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *v;

	for (n = 0; n < morphcount; n++)
	{
		const float *fv = (const float *)(ptr + onesize * n + dec->posoff);
		int j;

		for (j = 0; j < 3; j++)
			acc[j] += fv[j] * gstate_c.morphWeights[n];
	}
	v = (float *)(decoded + dec->decFmt.posoff);
	memcpy(v, acc, 12);
}

void Step_PosS8MorphSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float pos[4] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *v;

	for (n = 0; n < morphcount; n++)
	{
		const float multiplier = 1.0f / 128.0f;
		const s8 *sv = (const s8 *)(ptr + onesize * n + dec->posoff);
		int j;

		for (j = 0; j < 3; j++)
			pos[j] += (float)sv[j] * (multiplier * gstate_c.morphWeights[n]);
	}
	v = (float *)(decoded + dec->decFmt.posoff);
	transform_position(v, v4f_load(pos), skinMatrix);
}

void Step_PosS16MorphSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float pos[4] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *v;

	for (n = 0; n < morphcount; n++)
	{
		const float multiplier = 1.0f / 32768.0f;
		const s16 *sv = (const s16 *)(ptr + onesize * n + dec->posoff);
		int j;

		for (j = 0; j < 3; j++)
			pos[j] += (float)sv[j] * (multiplier * gstate_c.morphWeights[n]);
	}
	v = (float *)(decoded + dec->decFmt.posoff);
	transform_position(v, v4f_load(pos), skinMatrix);
}

void Step_PosFloatMorphSkin(const VertexDecoder *dec, const u8 *ptr, u8 *decoded)
{
	float pos[4] = { 0.0f };
	const int morphcount = dec->morphcount;
	const int onesize = dec->onesize_;
	int n;
	float *v;

	for (n = 0; n < morphcount; n++)
	{
		const float *fv = (const float *)(ptr + onesize * n + dec->posoff);
		int j;

		for (j = 0; j < 3; j++)
			pos[j] += fv[j] * gstate_c.morphWeights[n];
	}
	v = (float *)(decoded + dec->decFmt.posoff);
	transform_position(v, v4f_load(pos), skinMatrix);
}
static const StepFunction wtstep_skin[4] = {
	NULL,
	Step_WeightsU8Skin,
	Step_WeightsU16Skin,
	Step_WeightsFloatSkin,
};
static const StepFunction tcstepToFloat[4] = {
	NULL,
	Step_TcU8ToFloat,
	Step_TcU16ToFloat,
	Step_TcFloat,
};
static const StepFunction tcstep_prescale[4] = {
	NULL,
	Step_TcU8Prescale,
	Step_TcU16Prescale,
	Step_TcFloatPrescale,
};
static const StepFunction tcstep_prescale_remaster[4] = {
	NULL,
	Step_TcU8Prescale,
	Step_TcU16DoublePrescale,
	Step_TcFloatPrescale,
};
static const StepFunction tcstep_prescale_morph[4] = {
	NULL,
	Step_TcU8PrescaleMorph,
	Step_TcU16PrescaleMorph,
	Step_TcFloatPrescaleMorph,
};
static const StepFunction tcstep_prescale_morph_remaster[4] = {
	NULL,
	Step_TcU8PrescaleMorph,
	Step_TcU16DoublePrescaleMorph,
	Step_TcFloatPrescaleMorph,
};
static const StepFunction tcstep_morphToFloat[4] = {
	NULL,
	Step_TcU8MorphToFloat,
	Step_TcU16MorphToFloat,
	Step_TcFloatMorph,
};
static const StepFunction tcstep_morph_remasterToFloat[4] = {
	NULL,
	Step_TcU8MorphToFloat,
	Step_TcU16DoubleMorphToFloat,
	Step_TcFloatMorph,
};
static const StepFunction tcstep_throughToFloat[4] = {
	NULL,
	Step_TcU8ToFloat,
	Step_TcU16ThroughToFloat,
	Step_TcFloatThrough,
};
static const StepFunction tcstep_remasterToFloat[4] = {
	NULL,
	Step_TcU8ToFloat,
	Step_TcU16DoubleToFloat,
	Step_TcFloat,
};
static const StepFunction tcstep_through_remasterToFloat[4] = {
	NULL,
	Step_TcU8ToFloat,
	Step_TcU16ThroughDoubleToFloat,
	Step_TcFloatThrough,
};
static const StepFunction colstep[8] = {
	NULL,
	Step_ColorInvalid,
	Step_ColorInvalid,
	Step_ColorInvalid,
	Step_Color565,
	Step_Color5551,
	Step_Color4444,
	Step_Color8888,
};
static const StepFunction colstep_morph[8] = {
	NULL,
	Step_ColorInvalid,
	Step_ColorInvalid,
	Step_ColorInvalid,
	Step_Color565Morph,
	Step_Color5551Morph,
	Step_Color4444Morph,
	Step_Color8888Morph,
};
static const StepFunction nrmstep[4] = {
	NULL,
	Step_NormalS8,
	Step_NormalS16,
	Step_NormalFloat,
};
static const StepFunction nrmstep8BitToFloat[4] = {
	NULL,
	Step_NormalS8ToFloat,
	Step_NormalS16,
	Step_NormalFloat,
};
static const StepFunction nrmstep_skin[4] = {
	NULL,
	Step_NormalS8Skin,
	Step_NormalS16Skin,
	Step_NormalFloatSkin,
};
static const StepFunction nrmstep_morph[4] = {
	NULL,
	Step_NormalS8Morph,
	Step_NormalS16Morph,
	Step_NormalFloatMorph,
};
static const StepFunction nrmstep_morphskin[4] = {
	NULL,
	Step_NormalS8MorphSkin,
	Step_NormalS16MorphSkin,
	Step_NormalFloatMorphSkin,
};
static const StepFunction posstep[4] = {
	Step_PosInvalid,
	Step_PosS8,
	Step_PosS16,
	Step_PosFloat,
};
static const StepFunction posstep_skin[4] = {
	Step_PosInvalid,
	Step_PosS8Skin,
	Step_PosS16Skin,
	Step_PosFloatSkin,
};
static const StepFunction posstep_morph[4] = {
	Step_PosInvalid,
	Step_PosS8Morph,
	Step_PosS16Morph,
	Step_PosFloatMorph,
};
static const StepFunction posstep_morph_skin[4] = {
	Step_PosInvalid,
	Step_PosS8MorphSkin,
	Step_PosS16MorphSkin,
	Step_PosFloatMorphSkin,
};
static const StepFunction posstep_through[4] = {
	Step_PosInvalid,
	Step_PosS8Through,
	Step_PosS16Through,
	Step_PosFloatThrough,
};

/* Where it is in the vertex */
static u8 add_component(VertexDecoder *dec, int size, int align)
{
	const int offset = align_to(dec->size, align);

	dec->size = offset + size;
	if (align > dec->biggest)
		dec->biggest = align;
	return offset;
}

void vertex_decoder_set_type(VertexDecoder *dec, u32 fmt, const VertexDecoderOptions *options, bool jit)
{
	int decOff = 0;

	memset(dec, 0, sizeof(*dec));
	dec->fmt_        = fmt;
	dec->throughmode = (fmt & GE_VTYPE_THROUGH) != 0;
	dec->tc = fmt & 0x3;
	dec->col = (fmt >> 2) & 0x7;
	dec->nrm = (fmt >> 5) & 0x3;
	dec->pos = (fmt >> 7) & 0x3;
	dec->weighttype = (fmt >> 9) & 0x3;
	dec->idx = (fmt >> 11) & 0x3;
	dec->morphcount = ((fmt >> 18) & 0x7) + 1;
	dec->nweights = ((fmt >> 14) & 0x7) + 1;

	DEBUG_LOG(LOG_G3D, "VTYPE: THRU=%i TC=%i COL=%i POS=%i NRM=%i WT=%i NW=%i IDX=%i MC=%i", (int)dec->throughmode, dec->tc, dec->col, dec->pos, dec->nrm, dec->weighttype, dec->nweights, dec->idx, dec->morphcount);

	dec->skinInDecode = dec->weighttype != 0;
	if (dec->weighttype)
	{
		dec->size += wtsize[dec->weighttype] * dec->nweights;
		dec->biggest = wtalign[dec->weighttype];

		/* No visible output, computes a matrix that is passed through the skinMatrix variable
		 * to the "nrm" and "pos" steps. */
		dec->steps_[dec->numSteps_++] = wtstep_skin[dec->weighttype];
	}

	if (dec->tc)
	{
		GETexMapMode mode;

		dec->tcoff = add_component(dec, tcsize[dec->tc], tcalign[dec->tc]);

		/* NOTE: That we check the UV generation mode here means that we must include it in the decoder ID!
		 * throughmode is automatically included though, because it's part of the vertType. */
		mode = VertTypeIDUVGenMode(fmt);
		if (!dec->throughmode && (mode == GE_TEXMAP_TEXTURE_COORDS || mode == GE_TEXMAP_UNKNOWN))
		{
			if (g_DoubleTextureCoordinates)
				dec->steps_[dec->numSteps_++] = dec->morphcount == 1 ? tcstep_prescale_remaster[dec->tc] : tcstep_prescale_morph_remaster[dec->tc];
			else
				dec->steps_[dec->numSteps_++] = dec->morphcount == 1 ? tcstep_prescale[dec->tc] : tcstep_prescale_morph[dec->tc];
		}
		else
		{
			/* We now always expand UV to float. */
			if (dec->morphcount != 1 && !dec->throughmode)
				dec->steps_[dec->numSteps_++] = g_DoubleTextureCoordinates ? tcstep_morph_remasterToFloat[dec->tc] : tcstep_morphToFloat[dec->tc];
			else if (g_DoubleTextureCoordinates)
				dec->steps_[dec->numSteps_++] = dec->throughmode ? tcstep_through_remasterToFloat[dec->tc] : tcstep_remasterToFloat[dec->tc];
			else
				dec->steps_[dec->numSteps_++] = dec->throughmode ? tcstep_throughToFloat[dec->tc] : tcstepToFloat[dec->tc];
		}

		dec->decFmt.uvfmt = DEC_FLOAT_2;
		dec->decFmt.uvoff = decOff;
		decOff += dec_fmt_size(dec->decFmt.uvfmt);
	}

	if (dec->col)
	{
		dec->coloff = add_component(dec, colsize[dec->col], colalign[dec->col]);

		dec->steps_[dec->numSteps_++] = dec->morphcount == 1 ? colstep[dec->col] : colstep_morph[dec->col];

		/* All color formats decode to DEC_U8_4.
		 * They can become floats later during transform though. */
		dec->decFmt.c0fmt = DEC_U8_4;
		dec->decFmt.c0off = decOff;
		decOff += dec_fmt_size(dec->decFmt.c0fmt);
	}

	if (dec->nrm)
	{
		dec->nrmoff = add_component(dec, nrmsize[dec->nrm], nrmalign[dec->nrm]);

		if (dec->skinInDecode)
		{
			dec->steps_[dec->numSteps_++] = dec->morphcount == 1 ? nrmstep_skin[dec->nrm] : nrmstep_morphskin[dec->nrm];
			/* After skinning, we always have three floats. */
			dec->decFmt.nrmfmt = DEC_FLOAT_3;
		}
		else
		{
			if (dec->morphcount == 1)
			{
				/* The 8-bit and 16-bit normal formats match GL formats nicely, and the 16-bit normal format matches a D3D format so let's use them where possible. */
				switch (dec->nrm)
				{
				case GE_VTYPE_NRM_8BIT >> GE_VTYPE_NRM_SHIFT:
					if (options->expand8BitNormalsToFloat)
					{
						dec->decFmt.nrmfmt = DEC_FLOAT_3;
						dec->steps_[dec->numSteps_++] = nrmstep8BitToFloat[dec->nrm];
					}
					else
					{
						dec->decFmt.nrmfmt = DEC_S8_3;
						dec->steps_[dec->numSteps_++] = nrmstep[dec->nrm];
					}
					break;
				case GE_VTYPE_NRM_16BIT >> GE_VTYPE_NRM_SHIFT:
					dec->decFmt.nrmfmt = DEC_S16_3;
					dec->steps_[dec->numSteps_++] = nrmstep[dec->nrm];
					break;
				case GE_VTYPE_NRM_FLOAT >> GE_VTYPE_NRM_SHIFT:
					dec->decFmt.nrmfmt = DEC_FLOAT_3;
					dec->steps_[dec->numSteps_++] = nrmstep[dec->nrm];
					break;
				}
			}
			else
			{
				dec->decFmt.nrmfmt = DEC_FLOAT_3;
				dec->steps_[dec->numSteps_++] = nrmstep_morph[dec->nrm];
			}
		}
		dec->decFmt.nrmoff = decOff;
		decOff += dec_fmt_size(dec->decFmt.nrmfmt);
	}

	/* there's always a position, as DEC_FLOAT_3 */
	dec->posoff = add_component(dec, possize[dec->pos], posalign[dec->pos]);
	if (dec->throughmode)
		dec->steps_[dec->numSteps_++] = posstep_through[dec->pos];
	else if (dec->skinInDecode)
		dec->steps_[dec->numSteps_++] = dec->morphcount == 1 ? posstep_skin[dec->pos] : posstep_morph_skin[dec->pos];
	else
		dec->steps_[dec->numSteps_++] = dec->morphcount == 1 ? posstep[dec->pos] : posstep_morph[dec->pos];
	dec->decFmt.posoff = decOff;
	decOff += dec_fmt_size(DEC_FLOAT_3);

	dec->decFmt.stride = align_to(decOff, 4);

	dec_vtx_format_compute_id(&dec->decFmt);

	dec->size = align_to(dec->size, dec->biggest);
	dec->onesize_ = dec->size;
	dec->size *= dec->morphcount;
	DEBUG_LOG(LOG_G3D, "SVT : size = %i, aligned to biggest %i", dec->size, dec->biggest);

	if (!dec->pos)
	{
		char temp[256];

		vertex_decoder_describe(dec, temp, sizeof(temp));
		ERROR_LOG(LOG_G3D, "Vertices without position found (and ignored): (%08x) %s", dec->fmt_, temp);
	}

	/* Only use the handwritten decoders if we have SSE or NEON. Don't want to use these on RISC-V, probably? */
#if PPSSPP_ARCH(ARM_NEON) || PPSSPP_ARCH(SSE2)
	/* Without the UV generation mode's upper bit: see GetVertTypeID */
	switch (fmt & ~0x04000000)
	{
	case GE_VTYPE_TC_8BIT | GE_VTYPE_COL_5551 | GE_VTYPE_POS_16BIT:
		/* Can skip looking up in the JIT. */
		dec->jitted_ = VtxDec_Tu8_C5551_Ps16;
		return;
	case GE_VTYPE_TC_16BIT | GE_VTYPE_NRM_8BIT | GE_VTYPE_COL_8888 | GE_VTYPE_POS_FLOAT:
		if (!options->expand8BitNormalsToFloat)
		{
			dec->jitted_ = VtxDec_Tu16_C8888_Pfloat;
			return;
		}
		break;
	default:
		break;
	}
#endif

	/* Attempt to JIT as well. But only do that if the main CPU JIT is enabled, in order to aid
	 * debugging attempts - if the main JIT doesn't work, this one won't do any better, probably. */
	if (jit)
	{
		/* Compile doesn't check for space. We can't clear the cache here since other decoders point into it,
		 * so when it's full (only seen with garbage display lists), new decoders use the interpreter. */
		if (vertex_jit_space_left() < 4096)
		{
			WARN_LOG(LOG_G3D, "Vertex decoder JIT cache full, using the interpreter for %08x", dec->fmt_);
			return;
		}
		dec->jitted_ = vertex_jit_compile(dec, &dec->jittedSize_);
		if (!dec->jitted_)
		{
			char desc[256];

			vertex_decoder_describe(dec, desc, sizeof(desc));
			WARN_LOG(LOG_G3D, "Vertex decoder JIT failed! fmt = %08x (%s)", dec->fmt_, desc);
		}
	}
}

void vertex_decoder_decode(const VertexDecoder *dec, u8 *decoded, const u8 *ptr, const UVScale *uv, int count)
{
	const int stride = dec->decFmt.stride;
	int i;

	/* Check alignment before running the decoder, as we may crash if it's bad (as should the real PSP but doesn't always) */
	if (((uintptr_t)ptr & (dec->biggest - 1)) != 0)
	{
		/* Bad alignment. Not really sure what to do here... zero the verts to be safe? */
		memset(decoded, 0, count * stride);
		return;
	}

	if (dec->jitted_)
	{
		/* We've compiled the steps into optimized machine code, so just jump! */
		dec->jitted_(ptr, decoded, count, uv);
		return;
	}

	step_uv = uv;
	for (; count; count--)
	{
		for (i = 0; i < dec->numSteps_; i++)
			dec->steps_[i](dec, ptr, decoded);
		ptr += dec->size;
		decoded += stride;
	}
}

static const char *const posnames[4] = { "?", "s8", "s16", "f" };
static const char *const nrmnames[4] = { "", " N: s8", " N: s16", " N: f" };
static const char *const tcnames[4] = { "", " T: u8", " T: u16", " T: f" };
static const char *const idxnames[4] = { "", " I: u8", " I: u16", " I: ?" };
static const char *const weightnames[4] = { "-", "u8", "u16", "f" };
static const char *const colnames[8] = { "", " C: ?", " C: ?", " C: ?", " C: 565", " C: 5551", " C: 4444", " C: 8888" };

void vertex_decoder_describe(const VertexDecoder *dec, char *buf, size_t size)
{
	char weights[16];
	char morph[16];

	weights[0] = '\0';
	morph[0] = '\0';
	if (dec->weighttype)
		snprintf(weights, sizeof(weights), " W: %s (%ix)", weightnames[dec->weighttype], dec->nweights);
	if (dec->morphcount > 1)
		snprintf(morph, sizeof(morph), " Morph: %i", dec->morphcount);
	snprintf(buf, size, "[%08x] P: %s%s%s%s%s%s%s%s (%ib)", dec->fmt_, posnames[dec->pos], nrmnames[dec->nrm],
		colnames[dec->col], tcnames[dec->tc], weights, idxnames[dec->idx], morph, dec->throughmode ? " (through)" : "", dec->size);
}

const char *vertex_step_name(StepFunction func)
{
	size_t i;

	static const struct
	{
		StepFunction func;
		const char *name;
	} names[] = {
#define NAME(name) { Step_##name, #name },
		VERTEX_STEPS(NAME)
#undef NAME
	};

	for (i = 0; i < sizeof(names) / sizeof(names[0]); i++)
		if (names[i].func == func)
			return names[i].name;
	return "unknown";
}

/* Where nothing compiles them */
#if !PPSSPP_ARCH(X86) && !PPSSPP_ARCH(AMD64) && !PPSSPP_ARCH(ARM) && !PPSSPP_ARCH(ARM64) && !PPSSPP_ARCH(RISCV64) && !PPSSPP_ARCH(LOONGARCH64)
bool vertex_jit_init(void)
{
	return false;
}

void vertex_jit_free(void)
{
}

void vertex_jit_clear(void)
{
}

size_t vertex_jit_space_left(void)
{
	return 0;
}

bool vertex_jit_has(const u8 *ptr)
{
	return false;
}

JittedVertexDecoder vertex_jit_compile(const VertexDecoder *dec, s32 *jittedSize)
{
	return NULL;
}
#endif
