/* Copyright (c) 2021- PPSSPP Project.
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

#include <limits.h>
#include <string.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/LogC.h"
#include "Common/Math/simd.h"
#include "Core/Config.h"
#include "GPU/Common/TextureDecoderC.h"
#include "GPU/GPUState.h"
#include "GPU/Software/Sampler.h"

static soft_jit_t jit;

/* Textures may be anywhere. */
static INLINE u32 read16(const u8 *src)
{
	u16 value;

	memcpy(&value, src, sizeof(value));
	return value;
}

static INLINE u32 read32(const u8 *src)
{
	u32 value;

	memcpy(&value, src, sizeof(value));
	return value;
}

/* Where a texel is, in bytes. Swizzled ones are in blocks of 16 bytes by 8 rows. */
static FORCE_INLINE u32 texel_offset(u32 bits, u32 bufw, u32 u, u32 v, bool swizzled)
{
	const u32 texels_per_tile = 32 / bits;
	u32 tile_u, tile;

	if (!swizzled)
		return (v * (bufw * bits >> 3)) + (u * bits >> 3);

	tile_u = u / texels_per_tile;
	/* TODO: not sure if the bits / 8 factor is correct */
	tile   = (v % 8) * 4 + (v / 8) * ((bufw * bits / 32) * 8) + (tile_u % 4) + (tile_u / 4) * (4 * 8);
	return tile * 4 + ((u % texels_per_tile) * bits) / 8;
}

static INLINE u32 lookup_color(u32 index, u32 level, const SamplerID *id)
{
	if (!id->useSharedClut)
		index += id->texfmt == GE_TFMT_CLUT4 ? level * 16 : (level & 1) * 256;

	switch (id->clutfmt)
	{
	case GE_CMODE_16BIT_BGR5650:
		return RGB565ToRGBA8888((u16)read16(id->cached.clut + index * 2));
	case GE_CMODE_16BIT_ABGR5551:
		return RGBA5551ToRGBA8888((u16)read16(id->cached.clut + index * 2));
	case GE_CMODE_16BIT_ABGR4444:
		return RGBA4444ToRGBA8888((u16)read16(id->cached.clut + index * 2));
	default:
		return read32(id->cached.clut + index * 4);
	}
}

static INLINE u32 transform_clut_index(u32 index, const SamplerID *id)
{
	if (id->hasClutShift || id->hasClutMask || id->hasClutOffset)
	{
		const u32 shift  = (id->cached.clutFormat >> 2) & 0x1F;
		const u32 mask   = (id->cached.clutFormat >> 8) & 0xFF;
		const u32 offset = ((id->cached.clutFormat >> 16) & 0x1F) << 4;
		/* We need to wrap any entries beyond the first 1024 bytes. */
		const u32 offset_mask = id->clutfmt == GE_CMODE_32BIT_ABGR8888 ? 0xFF : 0x1FF;

		return ((index >> shift) & mask) | (offset & offset_mask);
	}
	return index & 0xFF;
}

/* Texels as they are, count of them */
static FORCE_INLINE void read_texels(u32 *out, int count, const int *u, const int *v, const u8 *srcptr, u32 texbufw, int level, const SamplerID *id)
{
	int i;

	if (!srcptr)
	{
		memset(out, 0, count * sizeof(*out));
		return;
	}

	/* TODO: Should probably check if textures are aligned properly... */
	switch (id->texfmt)
	{
	case GE_TFMT_4444:
		for (i = 0; i < count; i++)
		{
			const u8 *src = srcptr + texel_offset(16, texbufw, u[i], v[i], id->swizzle);

			out[i] = RGBA4444ToRGBA8888(read16(src));
		}
		return;

	case GE_TFMT_5551:
		for (i = 0; i < count; i++)
		{
			const u8 *src = srcptr + texel_offset(16, texbufw, u[i], v[i], id->swizzle);

			out[i] = RGBA5551ToRGBA8888(read16(src));
		}
		return;

	case GE_TFMT_5650:
		for (i = 0; i < count; i++)
		{
			const u8 *src = srcptr + texel_offset(16, texbufw, u[i], v[i], id->swizzle);

			out[i] = RGB565ToRGBA8888(read16(src));
		}
		return;

	case GE_TFMT_8888:
		for (i = 0; i < count; i++)
		{
			const u8 *src = srcptr + texel_offset(32, texbufw, u[i], v[i], id->swizzle);

			out[i] = read32(src);
		}
		return;

	case GE_TFMT_CLUT32:
		for (i = 0; i < count; i++)
		{
			const u8 *src = srcptr + texel_offset(32, texbufw, u[i], v[i], id->swizzle);
			u32 val = read32(src);

			out[i] = lookup_color(transform_clut_index(val, id), 0, id);
		}
		return;

	case GE_TFMT_CLUT16:
		for (i = 0; i < count; i++)
		{
			const u8 *src = srcptr + texel_offset(16, texbufw, u[i], v[i], id->swizzle);
			u16 val = read16(src);

			out[i] = lookup_color(transform_clut_index(val, id), 0, id);
		}
		return;

	case GE_TFMT_CLUT8:
		for (i = 0; i < count; i++)
		{
			const u8 *src = srcptr + texel_offset(8, texbufw, u[i], v[i], id->swizzle);
			u8 val = *src;

			out[i] = lookup_color(transform_clut_index(val, id), level, id);
		}
		return;

	case GE_TFMT_CLUT4:
		for (i = 0; i < count; i++)
		{
			const u8 *src = srcptr + texel_offset(4, texbufw, u[i], v[i], id->swizzle);
			u8 val = (u[i] & 1) ? (src[0] >> 4) : (src[0] & 0xF);

			out[i] = lookup_color(transform_clut_index(val, id), level, id);
		}
		return;

	case GE_TFMT_DXT1:
		for (i = 0; i < count; i++)
		{
			const u8 *block = srcptr + (size_t)8 * ((v[i] >> 2) * (texbufw >> 2) + (u[i] >> 2));

			out[i] = GetDXT1Texel(block, u[i] & 3, v[i] & 3);
		}
		return;

	case GE_TFMT_DXT3:
		for (i = 0; i < count; i++)
		{
			const u8 *block = srcptr + (size_t)16 * ((v[i] >> 2) * (texbufw >> 2) + (u[i] >> 2));

			out[i] = GetDXT3Texel(block, u[i] & 3, v[i] & 3);
		}
		return;

	case GE_TFMT_DXT5:
		for (i = 0; i < count; i++)
		{
			const u8 *block = srcptr + (size_t)16 * ((v[i] >> 2) * (texbufw >> 2) + (u[i] >> 2));

			out[i] = GetDXT5Texel(block, u[i] & 3, v[i] & 3);
		}
		return;

	default:
		ERROR_LOG(LOG_G3D, "Software: Unsupported texture format: %x", id->texfmt);
		memset(out, 0, count * sizeof(*out));
		return;
	}
}

/* A texel coordinate in 1/16 texel, truncated. Out of int range it's INT_MIN, as the x86 sampler JIT's
 * conversion gives (gpu/probe exp5: s >= 2^18 on a 512 wide repeating texture reads texel 0 on a PSP). */
static INLINE int texel_fixed(float f)
{
	return f >= -2147483648.0f && f < 2147483648.0f ? (int)f : INT_MIN;
}

static INLINE int clamp_texel(int x, int size, bool clamp)
{
	const int last = size > 512 ? 511 : size - 1;

	if (!clamp)
		return x & (size - 1) & 511;
	return x >= last ? last : x < 0 ? 0 : x;
}

static INLINE v4s clamp_texel_quad(v4s x, int size, bool clamp)
{
	if (!clamp)
		return v4s_and(x, v4s_splat((size - 1) & 511));
	return v4s_max(v4s_min(x, v4s_splat(size > 512 ? 511 : size - 1)), v4s_splat(0));
}

/* prim_color + 1 times tex_color's alpha, or without that prim_color's */
static INLINE v4s with_alpha(v4s rgb, v4s prim_color, v4s tex_color, const SamplerID *id)
{
	if (id->useTextureAlpha)
		prim_color = v4s_div_pow2(v4s_mul16(tex_color, v4s_add(prim_color, v4s_splat(1))), 8);
	return v4s_with_lane3(rgb, prim_color);
}

static FORCE_INLINE v4s apply_texture_func(v4s prim_color, v4s tex_color, const SamplerID *id)
{
	const v4s one = v4s_splat(1);
	v4s out;

	switch (id->texFunc)
	{
	case GE_TEXFUNC_MODULATE:
		/* Modulate weights slightly on the tex color, by adding one to prim and dividing by 256. */
		out = v4s_mul16(tex_color, v4s_add(prim_color, one));
		if (id->useColorDoubling)
			return v4s_with_lane3(v4s_shr(out, 7), id->useTextureAlpha ? v4s_shr(out, 8) : prim_color);
		out = v4s_shr(out, 8);
		return id->useTextureAlpha ? out : v4s_with_lane3(out, prim_color);

	case GE_TEXFUNC_DECAL:
		if (id->useTextureAlpha)
		{
			const v4s t = v4s_splat_lane(tex_color, 3);

			/* Both colors are boosted here, making the alpha have more weight. */
			out = v4s_add(v4s_mul16(v4s_sub(v4s_splat(255), t), v4s_add(prim_color, one)), v4s_mul16(t, v4s_add(tex_color, one)));
			/* Keep the bits of accuracy when doubling. */
			out = id->useColorDoubling ? v4s_div_pow2(out, 7) : v4s_div_pow2(out, 8);
		}
		else
			out = id->useColorDoubling ? v4s_shl(tex_color, 1) : tex_color;
		return v4s_with_lane3(out, prim_color);

	case GE_TEXFUNC_BLEND:
		/* Unlike the others (and even alpha), this one simply always rounds up. */
		out = v4s_mul16(v4s_sub(v4s_splat(255), tex_color), prim_color);
		out = v4s_add(v4s_add(out, v4s_mul16(tex_color, v4s_from_rgba(id->cached.texBlendColor))), v4s_splat(255));
		/* Must divide by less to keep the precision for doubling to be accurate. */
		out = id->useColorDoubling ? v4s_div_pow2(out, 7) : v4s_div_pow2(out, 8);
		return with_alpha(out, prim_color, tex_color, id);

	case GE_TEXFUNC_REPLACE:
		/* Doubling even happens for replace. */
		out = id->useColorDoubling ? v4s_shl(tex_color, 1) : tex_color;
		return v4s_with_lane3(out, id->useTextureAlpha ? tex_color : prim_color);

	default:
		/* Don't need to clamp afterward, we always clamp before tests. */
		out = v4s_add(prim_color, tex_color);
		if (id->useColorDoubling)
			out = v4s_shl(out, 1);
		/* Alpha is still blended the common way. */
		return with_alpha(out, prim_color, tex_color, id);
	}
}

/* Between two levels */
static INLINE v4s mix_levels(v4s c0, v4s c1, int level_frac)
{
	return v4s_shr(v4s_add(v4s_mul16(c1, v4s_splat(level_frac)), v4s_mul16(c0, v4s_splat(16 - level_frac))), 4);
}

static INLINE v4s nearest_level(float s, float t, const u8 *tptr, u32 bufw, int level, const SamplerID *id)
{
	const int width  = id->cached.sizes[level].w;
	const int height = id->cached.sizes[level].h;
	/* The GE truncates to 1/16 texel, toward zero (gpu/probe exp57). */
	const int u      = clamp_texel(texel_fixed(s * width * 16.0f) >> 4, width, id->clampS);
	const int v      = clamp_texel(texel_fixed(t * height * 16.0f) >> 4, height, id->clampT);
	u32 texel;

	read_texels(&texel, 1, &u, &v, tptr, bufw, level, id);
	return v4s_from_rgba(texel);
}

static v4s SOFTRAST_CALL sample_nearest(float s, float t, v4s prim_color, const u8 *const *tptr, const u16 *bufw,
		int level, int level_frac, const SamplerID *id)
{
	v4s color = nearest_level(s, t, tptr[0], bufw[0], level, id);

	if (level_frac)
		color = mix_levels(color, nearest_level(s, t, tptr[1], bufw[1], level + 1, id), level_frac);
	return apply_texture_func(prim_color, color, id);
}

static v4s SOFTRAST_CALL sample_fetch(int u, int v, const u8 *tptr, int bufw, int level, const SamplerID *id)
{
	u32 texel;

	read_texels(&texel, 1, &u, &v, tptr, bufw, level, id);
	return v4s_from_rgba(texel);
}

static v4s linear_level(float s, float t, const u8 *tptr, u32 bufw, int level, const SamplerID *id)
{
	const int width  = id->cached.sizes[level].w;
	const int height = id->cached.sizes[level].h;
	/* The GE truncates to 1/16 texel, toward zero (gpu/probe exp57). */
	const int base_u = texel_fixed(s * width * 16) - 8;
	const int base_v = texel_fixed(t * height * 16) - 8;
	const int frac_u = base_u & 0x0F;
	const int frac_v = base_v & 0x0F;
	u32 texels[4];
	s32 u[4], v[4];

	/* Each of the four is wrapped or clamped. */
	v4s_store(u, clamp_texel_quad(v4s_add(v4s_splat(base_u >> 4), v4s_set(0, 1, 0, 1)), width, id->clampS));
	v4s_store(v, clamp_texel_quad(v4s_add(v4s_splat(base_v >> 4), v4s_set(0, 0, 1, 1)), height, id->clampT));
	read_texels(texels, 4, u, v, tptr, bufw, level, id);

	/* Like the GE: horizontal lerps truncated to 8 bits, then the vertical one (gpu/probe exp52). */
	{
#if PPSSPP_ARCH(SSE2)
		const __m128i zero    = _mm_setzero_si128();
		const __m128i samples = _mm_loadu_si128((const __m128i *)texels);
		const __m128i mul_u   = _mm_unpacklo_epi64(_mm_set1_epi16((short)(0x10 - frac_u)), _mm_set1_epi16((short)frac_u));
		__m128i upper         = _mm_mullo_epi16(_mm_unpacklo_epi8(samples, zero), mul_u);
		__m128i lower         = _mm_mullo_epi16(_mm_unpackhi_epi8(samples, zero), mul_u);

		upper = _mm_srli_epi16(_mm_add_epi16(upper, _mm_shuffle_epi32(upper, _MM_SHUFFLE(3, 2, 3, 2))), 4);
		lower = _mm_srli_epi16(_mm_add_epi16(lower, _mm_shuffle_epi32(lower, _MM_SHUFFLE(3, 2, 3, 2))), 4);
		upper = _mm_mullo_epi16(upper, _mm_set1_epi16((short)(0x10 - frac_v)));
		lower = _mm_mullo_epi16(lower, _mm_set1_epi16((short)frac_v));
		return _mm_unpacklo_epi16(_mm_srli_epi16(_mm_add_epi16(upper, lower), 4), zero);
#else
		return mix_levels(mix_levels(v4s_from_rgba(texels[0]), v4s_from_rgba(texels[1]), frac_u),
				mix_levels(v4s_from_rgba(texels[2]), v4s_from_rgba(texels[3]), frac_u), frac_v);
#endif
	}
}

static v4s SOFTRAST_CALL sample_linear(float s, float t, v4s prim_color, const u8 *const *tptr, const u16 *bufw,
		int level, int level_frac, const SamplerID *id)
{
	v4s color = linear_level(s, t, tptr[0], bufw[0], level, id);

	if (level_frac)
		color = mix_levels(color, linear_level(s, t, tptr[1], bufw[1], level + 1, id), level_frac);
	return apply_texture_func(prim_color, color, id);
}

#ifdef HAVE_SOFT_JIT
static void compile(const void *missing)
{
	SamplerID id = *(const SamplerID *)missing;
	void *func;

	if (soft_jit_get(&jit, id.fullKey, &func))
		return;
	/* This should be sufficient. */
	if (soft_jit_full(&jit, 16384))
	{
		soft_jit_clear(&jit);
		sampler_compile_reset();
	}

	/* We compile them together so the cache can't possibly be cleared in between.
	 * We might vary between nearest and linear, so we can't clear between. */
	id.linear = 0;
	id.fetch  = 1;
	soft_jit_insert(&jit, id.fullKey, sampler_compile_fetch(&jit.space, &id));
	id.fetch  = 0;
	soft_jit_insert(&jit, id.fullKey, sampler_compile_nearest(&jit.space, &id));
	id.linear = 1;
	soft_jit_insert(&jit, id.fullKey, sampler_compile_linear(&jit.space, &id));
}
#endif

/* NULL if it isn't compiled. A texture level whose address isn't valid has no pointer, and the functions above read its
 * texels as zero (then apply the texture function). The JIT leaves those to them. */
static void *find(const SamplerID *id, bool linear, bool fetch, void *binner)
{
#ifdef HAVE_SOFT_JIT
	if (g_Config.bSoftwareRenderingJit && !id->hasInvalidPtr)
	{
		SamplerID kind = *id;

		kind.linear = linear;
		kind.fetch  = fetch;
		return soft_jit_find(&jit, kind.fullKey, &kind, sizeof(kind), binner, compile);
	}
#endif
	return NULL;
}

fetch_func_t sampler_fetch_func(const SamplerID *id, void *binner)
{
	void *func = find(id, false, true, binner);
	return func ? (fetch_func_t)(uintptr_t)func : sample_fetch;
}

sample_func_t sampler_nearest_func(const SamplerID *id, void *binner)
{
	void *func = find(id, false, false, binner);
	return func ? (sample_func_t)(uintptr_t)func : sample_nearest;
}

sample_func_t sampler_linear_func(const SamplerID *id, void *binner)
{
	void *func = find(id, true, false, binner);
	return func ? (sample_func_t)(uintptr_t)func : sample_linear;
}

bool sampler_jit_init(void)
{
#ifdef HAVE_SOFT_JIT
	sampler_compile_reset();
#endif
	return soft_jit_init(&jit);
}

void sampler_jit_free(void)
{
	soft_jit_free(&jit);
}

void sampler_jit_flush(void)
{
#ifdef HAVE_SOFT_JIT
	soft_jit_flush(&jit, sizeof(SamplerID), compile);
#endif
}

int sampler_jit_clear_generation(void)
{
	return retro_atomic_load_relaxed_int(&jit.clear_generation);
}
