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
#include <retro_miscellaneous.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Core/Config.h"
#include "Core/MemMapC.h"
#include "Core/Util/PPGeDraw.h"
#include "GPU/Common/TextureDecoderC.h"
#include "GPU/GPUState.h"
#include "GPU/Software/GEMath.h"
#include "GPU/Software/Rasterizer.h"

void compute_rasterizer_state(RasterizerState *state, void *binner)
{
	memset(state, 0, sizeof(*state));
	state->lastFlags = RAST_INVALID;

	compute_pixel_func_id(&state->pixelID);
	state->drawPixel = pixel_func(&state->pixelID, binner);

	state->enableTextures = gstate_is_texture_map_enabled() && !state->pixelID.clearMode;
	if (state->enableTextures)
	{
		GETextureFormat texfmt;
		int i;

		compute_sampler_id(&state->samplerID);
		state->linear = sampler_linear_func(&state->samplerID, binner);
		state->nearest = sampler_nearest_func(&state->samplerID, binner);

		/* Since the definitions are the same, just force this setting using the func pointer. */
		if (g_Config.iTexFiltering == TEX_FILTER_FORCE_LINEAR)
			state->nearest = state->linear;
		else if (g_Config.iTexFiltering == TEX_FILTER_FORCE_NEAREST)
			state->linear = state->nearest;

		state->maxTexLevel = state->samplerID.hasAnyMips ? gstate_texture_max_level() : 0;

		texfmt = (GETextureFormat)state->samplerID.texfmt;
		for (i = 0; i <= state->maxTexLevel; i++)
		{
			u32 texaddr = gstate_texture_address(i);

			state->texaddr[i] = texaddr;
			state->texbufw[i] = (u16)GetTextureBufw(i, texaddr, texfmt);
			if (IsValidTextureAddress(texaddr))
			{
				u32 offset;

				if (IsPPGEAtlasFakeAddress(texaddr, &offset))
					state->texptr[i] = PPGeAtlasGetData() + offset;
				else
					state->texptr[i] = GetPointerUnchecked(texaddr);
			}
			else
				state->texptr[i] = NULL;
		}

		state->textureLodSlope = gstate_texture_lod_slope();
		state->texLevelMode = gstate_tex_level_mode();
		state->texLevelOffset = (s8)gstate_tex_level_offset16();
		state->mipFilt = gstate_is_mipmap_filtering_enabled();
		state->minFilt = gstate_is_minify_filtering_enabled();
		state->magFilt = gstate_is_magnify_filtering_enabled();
		state->textureProj = gstate_uv_gen_mode() == GE_TEXMAP_TEXTURE_MATRIX;
		if (state->textureProj)
		{
			/* We may be able to optimize this off.  This is actually kinda common. */
			const bool qZeroST = gstate.tgenMatrix[2] == 0.0f && gstate.tgenMatrix[5] == 0.0f;
			const bool qZeroQ = gstate.tgenMatrix[8] == 0.0f;

			/* Two common cases: the source q factor is zero, OR source is UV. */
			const bool qFactorZero = gstate_uv_proj_mode() == GE_PROJMAP_UV;

			if (qZeroST && (qZeroQ || qFactorZero) && gstate.tgenMatrix[11] == 1.0f)
				state->textureProj = false;
		}
	}

	state->shadeGouraud = !gstate_is_mode_clear() && gstate_shade_mode() == GE_SHADE_GOURAUD;
	state->throughMode = gstate_is_mode_through();
	state->antialiasLines = gstate_is_anti_alias_enabled();
}

static INLINE u32 vertex_flags(const VertexData *v0, bool useColor)
{
	u32 flags = 0;

	if (useColor)
	{
		u8 alpha;

		if ((v0->color0 & 0x00FFFFFF) != 0x00FFFFFF)
			flags |= RAST_VERTEX_NON_FULL_WHITE;
		alpha = v0->color0 >> 24;
		if (alpha != 0)
			flags |= RAST_VERTEX_ALPHA_NON_ZERO;
		if (alpha != 0xFF)
			flags |= RAST_VERTEX_ALPHA_NON_FULL;
	}
	if (!(v0->fogdepth >= 255.0f / 256.0f))
		flags |= RAST_VERTEX_HAS_FOG;
	return flags;
}

u32 vertex_flags_point(const VertexData *v0)
{
	return vertex_flags(v0, true);
}

u32 vertex_flags_line(const RasterizerState *state, const VertexData *v0, const VertexData *v1)
{
	u32 flags = vertex_flags(v0, state->shadeGouraud) | vertex_flags(v1, true);

	/* Antialiased lines replace the alpha with their coverage (draw_line), anywhere from 0 to 128. */
	if (state->antialiasLines)
		flags |= RAST_VERTEX_ALPHA_NON_FULL;
	return flags;
}

u32 vertex_flags_rect(const VertexData *v0, const VertexData *v1)
{
	return vertex_flags(v0, false) | vertex_flags(v1, true);
}

u32 vertex_flags_triangle(const RasterizerState *state, const VertexData *v0, const VertexData *v1, const VertexData *v2)
{
	return vertex_flags(v0, state->shadeGouraud) | vertex_flags(v1, state->shadeGouraud) | vertex_flags(v2, true);
}

#define PIXELID_FLAGS(flags) ((flags) & RAST_OPTIMIZED_PIXELID)
#define SAMPLERID_FLAGS(flags) ((flags) & RAST_OPTIMIZED_SAMPLERID)
#define ALL_FLAGS(flags) ((flags) & (RAST_OPTIMIZED_PIXELID | RAST_OPTIMIZED_SAMPLERID))

static bool clut_alpha_full(RasterizerState *state)
{
	const SamplerID *samplerID;
	u32 count, alphaSum, alphaBits;
	bool onlyFull;

	/* We only need to check it once. */
	if (state->flags & RAST_CLUT_ALPHA_CHECKED)
		return !(state->flags & RAST_CLUT_ALPHA_NON_FULL);
	/* For now, let's keep things simple. */
	samplerID = &state->samplerID;
	if (samplerID->hasClutOffset || !samplerID->useSharedClut)
		return false;

	count = samplerID->texfmt == GE_TFMT_CLUT4 ? 16 : 256;
	if (samplerID->hasClutMask)
		count = MIN(count, ((samplerID->cached.clutFormat >> 8) & 0xFF) + 1);

	alphaSum = 0xFFFFFFFF;
	if (samplerID->clutfmt == GE_CMODE_32BIT_ABGR8888)
		CheckMask32((const u32 *)samplerID->cached.clut, count, &alphaSum);
	else
		CheckMask16((const u16 *)samplerID->cached.clut, count, &alphaSum);

	onlyFull = true;
	/* alphaSum ANDs every entry: alpha bits all entries share mean no entry has zero alpha. */
	alphaBits = 1;
	switch ((GEPaletteFormat)samplerID->clutfmt)
	{
	case GE_CMODE_16BIT_BGR5650:
		break;

	case GE_CMODE_16BIT_ABGR5551:
		alphaBits = alphaSum & 0x8000;
		onlyFull = alphaBits != 0;
		break;

	case GE_CMODE_16BIT_ABGR4444:
		alphaBits = alphaSum & 0xF000;
		onlyFull = alphaBits == 0xF000;
		break;

	case GE_CMODE_32BIT_ABGR8888:
		alphaBits = alphaSum & 0xFF000000;
		onlyFull = alphaBits == 0xFF000000;
		break;
	}

	/* Only the alpha bits count: a palette of white with alphas 0, 0x10, ... shares all its RGB bits but
	 * still contains zero (Ace Combat's subtitle glyphs). */
	if (alphaBits != 0)
		state->flags |= RAST_CLUT_ALPHA_NON_ZERO;
	if (!onlyFull)
		state->flags |= RAST_CLUT_ALPHA_NON_FULL;
	state->flags |= RAST_CLUT_ALPHA_CHECKED;

	return onlyFull;
}

static u32 detect_optimizations(RasterizerState *state)
{
	/* Note: all optimizations must be undoable. */
	u32 optimize = 0;
	const PixelFuncID *pixelID = &state->pixelID;
	const SamplerID *samplerID = &state->samplerID;

	bool alphaZero = !(state->flags & RAST_VERTEX_ALPHA_NON_ZERO);
	bool alphaFull = !(state->flags & RAST_VERTEX_ALPHA_NON_FULL);
	bool needTextureAlpha = state->enableTextures && samplerID->useTextureAlpha;

	if (!pixelID->clearMode)
	{
		bool alphaBlend = pixelID->alphaBlend || (state->flags & RAST_OPTIMIZED_BLEND_OFF);
		bool applyFog;

		if (needTextureAlpha && alphaBlend && alphaFull)
		{
			bool usesClut = (samplerID->texfmt & 4) != 0;

			if (usesClut && clut_alpha_full(state))
				needTextureAlpha = false;
		}

		if (alphaBlend && !needTextureAlpha)
		{
			PixelBlendFactor src = (PixelBlendFactor)pixelID->alphaBlendSrc;
			PixelBlendFactor dst = (PixelBlendFactor)pixelID->alphaBlendDst;

			if (state->flags & RAST_OPTIMIZED_BLEND_SRC)
				src = PIXEL_BLEND_SRCALPHA;
			if (state->flags & RAST_OPTIMIZED_BLEND_DST)
				dst = PIXEL_BLEND_INVSRCALPHA;

			/* Okay, we may be able to convert this to a fixed value. */
			if (alphaZero || alphaFull)
			{
				/* If it was already set and we still can, set it again. */
				if (src == PIXEL_BLEND_SRCALPHA)
					optimize |= RAST_OPTIMIZED_BLEND_SRC;
				if (dst == PIXEL_BLEND_INVSRCALPHA)
					optimize |= RAST_OPTIMIZED_BLEND_DST;
			}
			if (alphaFull && (src == PIXEL_BLEND_SRCALPHA || src == PIXEL_BLEND_ONE) && (dst == PIXEL_BLEND_INVSRCALPHA || dst == PIXEL_BLEND_ZERO))
				optimize |= RAST_OPTIMIZED_BLEND_OFF;
		}

		if (alphaBlend && (needTextureAlpha || !alphaFull))
		{
			/* Okay, we're blending, and we need to.  Are we alpha testing? */
			GEComparison alphaTestFunc = (GEComparison)pixelID->alphaTestFunc;
			PixelBlendFactor src, dst;

			if (state->flags & RAST_OPTIMIZED_ALPHATEST_OFF_NE)
				alphaTestFunc = GE_COMP_NOTEQUAL;
			if (state->flags & RAST_OPTIMIZED_ALPHATEST_OFF_GT)
				alphaTestFunc = GE_COMP_GREATER;
			if (state->flags & RAST_OPTIMIZED_ALPHATEST_ON)
				alphaTestFunc = GE_COMP_ALWAYS;

			src = (PixelBlendFactor)pixelID->alphaBlendSrc;
			dst = (PixelBlendFactor)pixelID->alphaBlendDst;
			if (state->flags & RAST_OPTIMIZED_BLEND_SRC)
				src = PIXEL_BLEND_SRCALPHA;
			if (state->flags & RAST_OPTIMIZED_BLEND_DST)
				dst = PIXEL_BLEND_INVSRCALPHA;

			if (alphaTestFunc == GE_COMP_ALWAYS && src == PIXEL_BLEND_SRCALPHA && dst == PIXEL_BLEND_INVSRCALPHA)
			{
				bool usesClut = (samplerID->texfmt & 4) != 0;
				bool couldHaveZeroTexAlpha = true;

				if (usesClut && clut_alpha_full(state))
					couldHaveZeroTexAlpha = false;
				if (state->flags & RAST_CLUT_ALPHA_NON_ZERO)
					couldHaveZeroTexAlpha = false;

				/* Blending is expensive, since we read the target.  Force alpha testing on.
				 * Not with dithering: the GE still adds the dither to a zero alpha pixel (Test Drive). */
				if (!pixelID->depthWrite && !pixelID->stencilTest && !pixelID->dithering && couldHaveZeroTexAlpha)
					optimize |= RAST_OPTIMIZED_ALPHATEST_ON;
			}
		}

		applyFog = pixelID->applyFog || (state->flags & RAST_OPTIMIZED_FOG_OFF);
		if (applyFog)
		{
			if (!(state->flags & RAST_VERTEX_HAS_FOG))
				optimize |= RAST_OPTIMIZED_FOG_OFF;
		}
	}

	if (state->enableTextures)
	{
		bool colorFull = !(state->flags & RAST_VERTEX_NON_FULL_WHITE);
		bool usesClut;

		if (colorFull && (!needTextureAlpha || alphaFull))
		{
			/* Modulate is common, sometimes even with a fixed color.  Replace is cheaper. */
			GETexFunc texFunc = (GETexFunc)samplerID->texFunc;

			if (state->flags & RAST_OPTIMIZED_TEXREPLACE)
				texFunc = GE_TEXFUNC_MODULATE;

			if (texFunc == GE_TEXFUNC_MODULATE)
				optimize |= RAST_OPTIMIZED_TEXREPLACE;
		}

		usesClut = (samplerID->texfmt & 4) != 0;
		if (usesClut && alphaFull && samplerID->useTextureAlpha)
		{
			GEComparison alphaTestFunc = (GEComparison)pixelID->alphaTestFunc;
			bool alphaTest;

			/* We optimize > 0 to != 0, so this is especially common. */
			if (state->flags & RAST_OPTIMIZED_ALPHATEST_OFF_NE)
				alphaTestFunc = GE_COMP_NOTEQUAL;
			/* > 16, 8, or similar are also very common. */
			if (state->flags & RAST_OPTIMIZED_ALPHATEST_OFF_GT)
				alphaTestFunc = GE_COMP_GREATER;
			if (state->flags & RAST_OPTIMIZED_ALPHATEST_ON)
				alphaTestFunc = GE_COMP_ALWAYS;

			alphaTest = (alphaTestFunc == GE_COMP_NOTEQUAL || alphaTestFunc == GE_COMP_GREATER) && pixelID->alphaTestRef < 0xFF && !state->pixelID.hasAlphaTestMask;
			if (alphaTest)
			{
				bool canSkipAlphaTest = clut_alpha_full(state);

				if ((state->flags & RAST_CLUT_ALPHA_NON_ZERO) && pixelID->alphaTestRef == 0)
					canSkipAlphaTest = true;
				if (canSkipAlphaTest)
					optimize |= alphaTestFunc == GE_COMP_NOTEQUAL ? RAST_OPTIMIZED_ALPHATEST_OFF_NE : RAST_OPTIMIZED_ALPHATEST_OFF_GT;
			}
		}
	}

	return optimize;
}

static void apply_optimizations(RasterizerState *state, u32 optimize)
{
	/* Check if we can compile the new funcs before replacing. */
	if (PIXELID_FLAGS(state->flags) != PIXELID_FLAGS(optimize))
	{
		bool canFull = !(state->flags & RAST_VERTEX_ALPHA_NON_FULL);

		PixelFuncID pixelID = state->pixelID;
		pixel_func_t drawPixel;

		if (optimize & RAST_OPTIMIZED_BLEND_OFF)
			pixelID.alphaBlend = false;
		else if (state->flags & RAST_OPTIMIZED_BLEND_OFF)
			pixelID.alphaBlend = true;
		if (optimize & RAST_OPTIMIZED_BLEND_SRC)
			pixelID.alphaBlendSrc = (canFull ? PIXEL_BLEND_ONE : PIXEL_BLEND_ZERO);
		else if (state->flags & RAST_OPTIMIZED_BLEND_SRC)
			pixelID.alphaBlendSrc = PIXEL_BLEND_SRCALPHA;
		if (optimize & RAST_OPTIMIZED_BLEND_DST)
			pixelID.alphaBlendDst = (canFull ? PIXEL_BLEND_ZERO : PIXEL_BLEND_ONE);
		else if (state->flags & RAST_OPTIMIZED_BLEND_DST)
			pixelID.alphaBlendDst = PIXEL_BLEND_INVSRCALPHA;
		if (optimize & RAST_OPTIMIZED_FOG_OFF)
			pixelID.applyFog = false;
		else if (state->flags & RAST_OPTIMIZED_FOG_OFF)
			pixelID.applyFog = true;
		if (optimize & (RAST_OPTIMIZED_ALPHATEST_OFF_NE | RAST_OPTIMIZED_ALPHATEST_OFF_GT))
			pixelID.alphaTestFunc = GE_COMP_ALWAYS;
		else if (state->flags & RAST_OPTIMIZED_ALPHATEST_OFF_NE)
			pixelID.alphaTestFunc = GE_COMP_NOTEQUAL;
		else if (state->flags & RAST_OPTIMIZED_ALPHATEST_OFF_GT)
			pixelID.alphaTestFunc = GE_COMP_GREATER;
		else if (optimize & RAST_OPTIMIZED_ALPHATEST_ON)
		{
			pixelID.alphaTestFunc = GE_COMP_NOTEQUAL;
			pixelID.alphaTestRef = 0;
			pixelID.hasAlphaTestMask = false;
		}
		else if (state->flags & RAST_OPTIMIZED_ALPHATEST_ON)
			pixelID.alphaTestFunc = GE_COMP_ALWAYS;

		drawPixel = pixel_func(&pixelID, NULL);
		/* Can't compile during runtime.  This failing is a bit of a problem when undoing... */
		if (drawPixel)
		{
			state->drawPixel = drawPixel;
			state->pixelID = pixelID;
			state->flags = (state->flags & ~RAST_OPTIMIZED_PIXELID) | PIXELID_FLAGS(optimize) | RAST_OPTIMIZED;
		}
	}

	if (SAMPLERID_FLAGS(state->flags) != SAMPLERID_FLAGS(optimize))
	{
		SamplerID samplerID = state->samplerID;
		sample_func_t linear, nearest;

		if (optimize & RAST_OPTIMIZED_TEXREPLACE)
			samplerID.texFunc = GE_TEXFUNC_REPLACE;
		else if (state->flags & RAST_OPTIMIZED_TEXREPLACE)
			samplerID.texFunc = GE_TEXFUNC_MODULATE;

		linear = sampler_linear_func(&samplerID, NULL);
		nearest = sampler_nearest_func(&samplerID, NULL);
		/* Can't compile during runtime.  This failing is a bit of a problem when undoing... */
		if (linear && nearest)
		{
			/* Since the definitions are the same, just force this setting using the func pointer. */
			if (g_Config.iTexFiltering == TEX_FILTER_FORCE_LINEAR)
			{
				state->nearest = linear;
				state->linear = linear;
			}
			else if (g_Config.iTexFiltering == TEX_FILTER_FORCE_NEAREST)
			{
				state->nearest = nearest;
				state->linear = nearest;
			}
			else
			{
				state->nearest = nearest;
				state->linear = linear;
			}
			state->samplerID = samplerID;
			state->flags = (state->flags & ~RAST_OPTIMIZED_SAMPLERID) | SAMPLERID_FLAGS(optimize) | RAST_OPTIMIZED;
		}
	}

	state->lastFlags = state->flags;
}

void optimize_raster_state(RasterizerState *state)
{
	u32 optimize;

	if (state->flags == state->lastFlags)
		return;

	optimize = detect_optimizations(state);

	/* If it was optimized before, just revert and don't churn. */
	if ((state->flags & RAST_OPTIMIZED) && ALL_FLAGS(state->flags) != ALL_FLAGS(optimize))
		optimize = 0;
	else if (optimize == 0 && !(state->flags & RAST_OPTIMIZED))
	{
		state->lastFlags = state->flags;
		return;
	}

	apply_optimizations(state, optimize);
}

/* Sometimes, a particular draw can do better than the overall state: copy is for that. */
static const RasterizerState *optimize_flat_state(const RasterizerState *state, RasterizerState *copy, const VertexData *v1)
{
	u32 optimize;

	*copy       = *state;
	copy->flags = (copy->flags & ~RAST_VERTEX_FLAT_RESET) | vertex_flags(v1, true);

	optimize = detect_optimizations(copy);
	if (ALL_FLAGS(copy->flags) == ALL_FLAGS(optimize))
		return state;
	apply_optimizations(copy, optimize);
	return copy;
}

static INLINE float max_float(float a, float b)
{
	return a < b ? b : a;
}

static INLINE s64 abs64(s64 x)
{
	return x < 0 ? -x : x;
}

static INLINE s64 max64(s64 a, s64 b)
{
	return a < b ? b : a;
}

/* The secondary color, which has no alpha. Color doubling applies to it too (gpu/probe exp86). */
static INLINE v4s secondary_color(const RasterizerState *state, u32 color)
{
	const v4s c = v4s_from_rgba(color & 0xFFFFFF);
	return state->enableTextures && state->samplerID.useColorDoubling ? v4s_shl(c, 1) : c;
}

typedef struct sampling_t
{
	int level;
	int frac;
	bool linear;
} sampling_t;

/* q is 1 / w at the pixel, as the GE interpolates it (uv_planes_t).
 * autoGrad: the largest UV plane gradient in texels per pixel, when there are planes (or negative). */
static INLINE sampling_t sampling_params(const RasterizerState *state, float ds, float dt, float q, float autoGrad)
{
	sampling_t sampling;
	/* With 4 bits of fraction */
	int detail;

	switch (state->texLevelMode)
	{
	case GE_TEXLEVEL_MODE_AUTO:
		if (autoGrad >= 0.0f)
		{
			/* The largest gradient of the s and t planes over the pixel's q, both through the float-bits
			 * log2, like slope mode (gpu/probe exp92-93). */
			detail = GELog16(autoGrad) - GELog16(q);
		}
		else
		{
			detail = GELog16(max_float(fabsf(ds * (1 << state->samplerID.width0Shift)), fabsf(dt * (1 << state->samplerID.height0Shift))));
		}
		break;
	case GE_TEXLEVEL_MODE_SLOPE:
		/* The GE takes the same float-bits log2 of q and of the slope, and adds a level (gpu/probe
		 * exp58-60, bit exact). */
		detail = 16 + GELog16(state->textureLodSlope) - GELog16(q);
		break;
	default:
		/* Unused value 3 operates the same as CONST. */
		detail = 0;
		break;
	}

	/* Add in the bias (used in all modes). */
	detail += state->texLevelOffset;

	sampling.level  = 0;
	sampling.frac   = 0;
	sampling.linear = detail > 0 ? state->minFilt : state->magFilt;
	if (detail > 0 && state->maxTexLevel > 0)
	{
		const int level = MIN(detail, state->maxTexLevel * 16);

		if (state->mipFilt)
		{
			sampling.level = level >> 4;
			sampling.frac  = level & 0xF;
		}
		else
		{
			/* Round up at 1.5. */
			sampling.level = (level + 8) >> 4;
		}
	}
	return sampling;
}

static INLINE v4s apply_texture(const RasterizerState *state, const sampling_t *sampling, float s, float t, v4s prim_color)
{
	const sample_func_t func = sampling->linear ? state->linear : state->nearest;
	return func(s, t, prim_color, state->texptr + sampling->level, state->texbufw + sampling->level, sampling->level, sampling->frac, &state->samplerID);
}

/* Four pixels, without those in the bits of skip */
static INLINE void apply_texture_quad(const RasterizerState *state, v4s *prim_color, int skip, const float *s, const float *t, const float *q, float autoGrad)
{
	const bool perPixel = state->texLevelMode == GE_TEXLEVEL_MODE_SLOPE || (state->texLevelMode == GE_TEXLEVEL_MODE_AUTO && autoGrad >= 0.0f);
	sampling_t sampling;
	int i;

	if (!perPixel)
	{
		/* Auto LOD takes the largest of all four UV derivatives (gpu/probe exp92, exact for affine mappings). */
		const float ds = max_float(fabsf(s[1] - s[0]), fabsf(s[2] - s[0]));
		const float dt = max_float(fabsf(t[1] - t[0]), fabsf(t[2] - t[0]));

		sampling = sampling_params(state, ds, dt, 0.0f, -1.0f);
	}

	for (i = 0; i < 4; i++)
	{
		if (skip & (1 << i))
			continue;
		if (perPixel)
			sampling = sampling_params(state, 0.0f, 0.0f, q[i], autoGrad);
		prim_color[i] = apply_texture(state, &sampling, s[i], t[i], prim_color[i]);
	}
}

/* The two pixels at each */
static INLINE v4s load_depth_quad(const u16 *upper, const u16 *lower)
{
#if PPSSPP_ARCH(SSE2)
	/* At any 16-bit alignment */
	u32 z0, z1;

	memcpy(&z0, upper, sizeof(z0));
	memcpy(&z1, lower, sizeof(z1));
	return _mm_unpacklo_epi16(_mm_unpacklo_epi32(_mm_cvtsi32_si128((int)z0), _mm_cvtsi32_si128((int)z1)), _mm_setzero_si128());
#else
	return v4s_set(upper[0], upper[1], lower[0], lower[1]);
#endif
}

/* The lanes of what fails are negative. */
static INLINE v4s depth_test_quad(v4s mask, unsigned int func, const u16 *row, int stride, v4s z)
{
	const v4s all = v4s_splat(-1);
	v4s refz;

	if (func == GE_COMP_ALWAYS)
		return mask;
	if (func == GE_COMP_NEVER)
		return all;

	refz = load_depth_quad(row, row + stride);
	switch (func)
	{
	case GE_COMP_EQUAL:
		return v4s_or(mask, v4s_sub(all, v4s_eq(z, refz)));
	case GE_COMP_NOTEQUAL:
		return v4s_or(mask, v4s_eq(z, refz));
	case GE_COMP_LESS:
		return v4s_or(mask, v4s_sub(all, v4s_gt(refz, z)));
	case GE_COMP_LEQUAL:
		return v4s_or(mask, v4s_gt(z, refz));
	case GE_COMP_GREATER:
		return v4s_or(mask, v4s_sub(all, v4s_gt(z, refz)));
	default:
		return v4s_or(mask, v4s_gt(refz, z));
	}
}

/* The plane the GE interpolates depth and Gouraud color with (gpu/probe exp36-41 for depth, exp54
 * for color, bit exact; color is screen-linear in transform mode too): the gradients are fixed
 * point with 14 fractional bits per subpixel, from the exact edge cross products and GESetupRecip,
 * and the plane is anchored at one vertex: the leftmost, unless the long edge (top to bottom)
 * is strictly the right side, then the rightmost. A pixel's value is the plane at its center, floored. */
typedef struct plane_t
{
	/* value << 14 at screen (0, 0) */
	s64 base;
	/* per subpixel, << 14 */
	s64 kx;
	s64 ky;
	/* the long edge is the right side: the GE walks rows right to left */
	bool rightAnchored;
} plane_t;

static INLINE s64 plane_at(const plane_t *plane, s64 x, s64 y)
{
	return GEWrapAdd(plane->base, GEWrapAdd(GEWrapMul(plane->kx, x), GEWrapMul(plane->ky, y))) >> 14;
}

/* One of a color's channels */
static INLINE int plane_u8_at(const plane_t *plane, s64 x, s64 y)
{
	const int value = (int)plane_at(plane, x, y);
	return value < 0 ? 0 : value > 255 ? 255 : value;
}

static INLINE bool above(const s64 *X, const s64 *Y, int a, int b)
{
	return Y[a] < Y[b] || (Y[a] == Y[b] && X[a] < X[b]);
}

static void compute_plane(plane_t *plane, const s64 *X, const s64 *Y, const s64 *Z)
{
	const s64 det = (X[1] - X[0]) * (Y[2] - Y[0]) - (X[2] - X[0]) * (Y[1] - Y[0]);
	int top    = 0;
	int mid    = 1;
	int bot    = 2;
	int anchor = 0;
	s64 dz1, dz2, nx, ny, q, cross;
	int e, i, swap;

	plane->kx            = 0;
	plane->ky            = 0;
	plane->rightAnchored = false;
	if (det == 0)
	{
		plane->base = GEWrapMul(Z[0], 1 << 14);
		return;
	}

	/* Garbage values (out of range UVs) wrap like they would on the GE's own adders. */
	dz1 = GEWrapSub(Z[1], Z[0]);
	dz2 = GEWrapSub(Z[2], Z[0]);
	nx  = GEWrapSub(GEWrapMul(dz1, Y[2] - Y[0]), GEWrapMul(dz2, Y[1] - Y[0]));
	ny  = GEWrapSub(GEWrapMul(dz2, X[1] - X[0]), GEWrapMul(dz1, X[2] - X[0]));
	q   = GESetupRecip((u64)abs64(det), &e);
	if (det < 0)
		q = -q;
	/* n / det * 2^14, as floor(n * q / 2^(e + 2)). */
	plane->kx = GEWrapMul(nx, q) >> (e + 2);
	plane->ky = GEWrapMul(ny, q) >> (e + 2);

	if (above(X, Y, mid, top))
	{
		swap = mid;
		mid  = top;
		top  = swap;
	}
	if (above(X, Y, bot, mid))
	{
		swap = bot;
		bot  = mid;
		mid  = swap;
	}
	if (above(X, Y, mid, top))
	{
		swap = mid;
		mid  = top;
		top  = swap;
	}
	cross = (X[bot] - X[top]) * (Y[mid] - Y[top]) - (Y[bot] - Y[top]) * (X[mid] - X[top]);
	if (cross > 0 && Y[top] != Y[mid] && Y[mid] != Y[bot])
	{
		plane->rightAnchored = true;
		for (i = 1; i < 3; i++)
			if (X[i] > X[anchor] || (X[i] == X[anchor] && Y[i] < Y[anchor]))
				anchor = i;
	}
	else
	{
		for (i = 1; i < 3; i++)
			if (X[i] < X[anchor] || (X[i] == X[anchor] && Y[i] < Y[anchor]))
				anchor = i;
	}
	plane->base = GEWrapSub(GEWrapSub(GEWrapMul(Z[anchor], 1 << 14), GEWrapMul(plane->kx, X[anchor])), GEWrapMul(plane->ky, Y[anchor]));
}

/* Planes for the channels of a color (8 bits per channel, packed as in VertexData) */
static void compute_color_planes(plane_t *planes, int channels, const s64 *X, const s64 *Y, u32 c0, u32 c1, u32 c2)
{
	s64 C[3];
	int i;

	for (i = 0; i < channels; i++)
	{
		C[0] = (c0 >> (i * 8)) & 0xFF;
		C[1] = (c1 >> (i * 8)) & 0xFF;
		C[2] = (c2 >> (i * 8)) & 0xFF;
		compute_plane(&planes[i], X, Y, C);
	}
}

/* Perspective texture coordinates as the GE interpolates them (gpu/probe exp55-56, bit exact at 1/16
 * texel): per vertex q = 1/w with the GE's reciprocal and s = u * q, as float24s. s, t and q each become
 * 15-bit integers at the largest exponent of the three vertices, go through the same plane as depth,
 * and a pixel's u is s * 1/q, again with the GE's reciprocal (GEUVProduct). */
enum {
	UV_S,
	UV_T,
	UV_Q
};

typedef struct uv_planes_t
{
	/* Of s, t and q */
	plane_t planes[3];
	/* 2^-shift: a plane value times this is ldexp(value, -shift) to the bit, since scaling by
	 * a power of two is exact (the shifts keep it far from the denormals), without the libm call
	 * per pixel. */
	double scales[3];
	bool valid;
} uv_planes_t;

/* The exponent of what was a float, never denormal as a double */
static int exponent_of(double d)
{
	u64 bits;
	int exp;

	memcpy(&bits, &d, sizeof(bits));
	exp = (int)(bits >> 52) & 0x7FF;
	if (exp == 0x7FF)
		return (bits << 12) ? INT_MIN : INT_MAX;
	return exp - 1023;
}

static int shared_shift(const double *v, int count)
{
	int e = INT_MIN;
	int i;

	for (i = 0; i < count; i++)
	{
		if (v[i] != 0.0)
		{
			const int exp = exponent_of(v[i]);
			e = MAX(e, exp);
		}
	}
	return e == INT_MIN ? 0 : 14 - e;
}

/* s, t and q at three screen points */
static void compute_uv_planes_stq(uv_planes_t *uv, const s64 *X, const s64 *Y, double stq[3][3])
{
	int c, i;

	for (c = 0; c < 3; c++)
	{
		const int shift = shared_shift(stq[c], 3);
		s64 V[3];

		for (i = 0; i < 3; i++)
			V[i] = GEToInt64(ldexp(stq[c][i], shift));
		compute_plane(&uv->planes[c], X, Y, V);
		uv->scales[c] = ldexp(1.0, -shift);
	}
	uv->valid = true;
}

/* s, t and q of one of a primitive's vertices. A w of 1 (through mode) leaves u and v as they are. With texture
 * projection, q is the texture matrix's, and u and v come out divided by it (gpu/probe exp64). */
static bool compute_stq(double *s, double *t, double *q, const VertexData *v, bool textureProj)
{
	const float w24 = TruncateToFloat24(v->clipw);
	double r;

	if (!(w24 > 0.0f) || !GEIsFinite(w24))
		return false;
	r  = GERecip(w24);
	*s = ProductToFloat24((double)TruncateToFloat24(v->tex[0]) * r);
	*t = ProductToFloat24((double)TruncateToFloat24(v->tex[1]) * r);
	*q = textureProj ? ProductToFloat24((double)TruncateToFloat24(v->tex[2]) * r) : r;
	return true;
}

static void compute_uv_planes(uv_planes_t *uv, const s64 *X, const s64 *Y, const VertexData *const *v, bool textureProj)
{
	double stq[3][3];
	int i;

	uv->valid = false;
	for (i = 0; i < 3; i++)
		if (!compute_stq(&stq[UV_S][i], &stq[UV_T][i], &stq[UV_Q][i], v[i], textureProj))
			return;
	compute_uv_planes_stq(uv, X, Y, stq);
}

static INLINE double plane_gradient(const plane_t *plane, double scale)
{
	const s64 k = max64(abs64(plane->kx), abs64(plane->ky));
	return k == 0 ? 0.0 : (double)k * ((double)SCREEN_SCALE_FACTOR / 16384.0) * scale;
}

/* The largest of the s and t planes' gradients, in texels per pixel (auto mip level selection).
 * inTexels: the planes hold texel coordinates (through-mode triangles) rather than normalized ones. */
static float uv_plane_gradient(const uv_planes_t *uv, const RasterizerState *state, bool inTexels)
{
	double gs, gt;

	if (!uv->valid)
		return -1.0f;
	gs = plane_gradient(&uv->planes[UV_S], uv->scales[UV_S]);
	gt = plane_gradient(&uv->planes[UV_T], uv->scales[UV_T]);
	if (!inTexels)
	{
		gs *= 1 << state->samplerID.width0Shift;
		gt *= 1 << state->samplerID.height0Shift;
	}
	return (float)(gs < gt ? gt : gs);
}

static INLINE float uv_plane_at(const uv_planes_t *uv, int component, s64 x, s64 y)
{
	return TruncateToFloat24((float)((double)plane_at(&uv->planes[component], x, y) * uv->scales[component]));
}

/* For four pixels, the first with its center there */
static INLINE void texture_coords_quad(const uv_planes_t *uv, s64 centerX, s64 centerY, float *s, float *t, float *q)
{
	int i;

	for (i = 0; i < 4; i++)
	{
		const s64 x = centerX + (i & 1) * SCREEN_SCALE_FACTOR;
		const s64 y = centerY + (i >> 1) * SCREEN_SCALE_FACTOR;

		q[i] = uv_plane_at(uv, UV_Q, x, y);
		s[i] = 0.0f;
		t[i] = 0.0f;
		if (q[i] > 0.0f)
		{
			const double r = GERecip(q[i]);

			s[i] = GEUVProduct((double)uv_plane_at(uv, UV_S, x, y) * r);
			t[i] = GEUVProduct((double)uv_plane_at(uv, UV_T, x, y) * r);
		}
	}
}

/* Between two vertices, for where there are no planes. Note that for environment mapping, texture coordinates
 * have been calculated during lighting. */
static void texture_coords_between(const VertexData *v0, const VertexData *v1, float p, bool textureProj, float *s, float *t)
{
	const float wq0     = p * (1.0f / v0->clipw);
	const float wq1     = (1.0f - p) * (1.0f / v1->clipw);
	const float q_recip = 1.0f / (textureProj ? v0->tex[2] * wq0 + v1->tex[2] * wq1 : wq0 + wq1);

	*s = (v0->tex[0] * wq0 + v1->tex[0] * wq1) * q_recip;
	*t = (v0->tex[1] * wq0 + v1->tex[1] * wq1) * q_recip;
}

/* A triangle's edges: number k is the one opposite vertex k, from vertex k + 1 to k + 2. The weights are positive
 * inside, with the bias. */
typedef struct edges_t
{
	/* Per subpixel, and at (0, 0) */
	s64 kx[3];
	s64 ky[3];
	s64 base[3];
	int bias[3];
} edges_t;

static bool is_right_side_or_flat_bottom_line(const ScreenCoords *vertex, const ScreenCoords *line1, const ScreenCoords *line2)
{
	s64 dy, lhs, rhs;

	/* just check if vertex is above us => bottom line parallel to x-axis */
	if (line1->y == line2->y)
		return vertex->y < line1->y;

	/* check if vertex is on our left => right side
	 * Exactly: a truncating divide put a vertex 0.2 subpixels left of the line on it, so a pixel center
	 * on such a thin triangle's right edge counted as inside (Peace Walker ULUS10509). */
	dy  = line2->y - line1->y;
	lhs = (s64)(vertex->x - line1->x) * dy;
	rhs = (s64)(line2->x - line1->x) * (vertex->y - line1->y);
	return dy > 0 ? lhs < rhs : lhs > rhs;
}

static void compute_edges(edges_t *edges, const VertexData *const *v)
{
	int k;

	for (k = 0; k < 3; k++)
	{
		const ScreenCoords *a = &v[(k + 1) % 3]->screenpos;
		const ScreenCoords *b = &v[(k + 2) % 3]->screenpos;

		edges->kx[k]   = a->y - b->y;
		edges->ky[k]   = b->x - a->x;
		edges->base[k] = (s64)b->y * a->x - (s64)b->x * a->y;
		edges->bias[k] = is_right_side_or_flat_bottom_line(&v[k]->screenpos, a, b) ? -1 : 0;
	}
}

static INLINE bool edge_inside(const edges_t *edges, int k, s64 x, s64 y)
{
	return edges->kx[k] * x + edges->ky[k] * y + edges->base[k] + edges->bias[k] >= 0;
}

static INLINE bool covered_at(const edges_t *edges, s64 x, s64 y)
{
	return edge_inside(edges, 0, x, y) && edge_inside(edges, 1, x, y) && edge_inside(edges, 2, x, y);
}

/* The q the mip level comes from: the GE picks it once per span of four pixels in a row, at the span's
 * second pixel in the direction it walks the row, or when that one is outside the triangle, at the
 * span's first pixel inside. Left to right that's x = 4k + 1; right to left (when the long edge is the
 * right side, as for the plane anchor) 4k + 2 (gpu/probe exp93, exp103-106). quadX is the quad's left
 * column in drawing coordinates, centerX/Y its first pixel's center in screen subpixels. */
static void lod_q_quad(const uv_planes_t *uv, const edges_t *edges, s64 centerX, s64 centerY, int quadX, float *q)
{
	const bool rtl = uv->planes[UV_Q].rightAnchored;
	int i, j;

	for (i = 0; i < 4; i++)
	{
		const s64 y     = centerY + (i >> 1) * SCREEN_SCALE_FACTOR;
		const int spanX = (quadX + (i & 1)) & ~3;
		int pick        = spanX + (rtl ? 2 : 1);

		if (!covered_at(edges, centerX + (pick - quadX) * SCREEN_SCALE_FACTOR, y))
		{
			for (j = 0; j < 4; j++)
			{
				const int c = rtl ? spanX + 3 - j : spanX + j;

				if (covered_at(edges, centerX + (c - quadX) * SCREEN_SCALE_FACTOR, y))
				{
					pick = c;
					break;
				}
			}
		}
		q[i] = uv_plane_at(uv, UV_Q, centerX + (pick - quadX) * SCREEN_SCALE_FACTOR, y);
	}
}

/* Where the planes aren't valid: from the edges' weights. wsum_recip is 1 over their sum. Returns 1 / w for the
 * mip level's slope mode. */
static float texture_coords_from_weights(const RasterizerState *state, const VertexData *const *v, const v4s *w, float wsum_recip, float *s, float *t)
{
	s32 weights[3][4];
	float q[3];
	int i, k;

	for (k = 0; k < 3; k++)
	{
		v4s_store(weights[k], w[k]);
		q[k] = state->throughMode ? 1.0f : 1.0f / v[k]->clipw;
	}

	for (i = 0; i < 4; i++)
	{
		const float wq0 = (float)weights[0][i] * q[0];
		const float wq1 = (float)weights[1][i] * q[1];
		const float wq2 = (float)weights[2][i] * q[2];
		float recip;

		/* Texture coordinate interpolation must definitely be perspective-correct. */
		if (state->throughMode)
			recip = wsum_recip;
		else if (state->textureProj)
			recip = 1.0f / (wq0 * v[0]->tex[2] + wq1 * v[1]->tex[2] + wq2 * v[2]->tex[2]);
		else
			recip = 1.0f / (wq0 + wq1 + wq2);
		s[i] = (wq0 * v[0]->tex[0] + wq1 * v[1]->tex[0] + wq2 * v[2]->tex[0]) * recip;
		t[i] = (wq0 * v[0]->tex[1] + wq1 * v[1]->tex[1] + wq2 * v[2]->tex[1]) * recip;
	}

	return 1.0f / ((v[0]->clipw * weights[0][0] + v[1]->clipw * weights[1][0] + v[2]->clipw * weights[2][0]) * wsum_recip);
}

/* A very tall triangle's long edge (top to bottom vertex): when 3 dy > 2^17 (in subpixels), the first pixel
 * of each 4-pixel span (for a left edge, the last for a right edge) is inside it when any of the span is
 * (gpu/probe exp131-135). Returns that edge, or -1. */
static int find_snap_edge(const VertexData *const *v, bool *left)
{
	int top = 0;
	int bot = 0;
	int i, third;
	s64 dy, ex;

	for (i = 1; i < 3; i++)
	{
		if (v[i]->screenpos.y < v[top]->screenpos.y)
			top = i;
		/* On a tie for the bottom, the long edge ends at the left one (gpu/probe exp131). */
		if (v[i]->screenpos.y > v[bot]->screenpos.y || (v[i]->screenpos.y == v[bot]->screenpos.y && v[i]->screenpos.x < v[bot]->screenpos.x))
			bot = i;
	}
	dy = (s64)v[bot]->screenpos.y - v[top]->screenpos.y;
	if (top == bot || 3 * dy <= (1 << 17))
		return -1;

	third = 3 - top - bot;
	/* Left edge when the third vertex is to the right of the long edge at its height. */
	ex    = (s64)(v[bot]->screenpos.x - v[top]->screenpos.x) * (v[third]->screenpos.y - v[top]->screenpos.y);
	*left = (s64)(v[third]->screenpos.x - v[top]->screenpos.x) * dy > ex;
	return third;
}

/* The mask of four pixels of a triangle with such an edge */
static v4s snap_mask(const edges_t *edges, int snapEdge, bool snapLeft, s64 centerX, s64 centerY, int quadX, v4s scissor)
{
	s32 mask[4];
	int i, k;

	for (i = 0; i < 4; i++)
	{
		const s64 x     = centerX + (i & 1) * SCREEN_SCALE_FACTOR;
		const s64 y     = centerY + (i >> 1) * SCREEN_SCALE_FACTOR;
		const int px    = quadX + (i & 1);
		/* Only the span's first pixel (left edge) or last (right edge) takes the edge at the other end. */
		const int spanX = snapLeft ? ((px & 3) == 0 ? (px | 3) : px) : ((px & 3) == 3 ? (px & ~3) : px);
		const s64 xs    = x + (s64)(spanX - px) * SCREEN_SCALE_FACTOR;
		bool inside     = true;

		for (k = 0; k < 3; k++)
			inside = inside && edge_inside(edges, k, k == snapEdge ? xs : x, y);
		mask[i] = inside ? 0 : -1;
	}
	return v4s_or(v4s_load(mask), scissor);
}

/* Which part of a row an edge leaves, from its weights at minX, and step for each two pixels */
static INLINE void narrow_row(v4s w, int step, s64 minX, s64 *rowMinX, s64 *rowMaxX)
{
	const int highest = v4s_highest(w);

	if (highest < 0)
	{
		if (step > 0)
		{
			const int steps = -highest / step;
			*rowMinX = max64(*rowMinX, minX + (s64)steps * SCREEN_SCALE_FACTOR * 2);
		}
		else
			*rowMinX = *rowMaxX + 1;
	}
	else if (step < 0)
	{
		const int steps = -highest / step + 1;
		const s64 last  = minX + (s64)steps * SCREEN_SCALE_FACTOR * 2;
		*rowMaxX = MIN(*rowMaxX, last);
	}
}

static FORCE_INLINE void draw_triangle_slice(bool clearMode, const VertexData *const *v, const BinCoords *range, const RasterizerState *state)
{
	const PixelFuncID *pixelID = &state->pixelID;
	const VertexData *v0       = v[0];
	const VertexData *v1       = v[1];
	const VertexData *v2       = v[2];
	const s64 minX             = range->x1;
	const s64 maxX             = range->x2;
	const s64 maxY             = range->y2;
	const u32 stepSize         = SCREEN_SCALE_FACTOR * 2;
	/* The q of the pixels that count, for picking the mip level's (lod_q_quad), when it matters. */
	const bool lodUsesQ        = state->texLevelMode != GE_TEXLEVEL_MODE_CONST && (state->maxTexLevel > 0 || state->minFilt != state->magFilt);
	/* All the z values are the same, no interpolation required.
	 * This is common, and when we interpolate, we lose accuracy. */
	const bool flatZ           = v0->screenpos.z == v1->screenpos.z && v0->screenpos.z == v2->screenpos.z;
	const bool flatColor0      = !state->shadeGouraud || (v0->color0 == v1->color0 && v0->color0 == v2->color0);
	const bool flatColor1      = !state->shadeGouraud || (v0->color1 == v1->color1 && v0->color1 == v2->color1);
	const bool noFog           = clearMode || !pixelID->applyFog
			|| (v0->fogdepth >= 255.0f / 256.0f && v1->fogdepth >= 255.0f / 256.0f && v2->fogdepth >= 255.0f / 256.0f);
	const bool doubleColor1    = state->enableTextures && state->samplerID.useColorDoubling;
	const v4s v2_c0            = v4s_from_rgba(v2->color0);
	const v4s v2_c1            = secondary_color(state, v2->color1);
	const v4s minz             = v4s_splat(pixelID->cached.minz);
	const v4s maxz             = v4s_splat(pixelID->cached.maxz);
	const v4s scissor_step     = v4s_set(0, -(SCREEN_SCALE_FACTOR * 2), 0, -(SCREEN_SCALE_FACTOR * 2));
	bool snapLeft              = false;
	const int snapEdge         = find_snap_edge(v, &snapLeft);
	plane_t depthPlane, fogPlane, color0Planes[4], color1Planes[3];
	uv_planes_t uvPlanes;
	edges_t edges;
	s64 X[3], Y[3], Z[3];
	/* The weights of the edges for four pixels at the start of a row, and what's added for the next two */
	v4s bias[3], w_base[3], stepX[3], stepY[3];
	int stepsX[3];
	float wsum_recip = 0.0f;
	float autoGrad;
	s64 curX, curY;
	int i, k;

	if (pixelID->applyDepthRange && flatZ && (v0->screenpos.z < pixelID->cached.minz || v0->screenpos.z > pixelID->cached.maxz))
		return;

	for (k = 0; k < 3; k++)
	{
		X[k] = v[k]->screenpos.x;
		Y[k] = v[k]->screenpos.y;
		Z[k] = v[k]->screenpos.z;
	}

	compute_edges(&edges, v);
	for (k = 0; k < 3; k++)
	{
		/* Start at pixel centers. The GE samples exactly there, with left and top edges inclusive (gpu/probe).
		 * All of these wrap at 32 bits. */
		const u32 kx = (u32)edges.kx[k];
		const u32 ky = (u32)edges.ky[k];
		const u32 w  = kx * (u32)(range->x1 + SCREEN_SCALE_FACTOR / 2) + ky * (u32)(range->y1 + SCREEN_SCALE_FACTOR / 2) + (u32)edges.base[k];

		w_base[k] = v4s_add(v4s_splat((s32)w), v4s_set(0, (s32)(kx * SCREEN_SCALE_FACTOR), (s32)(ky * SCREEN_SCALE_FACTOR), (s32)((kx + ky) * SCREEN_SCALE_FACTOR)));
		stepsX[k] = (s32)(kx * stepSize);
		stepX[k]  = v4s_splat(stepsX[k]);
		stepY[k]  = v4s_splat((s32)(ky * stepSize));
		bias[k]   = v4s_splat(edges.bias[k]);
	}

	if (!flatZ)
		compute_plane(&depthPlane, X, Y, Z);
	/* Through mode too, where w is 1 (gpu/probe exp73). */
	uvPlanes.valid = false;
	if (state->enableTextures)
	{
		compute_uv_planes(&uvPlanes, X, Y, v, state->textureProj && !state->throughMode);
		if (!uvPlanes.valid)
		{
			/* The sum of weights should remain constant as we move toward/away from the edges. */
			const v4s wsum = v4s_add(w_base[0], v4s_add(w_base[1], w_base[2]));
			wsum_recip = 1.0f / (float)v4s_lane(wsum, 0);
		}
	}
	autoGrad = uv_plane_gradient(&uvPlanes, state, state->throughMode);
	if (!noFog)
	{
		/* The 8-bit fog of each vertex through the depth plane, like Gouraud color (gpu/probe exp21). */
		s64 F[3];

		for (k = 0; k < 3; k++)
			F[k] = GEFogFactor(v[k]->fogdepth);
		compute_plane(&fogPlane, X, Y, F);
	}
	if (!flatColor0)
		compute_color_planes(color0Planes, 4, X, Y, v0->color0, v1->color0, v2->color0);
	if (!flatColor1)
		compute_color_planes(color1Planes, 3, X, Y, v0->color1, v1->color1, v2->color1);

	for (curY = range->y1; curY <= maxY; curY += stepSize)
	{
		DrawingCoords p         = screen_to_drawing(range->x1, (int)curY);
		s64 rowMinX             = minX;
		s64 rowMaxX             = maxX;
		/* TODO: Maybe we can clip the edges instead? */
		const int scissorYPlus1 = curY + SCREEN_SCALE_FACTOR > maxY ? -1 : 0;
		const s64 centerY       = curY + SCREEN_SCALE_FACTOR / 2;
		v4s scissor_mask, w[3];
		int skipX, scissorXPlus1;

		/* A snapping edge can light pixels up to three past it. */
		for (k = 0; k < 3; k++)
			if (snapEdge != k)
				narrow_row(w_base[k], stepsX[k], minX, &rowMinX, &rowMaxX);

		skipX = (int)((rowMinX - minX) / (SCREEN_SCALE_FACTOR * 2));
		for (k = 0; k < 3; k++)
		{
			w[k]      = v4s_add(w_base[k], v4s_splat((s32)((u32)stepsX[k] * (u32)skipX)));
			w_base[k] = v4s_add(w_base[k], stepY[k]);
		}
		p.x = (p.x + 2 * skipX) & 0x3FF;

		scissorXPlus1 = (int)(rowMaxX - rowMinX - SCREEN_SCALE_FACTOR);
		scissor_mask  = v4s_set(0, scissorXPlus1, scissorYPlus1, scissorXPlus1 | scissorYPlus1);

		for (curX = rowMinX; curX <= rowMaxX; curX += stepSize,
				w[0]         = v4s_add(w[0], stepX[0]),
				w[1]         = v4s_add(w[1], stepX[1]),
				w[2]         = v4s_add(w[2], stepX[2]),
				scissor_mask = v4s_add(scissor_mask, scissor_step),
				p.x          = (p.x + 2) & 0x3FF)
		{
			const s64 centerX = curX + SCREEN_SCALE_FACTOR / 2;
			v4s prim_color[4], sec_color[4];
			v4s mask, z;
			s32 depths[4];
			/* A bit for each pixel that isn't drawn */
			int skip;

			/* If p is on or inside all edges, render pixel */
			if (snapEdge >= 0)
				mask = snap_mask(&edges, snapEdge, snapLeft, centerX, centerY, p.x, scissor_mask);
			else
				mask = v4s_or(v4s_or(v4s_add(w[0], bias[0]), v4s_or(v4s_add(w[1], bias[1]), v4s_add(w[2], bias[2]))), scissor_mask);
			skip = v4s_signs(mask);
			if (skip == 15)
				continue;

			if (flatZ)
				z = v4s_splat(v2->screenpos.z);
			else
			{
				/* The GE's fixed point depth plane at the four pixel centers. */
				const s64 z00 = depthPlane.base + depthPlane.kx * centerX + depthPlane.ky * centerY;
				const s64 dx  = depthPlane.kx * SCREEN_SCALE_FACTOR;
				const s64 dy  = depthPlane.ky * SCREEN_SCALE_FACTOR;

				/* A value floored below 0 (next to an edge of z = 0 vertices) is 0 (gpu/probe exp148). */
				z = v4s_set((int)(z00 >> 14), (int)((z00 + dx) >> 14), (int)((z00 + dy) >> 14), (int)((z00 + dx + dy) >> 14));
				z = v4s_max(z, v4s_splat(0));
			}

			if (pixelID->earlyZChecks)
			{
				if (pixelID->applyDepthRange)
					mask = v4s_or(mask, v4s_or(v4s_gt(minz, z), v4s_gt(z, maxz)));
				mask = depth_test_quad(mask, pixelID->depthTestFunc, depthbuf.as16 + p.x + p.y * pixelID->cached.depthbufStride, pixelID->cached.depthbufStride, z);
				skip = v4s_signs(mask);
				if (skip == 15)
					continue;
			}

			/* Color interpolation is not perspective corrected on the PSP. */
			for (i = 0; i < 4; i++)
			{
				const s64 x = centerX + (i & 1) * SCREEN_SCALE_FACTOR;
				const s64 y = centerY + (i >> 1) * SCREEN_SCALE_FACTOR;

				prim_color[i] = v2_c0;
				sec_color[i]  = v2_c1;
				if (skip & (1 << i))
					continue;
				if (!flatColor0)
					prim_color[i] = v4s_set(plane_u8_at(&color0Planes[0], x, y), plane_u8_at(&color0Planes[1], x, y),
							plane_u8_at(&color0Planes[2], x, y), plane_u8_at(&color0Planes[3], x, y));
				if (!flatColor1)
				{
					sec_color[i] = v4s_set(plane_u8_at(&color1Planes[0], x, y), plane_u8_at(&color1Planes[1], x, y),
							plane_u8_at(&color1Planes[2], x, y), 0);
					if (doubleColor1)
						sec_color[i] = v4s_shl(sec_color[i], 1);
				}
			}

			if (state->enableTextures && !clearMode)
			{
				float s[4], t[4], q[4];

				if (uvPlanes.valid)
				{
					texture_coords_quad(&uvPlanes, centerX, centerY, s, t, q);
					if (lodUsesQ && !state->throughMode)
						lod_q_quad(&uvPlanes, &edges, centerX, centerY, p.x, q);
				}
				else
				{
					const float recip = texture_coords_from_weights(state, v, w, wsum_recip, s, t);

					for (i = 0; i < 4; i++)
						q[i] = state->texLevelMode == GE_TEXLEVEL_MODE_SLOPE ? recip : 1.0f;
				}
				if (state->throughMode)
				{
					/* For levels > 0, mipmapping is always based on level 0.  Simpler to scale first. */
					for (i = 0; i < 4; i++)
					{
						s[i] *= 1.0f / (float)(1 << state->samplerID.width0Shift);
						t[i] *= 1.0f / (float)(1 << state->samplerID.height0Shift);
					}
				}
				apply_texture_quad(state, prim_color, skip, s, t, q, autoGrad);
			}

			v4s_store(depths, z);
			for (i = 0; i < 4; i++)
			{
				int fog = 255;

				if (skip & (1 << i))
					continue;
				if (!clearMode)
					prim_color[i] = v4s_add(prim_color[i], sec_color[i]);
				if (!noFog)
					fog = plane_u8_at(&fogPlane, centerX + (i & 1) * SCREEN_SCALE_FACTOR, centerY + (i >> 1) * SCREEN_SCALE_FACTOR);
				state->drawPixel(p.x + (i & 1), p.y + (i >> 1), depths[i], fog, prim_color[i], pixelID);
			}
		}
	}
}

static void draw_triangle_clear(const VertexData *const *v, const BinCoords *range, const RasterizerState *state)
{
	draw_triangle_slice(true, v, range, state);
}

static void draw_triangle_normal(const VertexData *const *v, const BinCoords *range, const RasterizerState *state)
{
	draw_triangle_slice(false, v, range, state);
}

void draw_triangle(const VertexData *v0, const VertexData *v1, const VertexData *v2, const BinCoords *range, const RasterizerState *state)
{
	const VertexData *v[3];

	v[0] = v0;
	v[1] = v1;
	v[2] = v2;
	if (state->pixelID.clearMode)
		draw_triangle_clear(v, range, state);
	else
		draw_triangle_normal(v, range, state);
}

/* The GE interpolates sprite UVs with the same planes as triangles, from three corners whose s, t and q
 * it takes component by component from the two vertices: s from the vertex that supplies the corner's
 * x, t from the one that supplies its y (swapped for a rotated sprite, drawn bottom left to top right
 * or top right to bottom left), and q from the one that supplies its x. So different w at the two
 * vertices bend the mapping (gpu/probe exp57, exp122, exp129). The corners are top left, top right
 * and bottom left, or for bottom left to top right, bottom left, top right and bottom right, which
 * anchors that plane at the bottom left. Texture projection is not handled here, those always turn into triangles. */
static void compute_sprite_uv_planes(uv_planes_t *uv, const RasterizerState *state, const VertexData *v0, const VertexData *v1)
{
	const bool right           = v0->screenpos.x < v1->screenpos.x;
	const bool down            = v0->screenpos.y < v1->screenpos.y;
	const bool swapST          = right != down;
	const bool bottomLeftFirst = right && !down;
	const s64 leftX            = MIN(v0->screenpos.x, v1->screenpos.x);
	const s64 rightX           = MAX(v0->screenpos.x, v1->screenpos.x);
	const s64 topY             = MIN(v0->screenpos.y, v1->screenpos.y);
	const s64 bottomY          = MAX(v0->screenpos.y, v1->screenpos.y);
	double S[2], T[2], Q[2];
	double stq[3][3];
	s64 X[3], Y[3];
	int k;

	for (k = 0; k < 2; k++)
	{
		const VertexData *v = k == 0 ? v0 : v1;
		float s             = v->tex[0];
		float t             = v->tex[1];

		Q[k] = 1.0;
		if (state->throughMode)
		{
			/* For levels > 0, mipmapping is always based on level 0.  Simpler to scale first. */
			s *= 1.0f / (float)(1 << state->samplerID.width0Shift);
			t *= 1.0f / (float)(1 << state->samplerID.height0Shift);
		}
		else
			Q[k] = GERecip(TruncateToFloat24(v->clipw));
		S[k] = ProductToFloat24((double)TruncateToFloat24(s) * Q[k]);
		T[k] = ProductToFloat24((double)TruncateToFloat24(t) * Q[k]);
	}

	X[0] = leftX;
	X[1] = rightX;
	X[2] = bottomLeftFirst ? rightX : leftX;
	Y[0] = bottomLeftFirst ? bottomY : topY;
	Y[1] = topY;
	Y[2] = bottomY;
	for (k = 0; k < 3; k++)
	{
		const int xs = X[k] == v0->screenpos.x ? 0 : 1;
		const int ys = Y[k] == v0->screenpos.y ? 0 : 1;

		stq[UV_S][k] = S[swapST ? ys : xs];
		stq[UV_T][k] = T[swapST ? xs : ys];
		stq[UV_Q][k] = Q[xs];
	}
	compute_uv_planes_stq(uv, X, Y, stq);
}

void draw_rectangle(const VertexData *v0, const VertexData *v1, const BinCoords *range, const RasterizerState *rastState)
{
	const int entireX1 = MIN(v0->screenpos.x, v1->screenpos.x);
	const int entireY1 = MIN(v0->screenpos.y, v1->screenpos.y);
	const int entireX2 = MAX(v0->screenpos.x, v1->screenpos.x) - 1;
	const int entireY2 = MAX(v0->screenpos.y, v1->screenpos.y) - 1;
	/* Pixel centers are at 16k + 7 here. The GE's sprite edges (gpu/probe): the first column is
	 * (x1 + 6) >> 4, the first row (y1 + 7) >> 4, and both end at (x2 + 7) >> 4, exclusive. */
	int minX           = MAX(entireX1 & ~(SCREEN_SCALE_FACTOR - 1), range->x1) | (SCREEN_SCALE_FACTOR / 2 - 1);
	int minY           = MAX(entireY1 & ~(SCREEN_SCALE_FACTOR - 1), range->y1) | (SCREEN_SCALE_FACTOR / 2 - 1);
	const int maxX     = MIN(entireX2 - 1, range->x2);
	const int maxY     = MIN(entireY2 - 1, range->y2);
	/* A sprite drawn bottom-left to top-right is rotated, and its first row rounds like a column
	 * (gpu/probe exp122). */
	const bool rotated = v0->screenpos.x < v1->screenpos.x && v0->screenpos.y > v1->screenpos.y;
	const int z        = v1->screenpos.z;
	const int fog      = GEFogFactor(v1->fogdepth);
	const v4s c0       = v4s_from_rgba(v1->color0);
	const RasterizerState *state;
	const PixelFuncID *pixelID;
	RasterizerState flatState;
	uv_planes_t uvPlanes;
	float autoGrad = 0.0f;
	v4s sec_color;
	int curX, curY, i;

	if (minX < entireX1 - 2)
		minX += SCREEN_SCALE_FACTOR;
	if (minY < entireY1 - (rotated ? 2 : 1))
		minY += SCREEN_SCALE_FACTOR;

	state   = optimize_flat_state(rastState, &flatState, v1);
	pixelID = &state->pixelID;

	/* We can bail early since the Z is flat. */
	if (pixelID->applyDepthRange && (z < pixelID->cached.minz || z > pixelID->cached.maxz))
		return;

	sec_color = pixelID->clearMode ? v4s_splat(0) : secondary_color(state, v1->color1);
	if (state->enableTextures)
	{
		compute_sprite_uv_planes(&uvPlanes, state, v0, v1);
		/* Sprite planes are built from normalized coordinates, also in through mode. */
		autoGrad = uv_plane_gradient(&uvPlanes, state, false);
	}

	for (curY = minY; curY <= maxY; curY += SCREEN_SCALE_FACTOR * 2)
	{
		DrawingCoords p    = screen_to_drawing(minX, curY);
		const int skipRow2 = curY + SCREEN_SCALE_FACTOR > maxY ? 12 : 0;

		for (curX = minX; curX <= maxX; curX += SCREEN_SCALE_FACTOR * 2, p.x = (p.x + 2) & 0x3FF)
		{
			v4s prim_color[4];
			/* A bit for each pixel that isn't drawn */
			int skip = skipRow2 | (curX + SCREEN_SCALE_FACTOR > maxX ? 10 : 0);

			for (i = 0; i < 4; i++)
			{
				prim_color[i] = c0;
				if (pixelID->earlyZChecks && !(skip & (1 << i))
						&& !depth_test_passed((GEComparison)pixelID->depthTestFunc, p.x + (i & 1), p.y + (i >> 1), pixelID->cached.depthbufStride, (u16)z))
					skip |= 1 << i;
			}
			if (skip == 15)
				continue;

			if (state->enableTextures)
			{
				float s[4], t[4], q[4];

				/* Pixel centers are at 16k + 7 here, the GE's at 16k + 8. */
				texture_coords_quad(&uvPlanes, curX + 1, curY + 1, s, t, q);
				apply_texture_quad(state, prim_color, skip, s, t, q, autoGrad);
			}

			for (i = 0; i < 4; i++)
				if (!(skip & (1 << i)))
					state->drawPixel(p.x + (i & 1), p.y + (i >> 1), z, fog, v4s_add(prim_color[i], sec_color), pixelID);
		}
	}
}

void draw_point(const VertexData *v0, const RasterizerState *state)
{
	const PixelFuncID *pixelID = &state->pixelID;
	const DrawingCoords p      = screen_to_drawing(v0->screenpos.x, v0->screenpos.y);
	const u16 z                = v0->screenpos.z;
	v4s prim_color             = v4s_from_rgba(v0->color0);

	if (pixelID->earlyZChecks)
	{
		if (pixelID->applyDepthRange && (z < pixelID->cached.minz || z > pixelID->cached.maxz))
			return;
		if (!depth_test_passed((GEComparison)pixelID->depthTestFunc, p.x, p.y, pixelID->cached.depthbufStride, z))
			return;
	}

	if (state->enableTextures)
	{
		sampling_t sampling;
		float s, t;

		if (state->throughMode)
		{
			s = GETruncateTexCoord(v0->tex[0]) * (1.0f / (float)(1 << state->samplerID.width0Shift));
			t = GETruncateTexCoord(v0->tex[1]) * (1.0f / (float)(1 << state->samplerID.height0Shift));
		}
		else
		{
			/* The same planes as triangles, flat (gpu/probe exp64). */
			const VertexData *v[3];
			uv_planes_t uvPlanes;
			s64 X[3], Y[3];
			int k;

			for (k = 0; k < 3; k++)
			{
				v[k] = v0;
				X[k] = v0->screenpos.x;
				Y[k] = v0->screenpos.y;
			}
			compute_uv_planes(&uvPlanes, X, Y, v, state->textureProj);
			if (uvPlanes.valid)
			{
				float s4[4], t4[4], q4[4];

				texture_coords_quad(&uvPlanes, X[0], Y[0], s4, t4, q4);
				s = s4[0];
				t = t4[0];
			}
			else
				texture_coords_between(v0, v0, 0.0f, state->textureProj, &s, &t);
		}

		sampling   = sampling_params(state, 0.0f, 0.0f, 1.0f / v0->clipw, -1.0f);
		prim_color = apply_texture(state, &sampling, s, t, prim_color);
	}

	if (!pixelID->clearMode)
		prim_color = v4s_add(prim_color, secondary_color(state, v0->color1));

	state->drawPixel(p.x, p.y, z, pixelID->applyFog ? GEFogFactor(v0->fogdepth) : 255, prim_color, pixelID);
}

/* If both bytes are equal, memset is faster. */
static void fill16(u16 *dst, int count, u16 value)
{
	int i;

	if ((value & 0xFF) == (value >> 8))
		memset(dst, value & 0xFF, count * 2);
	else
		for (i = 0; i < count; ++i)
			dst[i] = value;
}

static void fill32(u32 *dst, int count, u32 value)
{
	int i;

	if ((value & 0xFF) == ((value >> 8) & 0xFF) && (value & 0xFFFF) == (value >> 16))
		memset(dst, value & 0xFF, count * 4);
	else
		for (i = 0; i < count; ++i)
			dst[i] = value;
}

void clear_rectangle(const VertexData *v0, const VertexData *v1, const BinCoords *range, const RasterizerState *state)
{
	int entireX1 = MIN(v0->screenpos.x, v1->screenpos.x);
	int entireY1 = MIN(v0->screenpos.y, v1->screenpos.y);
	int entireX2 = MAX(v0->screenpos.x, v1->screenpos.x) - 1;
	int entireY2 = MAX(v0->screenpos.y, v1->screenpos.y) - 1;
	int minX = MAX(entireX1 & ~(SCREEN_SCALE_FACTOR - 1), range->x1) | (SCREEN_SCALE_FACTOR / 2 - 1);
	int minY = MAX(entireY1 & ~(SCREEN_SCALE_FACTOR - 1), range->y1) | (SCREEN_SCALE_FACTOR / 2 - 1);
	int maxX = MIN(entireX2, range->x2);
	int maxY = MIN(entireY2, range->y2);
	DrawingCoords pprime, pend;
	const PixelFuncID *pixelID;
	int w, y;
	u32 keepOldMask, new_color;
	u16 new_color16;

	/* If TL x or y was after the half, we don't draw the pixel. */
	if (minX < entireX1 - 1)
		minX += SCREEN_SCALE_FACTOR;
	if (minY < entireY1 - 1)
		minY += SCREEN_SCALE_FACTOR;

	pprime = screen_to_drawing(minX, minY);
	/* Only include the end pixel when it's >= 0.5. */
	pend = screen_to_drawing(maxX - SCREEN_SCALE_FACTOR / 2, maxY - SCREEN_SCALE_FACTOR / 2);
	pixelID = &state->pixelID;

	w = pend.x - pprime.x + 1;
	if (w <= 0)
		return;

	if (pixelID->depthWrite)
	{
		const u16 z = v1->screenpos.z;
		int y;

		for (y = pprime.y; y <= pend.y; ++y)
			fill16(depthbuf.as16 + pprime.x + y * pixelID->cached.depthbufStride, w, z);
	}

	/* Note: this stays 0xFFFFFFFF if keeping color and alpha, even for 16-bit. */
	keepOldMask = 0xFFFFFFFF;
	if (pixelID->colorTest && pixelID->stencilTest)
		keepOldMask = 0;
	else
	{
		switch ((GEBufferFormat)pixelID->fbFormat)
		{
		case GE_FORMAT_565:
			if (pixelID->colorTest)
				keepOldMask = 0;
			break;

		case GE_FORMAT_5551:
			if (pixelID->colorTest)
				keepOldMask = 0xFFFF8000;
			else if (pixelID->stencilTest)
				keepOldMask = 0xFFFF7FFF;
			break;

		case GE_FORMAT_4444:
			if (pixelID->colorTest)
				keepOldMask = 0xFFFFF000;
			else if (pixelID->stencilTest)
				keepOldMask = 0xFFFF0FFF;
			break;

		case GE_FORMAT_8888:
		default:
			if (pixelID->colorTest)
				keepOldMask = 0xFF000000;
			else if (pixelID->stencilTest)
				keepOldMask = 0x00FFFFFF;
			break;
		}
	}

	/* The pixel write masks are respected in clear mode. */
	if (pixelID->applyColorWriteMask)
		keepOldMask |= pixelID->cached.colorWriteMask;

	new_color = v1->color0;
	new_color16 = 0;
	switch ((GEBufferFormat)pixelID->fbFormat)
	{
	case GE_FORMAT_565:
		new_color16 = RGBA8888ToRGB565(new_color);
		break;

	case GE_FORMAT_5551:
		new_color16 = RGBA8888ToRGBA5551(new_color);
		break;

	case GE_FORMAT_4444:
		new_color16 = RGBA8888ToRGBA4444(new_color);
		break;

	default:
		break;
	}

	if (keepOldMask == 0xFFFFFFFF)
		return;

	for (y = pprime.y; y <= pend.y; ++y)
	{
		const int start = pprime.x + y * pixelID->cached.framebufStride;

		if (pixelID->fbFormat == GE_FORMAT_8888)
		{
			u32 *row = fb.as32 + start;
			int x;

			if (keepOldMask == 0)
				fill32(row, w, new_color);
			else
				for (x = 0; x < w; ++x)
					row[x] = (row[x] & keepOldMask) | (new_color & ~keepOldMask);
		}
		else
		{
			u16 *row = fb.as16 + start;
			int x;

			if (keepOldMask == 0)
				fill16(row, w, new_color16);
			else
				for (x = 0; x < w; ++x)
					row[x] = (u16)((row[x] & keepOldMask) | (new_color16 & ~keepOldMask));
		}
	}
}

/* Which pixels a line lights, as the GE does it (gpu/probe exp72: one pixel of 320 random lines differs,
 * a y-major line starting on a top corner): diamond exit. A pixel is lit when the line
 * passes through the inside of its diamond |x - cx| + |y - cy| < 1/2 and doesn't end inside it (see
 * in_line_diamond() for points exactly on the edge). In 1/16 pixel units, exact. */

/* A line from (x0, y0) to (x1, y1), which goes from a0 to a1 along its major axis */
typedef struct line_t
{
	const VertexData *v0;
	const VertexData *v1;
	const BinCoords *range;
	const RasterizerState *state;
	s64 x0;
	s64 y0;
	s64 x1;
	s64 y1;
	s64 a0;
	s64 a1;
	/* A diagonal line (|dx| == |dy|) is y-major (gpu/probe exp137). */
	bool xMajor;
	int steps;
	double xinc;
	double yinc;
	/* Its color or, unless interpolateColor, the end's */
	bool interpolateColor;
	/* For s, t and q in transform mode: as for a triangle's planes (15-bit at the two vertices' largest exponent), along
	 * the line like its color, then u = s / q with the GE's reciprocal (gpu/texmtx/prims: a pixel just inside a line's end
	 * samples v just below 1, not the end vertex's 1.0). */
	s64 uv0[3];
	s64 uv1[3];
	int uvShift[3];
	bool uvValid;
} line_t;

/* A point on a diamond's edge counts as inside on the top corner and the edges either side of it, for
 * x-major lines; not on the left or right corner (gpu/probe exp149). Y-major lines swap x and y: the left
 * corner and its edges. */
static INLINE bool line_diamond_edge_inside(const line_t *line, s64 dx, s64 dy)
{
	return (line->xMajor ? dy : dx) < 0;
}

static bool in_line_diamond(const line_t *line, s64 dx, s64 dy)
{
	const s64 d = abs64(dx) + abs64(dy);

	if (d != SCREEN_SCALE_FACTOR / 2)
		return d < SCREEN_SCALE_FACTOR / 2;
	return line_diamond_edge_inside(line, dx, dy);
}

/* Whether the line reaches the diamond's inside, or touches its boundary where in_line_diamond() counts it
 * as inside (a horizontal line along the top corners of a row, for example). */
static bool line_crosses_diamond(const line_t *line, s64 cx, s64 cy)
{
	/* Clip t in [0, 1] against the four half-planes sx (x - cx) + sy (y - cy) <= 8, as fractions lo..hi,
	 * noting whether any of them is only met with equality. */
	static const int signs[4][2] = { { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 } };
	const s64 x0 = line->x0;
	const s64 y0 = line->y0;
	const s64 dx = line->x1 - x0;
	const s64 dy = line->y1 - y0;
	s64 loN      = 0;
	s64 loD      = 1;
	s64 hiN      = 1;
	s64 hiD      = 1;
	s64 tn, td, dxN, dyN;
	int i;

	for (i = 0; i < 4; i++)
	{
		const s64 a = signs[i][0] * dx + signs[i][1] * dy;
		const s64 b = SCREEN_SCALE_FACTOR / 2 - (signs[i][0] * (x0 - cx) + signs[i][1] * (y0 - cy));

		if (a == 0)
		{
			if (b < 0)
				return false;
		}
		else if (a > 0)
		{
			if (b * hiD < hiN * a)
			{
				hiN = b;
				hiD = a;
			}
		}
		else if ((-b) * loD > loN * (-a))
		{
			loN = -b;
			loD = -a;
		}
	}
	if (loN * hiD > hiN * loD)
		return false;

	/* Classify the middle of the overlap: inside, or a boundary point that counts. */
	tn  = loN * hiD + hiN * loD;
	td  = 2 * loD * hiD;
	dxN = (x0 - cx) * td + dx * tn;
	dyN = (y0 - cy) * td + dy * tn;
	if (abs64(dxN) + abs64(dyN) < (SCREEN_SCALE_FACTOR / 2) * td)
		return true;
	return line_diamond_edge_inside(line, dxN, dyN);
}

/* Gouraud color along a line (gpu/probe exp137, exact): the gradient along the major axis comes from the
 * setup reciprocal like a triangle plane's, with 14 fraction bits per subpixel and floored, and a pixel's value
 * is the start color plus the gradient times the signed distance of its center from v0 along the line's
 * direction, floored. */
static s64 line_fixed_at(const line_t *line, s64 c0, s64 c1, int px, int py)
{
	const s64 length = line->a1 - line->a0;
	const s64 center = (s64)(line->xMajor ? px : py) * SCREEN_SCALE_FACTOR + SCREEN_SCALE_FACTOR / 2;
	s64 k;
	int e;

	k   = (c1 - c0) * GESetupRecip((u64)abs64(length), &e);
	k >>= e + 2;
	return (c0 * (1 << 14) + k * (length > 0 ? center - line->a0 : line->a0 - center)) >> 14;
}

static int line_value_at(const line_t *line, int c0, int c1, int px, int py, int maxValue)
{
	const s64 value = line_fixed_at(line, c0, c1, px, py);
	return value < 0 ? 0 : value > maxValue ? maxValue : (int)value;
}

static u32 line_color_at(const line_t *line, u32 c0, u32 c1, int px, int py)
{
	u32 color = 0;
	int i;

	for (i = 0; i < 32; i += 8)
		color |= (u32)line_value_at(line, (c0 >> i) & 0xFF, (c1 >> i) & 0xFF, px, py, 255) << i;
	return color;
}

static void compute_line_uv(line_t *line)
{
	double stq[3][2];
	int c;

	line->uvValid = compute_stq(&stq[UV_S][0], &stq[UV_T][0], &stq[UV_Q][0], line->v0, line->state->textureProj)
			&& compute_stq(&stq[UV_S][1], &stq[UV_T][1], &stq[UV_Q][1], line->v1, line->state->textureProj);
	if (!line->uvValid)
		return;
	for (c = 0; c < 3; c++)
	{
		line->uvShift[c] = shared_shift(stq[c], 2);
		line->uv0[c]     = GEToInt64(ldexp(stq[c][0], line->uvShift[c]));
		line->uv1[c]     = GEToInt64(ldexp(stq[c][1], line->uvShift[c]));
	}
}

static float line_uv_component_at(const line_t *line, int component, int px, int py)
{
	const s64 value = line_fixed_at(line, line->uv0[component], line->uv1[component], px, py);
	return TruncateToFloat24((float)ldexp((double)value, -line->uvShift[component]));
}

static void line_texture_coords_at(const line_t *line, int px, int py, float *s, float *t)
{
	const float q = line_uv_component_at(line, UV_Q, px, py);
	double r;

	*s = 0.0f;
	*t = 0.0f;
	if (!(q > 0.0f))
		return;
	r  = GERecip(q);
	*s = GEUVProduct((double)line_uv_component_at(line, UV_S, px, py) * r);
	*t = GEUVProduct((double)line_uv_component_at(line, UV_T, px, py) * r);
}

/* What the texture makes of a pixel's color. It's step i of the line's (at least one). */
static v4s texture_line_pixel(const line_t *line, int px, int py, int i, v4s prim_color)
{
	const RasterizerState *state = line->state;
	const VertexData *v0         = line->v0;
	const VertexData *v1         = line->v1;
	const int steps1             = line->steps == 0 ? 1 : line->steps;
	sampling_t sampling;
	float s, s1, t, t1, ds, dt, w;

	if (state->throughMode)
	{
		const float scaleS = 1.0f / (float)(1 << state->samplerID.width0Shift);
		const float scaleT = 1.0f / (float)(1 << state->samplerID.height0Shift);

		s  = (v0->tex[0] * (float)(steps1 - i) + v1->tex[0] * (float)i) / steps1 * scaleS;
		t  = (v0->tex[1] * (float)(steps1 - i) + v1->tex[1] * (float)i) / steps1 * scaleT;
		s1 = (v0->tex[0] * (float)(steps1 - i - 1) + v1->tex[0] * (float)(i + 1)) / steps1 * scaleS;
		t1 = (v0->tex[1] * (float)(steps1 - i - 1) + v1->tex[1] * (float)(i + 1)) / steps1 * scaleT;
	}
	else if (line->uvValid)
	{
		/* The next pixel along the major axis, for the derivatives below. */
		const int step = line->a1 >= line->a0 ? 1 : -1;

		line_texture_coords_at(line, px, py, &s, &t);
		line_texture_coords_at(line, line->xMajor ? px + step : px, line->xMajor ? py : py + step, &s1, &t1);
	}
	else
	{
		texture_coords_between(v0, v1, (float)(steps1 - i) / steps1, state->textureProj, &s, &t);
		texture_coords_between(v0, v1, (float)(steps1 - i - 1) / steps1, state->textureProj, &s1, &t1);
	}

	/* If inc is 0, force the delta to zero. */
	ds = line->xinc == 0.0 ? 0.0f : (float)((s1 - s) * (float)SCREEN_SCALE_FACTOR * (1.0f / line->xinc));
	dt = line->yinc == 0.0 ? 0.0f : (float)((t1 - t) * (float)SCREEN_SCALE_FACTOR * (1.0f / line->yinc));
	w  = (v0->clipw * (float)(line->steps - i) + v1->clipw * (float)i) / steps1;

	sampling = sampling_params(state, ds, dt, 1.0f / w, -1.0f);
	if (state->antialiasLines)
	{
		/* TODO: This is a naive and wrong implementation. */
		s               = (float)(((float)px + line->xinc / 32.0f) / 512.0f);
		t               = (float)(((float)py + line->yinc / 32.0f) / 512.0f);
		sampling.linear = true;
	}
	return apply_texture(state, &sampling, s, t, prim_color);
}

/* part is where the pixel's center falls along the line, 0 to 1. */
static void draw_line_pixel(const line_t *line, int px, int py, float part)
{
	const RasterizerState *state = line->state;
	const PixelFuncID *pixelID   = &state->pixelID;
	const VertexData *v0         = line->v0;
	const VertexData *v1         = line->v1;
	const int x                  = px * SCREEN_SCALE_FACTOR + SCREEN_SCALE_FACTOR / 2;
	const int y                  = py * SCREEN_SCALE_FACTOR + SCREEN_SCALE_FACTOR / 2;
	u32 color0                   = v1->color0;
	u32 color1                   = v1->color1;
	int fog                      = 255;
	v4s prim_color;
	int i, z;

	if (x < line->range->x1 || y < line->range->y1 || x > line->range->x2 || y > line->range->y2)
		return;

	/* Depth the same way as Gouraud color, so an endpoint's pixel extrapolates to its center (Coded Arms'
	 * short lines passed a GEQUAL test there). */
	z = line_value_at(line, v0->screenpos.z, v1->screenpos.z, px, py, 65535);
	if (pixelID->earlyZChecks)
	{
		if (pixelID->applyDepthRange && (z < pixelID->cached.minz || z > pixelID->cached.maxz))
			return;
		if (!depth_test_passed((GEComparison)pixelID->depthTestFunc, px, py, pixelID->cached.depthbufStride, (u16)z))
			return;
	}

	i = (int)floor((double)(part * line->steps) + 0.5);
	i = MIN(i, line->steps);

	/* Interpolate between the two points. */
	if (line->interpolateColor)
	{
		color0 = line_color_at(line, v0->color0, color0, px, py);
		color1 = line_color_at(line, v0->color1, color1, px, py);
	}

	if (pixelID->applyFog)
	{
		/* At least one step, so a line shorter than a pixel keeps v0's fog rather than none (SOCOM's radar). */
		const int steps1 = line->steps == 0 ? 1 : line->steps;
		fog = GEFogFactor((v0->fogdepth * (float)(steps1 - i) + v1->fogdepth * (float)i) / steps1);
	}

	if (state->antialiasLines)
	{
		/* TODO: Clearmode? */
		color0 = (color0 & 0xFFFFFF) | ((u32)GELineCoverageAlpha(line->x0, line->y0, line->x1, line->y1, px, py) << 24);
	}

	prim_color = v4s_from_rgba(color0);
	if (state->enableTextures)
		prim_color = texture_line_pixel(line, px, py, i, prim_color);
	if (!pixelID->clearMode)
		prim_color = v4s_add(prim_color, v4s_from_rgba(color1 & 0xFFFFFF));

	state->drawPixel(px, py, z, fog, prim_color, pixelID);
}

void draw_line(const VertexData *v0, const VertexData *v1, const BinCoords *range, const RasterizerState *state)
{
	int dx = v1->screenpos.x - v0->screenpos.x;
	int dy = v1->screenpos.y - v0->screenpos.y;
	line_t line;
	s64 b0, length, rise, first, last, c;
	int dir, bdir;

	if (dx == 0 && dy == 0)
		return;

	line.v0               = v0;
	line.v1               = v1;
	line.range            = range;
	line.state            = state;
	line.x0               = v0->screenpos.x;
	line.y0               = v0->screenpos.y;
	line.x1               = v1->screenpos.x;
	line.y1               = v1->screenpos.y;
	line.xMajor           = abs64(dx) > abs64(dy);
	line.a0               = line.xMajor ? line.x0 : line.y0;
	line.a1               = line.xMajor ? line.x1 : line.y1;
	line.steps            = (int)(abs64(line.a1 - line.a0) / SCREEN_SCALE_FACTOR);
	line.interpolateColor = state->shadeGouraud && !(v0->color0 == v1->color0 && v0->color1 == v1->color1);

	b0                    = line.xMajor ? line.y0 : line.x0;
	length                = line.a1 - line.a0;
	rise                  = (line.xMajor ? line.y1 : line.x1) - b0;

	/* Avoid going too far since we typically don't start at the pixel center. */
	if (dx < 0 && dx >= -SCREEN_SCALE_FACTOR)
		dx++;
	if (dy < 0 && dy >= -SCREEN_SCALE_FACTOR)
		dy++;
	line.xinc = (double)dx / line.steps;
	line.yinc = (double)dy / line.steps;

	line.uvValid = false;
	if (state->enableTextures && !state->throughMode)
		compute_line_uv(&line);

	dir   = length >= 0 ? 1 : -1;
	bdir  = rise >= 0 ? 1 : -1;
	first = line.a0 / SCREEN_SCALE_FACTOR - dir;
	last  = line.a1 / SCREEN_SCALE_FACTOR + dir;
	for (c = first; c != last + dir; c += dir)
	{
		const s64 center = c * SCREEN_SCALE_FACTOR + SCREEN_SCALE_FACTOR / 2;
		/* The minor coordinate at this column's center, floored to a pixel. */
		const s64 num    = b0 * length + (center - line.a0) * rise;
		s64 minor        = num / length;
		int k;

		if (num % length != 0 && (num < 0) != (length < 0))
			minor--;
		minor = minor >= 0 ? minor / SCREEN_SCALE_FACTOR : -((-minor + SCREEN_SCALE_FACTOR - 1) / SCREEN_SCALE_FACTOR);
		for (k = -1; k <= 1; k++)
		{
			const s64 px = line.xMajor ? c : minor + k * bdir;
			const s64 py = line.xMajor ? minor + k * bdir : c;
			const s64 cx = px * SCREEN_SCALE_FACTOR + SCREEN_SCALE_FACTOR / 2;
			const s64 cy = py * SCREEN_SCALE_FACTOR + SCREEN_SCALE_FACTOR / 2;
			float part;

			if (in_line_diamond(&line, line.x1 - cx, line.y1 - cy))
				continue;
			if (!in_line_diamond(&line, line.x0 - cx, line.y0 - cy) && !line_crosses_diamond(&line, cx, cy))
				continue;
			part = (float)(center - line.a0) / (float)length;
			draw_line_pixel(&line, (int)px, (int)py, part < 0.0f ? 0.0f : part > 1.0f ? 1.0f : part);
		}
	}
}
