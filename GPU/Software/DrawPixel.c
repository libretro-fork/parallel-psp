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

#include <stdlib.h>
#include <string.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Common/Math/simd.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"
#include "GPU/Software/DrawPixel.h"

static soft_jit_t jit;

static INLINE u8 get_stencil(GEBufferFormat fmt, int fbStride, int x, int y)
{
	if (fmt == GE_FORMAT_565)
	{
		/* Always treated as 0 for comparison purposes. */
		return 0;
	}
	else if (fmt == GE_FORMAT_5551)
		return ((fb.as16[x + y * fbStride] & 0x8000) != 0) ? 0xFF : 0;
	else if (fmt == GE_FORMAT_4444)
		return Convert4To8(fb.as16[x + y * fbStride] >> 12);
	else
		return fb.as32[x + y * fbStride] >> 24;
}

static INLINE void set_stencil(GEBufferFormat fmt, int fbStride, u32 targetWriteMask, int x, int y, u8 value)
{
	if (fmt == GE_FORMAT_565)
	{
		/* Do nothing */
	}
	else if (fmt == GE_FORMAT_5551)
	{
		if ((targetWriteMask & 0x8000) == 0)
		{
			u16 pixel = fb.as16[x + y * fbStride] & ~0x8000;

			pixel |= (value & 0x80) << 8;
			fb.as16[x + y * fbStride] = pixel;
		}
	}
	else if (fmt == GE_FORMAT_4444)
	{
		const u16 write_mask = targetWriteMask | 0x0FFF;
		u16 pixel = fb.as16[x + y * fbStride] & write_mask;

		pixel |= ((u16)value << 8) & ~write_mask;
		fb.as16[x + y * fbStride] = pixel;
	}
	else
	{
		const u32 write_mask = targetWriteMask | 0x00FFFFFF;
		u32 pixel = fb.as32[x + y * fbStride] & write_mask;

		pixel |= ((u32)value << 24) & ~write_mask;
		fb.as32[x + y * fbStride] = pixel;
	}
}

/* NOTE: These likely aren't endian safe */
static INLINE u32 get_color(GEBufferFormat fmt, int fbStride, int x, int y)
{
	switch (fmt)
	{
	case GE_FORMAT_565:
		/* A should be zero for the purposes of alpha blending. */
		return RGB565ToRGBA8888(fb.as16[x + y * fbStride]) & 0x00FFFFFF;

	case GE_FORMAT_5551:
		return RGBA5551ToRGBA8888(fb.as16[x + y * fbStride]);

	case GE_FORMAT_4444:
		return RGBA4444ToRGBA8888(fb.as16[x + y * fbStride]);

	case GE_FORMAT_8888:
		return fb.as32[x + y * fbStride];

	default:
		return 0;
	}
}

static INLINE void set_color(GEBufferFormat fmt, int fbStride, int x, int y, u32 value, u32 old_value, u32 targetWriteMask)
{
	switch (fmt)
	{
	case GE_FORMAT_565:
		value = RGBA8888ToRGB565(value);
		if (targetWriteMask != 0)
		{
			old_value = RGBA8888ToRGB565(old_value);
			value = (value & ~targetWriteMask) | (old_value & targetWriteMask);
		}
		fb.as16[x + y * fbStride] = (u16)value;
		break;

	case GE_FORMAT_5551:
		value = RGBA8888ToRGBA5551(value);
		if (targetWriteMask != 0)
		{
			old_value = RGBA8888ToRGBA5551(old_value);
			value = (value & ~targetWriteMask) | (old_value & targetWriteMask);
		}
		fb.as16[x + y * fbStride] = (u16)value;
		break;

	case GE_FORMAT_4444:
		value = RGBA8888ToRGBA4444(value);
		if (targetWriteMask != 0)
		{
			old_value = RGBA8888ToRGBA4444(old_value);
			value = (value & ~targetWriteMask) | (old_value & targetWriteMask);
		}
		fb.as16[x + y * fbStride] = (u16)value;
		break;

	case GE_FORMAT_8888:
		value = (value & ~targetWriteMask) | (old_value & targetWriteMask);
		fb.as32[x + y * fbStride] = value;
		break;

	default:
		break;
	}
}

static INLINE bool alpha_test_passed(const PixelFuncID *id, int alpha)
{
	const u8 ref = id->alphaTestRef;

	if (id->hasAlphaTestMask)
		alpha &= id->cached.alphaTestMask;

	switch (id->alphaTestFunc)
	{
	case GE_COMP_NEVER:
		return false;

	case GE_COMP_ALWAYS:
		return true;

	case GE_COMP_EQUAL:
		return (alpha == ref);

	case GE_COMP_NOTEQUAL:
		return (alpha != ref);

	case GE_COMP_LESS:
		return (alpha < ref);

	case GE_COMP_LEQUAL:
		return (alpha <= ref);

	case GE_COMP_GREATER:
		return (alpha > ref);

	case GE_COMP_GEQUAL:
		return (alpha >= ref);
	}
	return true;
}

static INLINE bool color_test_passed(const PixelFuncID *id, v4s color)
{
	const u32 mask = id->cached.colorTestMask;
	const u32 c = v4s_to_rgba(color) & mask;
	const u32 ref = id->cached.colorTestRef;

	switch (id->cached.colorTestFunc)
	{
	case GE_COMP_NEVER:
		return false;

	case GE_COMP_ALWAYS:
		return true;

	case GE_COMP_EQUAL:
		return c == ref;

	case GE_COMP_NOTEQUAL:
		return c != ref;

	default:
		return true;
	}
}

static INLINE bool stencil_test_passed(const PixelFuncID *id, u8 stencil)
{
	u8 ref;

	if (id->hasStencilTestMask)
		stencil &= id->cached.stencilTestMask;
	ref = id->stencilTestRef;
	switch (id->stencilTestFunc)
	{
	case GE_COMP_NEVER:
		return false;

	case GE_COMP_ALWAYS:
		return true;

	case GE_COMP_EQUAL:
		return ref == stencil;

	case GE_COMP_NOTEQUAL:
		return ref != stencil;

	case GE_COMP_LESS:
		return ref < stencil;

	case GE_COMP_LEQUAL:
		return ref <= stencil;

	case GE_COMP_GREATER:
		return ref > stencil;

	case GE_COMP_GEQUAL:
		return ref >= stencil;
	}
	return true;
}

static INLINE u8 apply_stencil_op(GEBufferFormat fmt, u8 stencilReplace, GEStencilOp op, u8 old_stencil)
{
	switch (op)
	{
	case GE_STENCILOP_KEEP:
		return old_stencil;

	case GE_STENCILOP_ZERO:
		return 0;

	case GE_STENCILOP_REPLACE:
		return stencilReplace;

	case GE_STENCILOP_INVERT:
		return ~old_stencil;

	case GE_STENCILOP_INCR:
		switch (fmt)
		{
		case GE_FORMAT_8888:
			if (old_stencil != 0xFF)
				return old_stencil + 1;
			return old_stencil;
		case GE_FORMAT_5551:
			return 0xFF;
		case GE_FORMAT_4444:
			if (old_stencil < 0xF0)
				return old_stencil + 0x10;
			return old_stencil;
		default:
			return old_stencil;
		}
		break;

	case GE_STENCILOP_DECR:
		switch (fmt)
		{
		case GE_FORMAT_4444:
			if (old_stencil >= 0x10)
				return old_stencil - 0x10;
			break;
		case GE_FORMAT_5551:
			return 0;
		default:
			if (old_stencil != 0)
				return old_stencil - 1;
			return old_stencil;
		}
		break;
	}

	return old_stencil;
}

bool depth_test_passed(GEComparison func, int x, int y, int stride, u16 z)
{
	u16 reference_z = depthbuf.as16[x + y * stride];

	switch (func)
	{
	case GE_COMP_NEVER:
		return false;

	case GE_COMP_ALWAYS:
		return true;

	case GE_COMP_EQUAL:
		return (z == reference_z);

	case GE_COMP_NOTEQUAL:
		return (z != reference_z);

	case GE_COMP_LESS:
		return (z < reference_z);

	case GE_COMP_LEQUAL:
		return (z <= reference_z);

	case GE_COMP_GREATER:
		return (z > reference_z);

	case GE_COMP_GEQUAL:
		return (z >= reference_z);

	default:
		return 0;
	}
}

static INLINE u32 apply_logic_op(GELogicOp op, u32 old_color, u32 new_color)
{
	/* All of the operations here intentionally preserve alpha/stencil. */
	switch (op)
	{
	case GE_LOGIC_CLEAR:
		new_color &= 0xFF000000;
		break;

	case GE_LOGIC_AND:
		new_color = new_color & (old_color | 0xFF000000);
		break;

	case GE_LOGIC_AND_REVERSE:
		new_color = new_color & (~old_color | 0xFF000000);
		break;

	case GE_LOGIC_COPY:
		/* No change to new_color. */
		break;

	case GE_LOGIC_AND_INVERTED:
		new_color = (~new_color & (old_color & 0x00FFFFFF)) | (new_color & 0xFF000000);
		break;

	case GE_LOGIC_NOOP:
		new_color = (old_color & 0x00FFFFFF) | (new_color & 0xFF000000);
		break;

	case GE_LOGIC_XOR:
		new_color = new_color ^ (old_color & 0x00FFFFFF);
		break;

	case GE_LOGIC_OR:
		new_color = new_color | (old_color & 0x00FFFFFF);
		break;

	case GE_LOGIC_NOR:
		new_color = (~(new_color | old_color) & 0x00FFFFFF) | (new_color & 0xFF000000);
		break;

	case GE_LOGIC_EQUIV:
		new_color = (~(new_color ^ old_color) & 0x00FFFFFF) | (new_color & 0xFF000000);
		break;

	case GE_LOGIC_INVERTED:
		new_color = (~old_color & 0x00FFFFFF) | (new_color & 0xFF000000);
		break;

	case GE_LOGIC_OR_REVERSE:
		new_color = new_color | (~old_color & 0x00FFFFFF);
		break;

	case GE_LOGIC_COPY_INVERTED:
		new_color = (~new_color & 0x00FFFFFF) | (new_color & 0xFF000000);
		break;

	case GE_LOGIC_OR_INVERTED:
		new_color = ((~new_color | old_color) & 0x00FFFFFF) | (new_color & 0xFF000000);
		break;

	case GE_LOGIC_NAND:
		new_color = (~(new_color & old_color) & 0x00FFFFFF) | (new_color & 0xFF000000);
		break;

	case GE_LOGIC_SET:
		new_color |= 0x00FFFFFF;
		break;
	}

	return new_color;
}

/* For the source, other is the destination's color, and for the destination the source's. All but the first three lanes don't
 * matter. These can go above 255 when doubling, and below 0 for the doubled inverses. */
static v4s blend_factor(unsigned int factor, v4s other, v4s source, v4s dst, u32 fix)
{
	switch (factor)
	{
	case PIXEL_BLEND_OTHERCOLOR:
		return other;
	case PIXEL_BLEND_INVOTHERCOLOR:
		return v4s_sub(v4s_splat(255), other);
	case PIXEL_BLEND_SRCALPHA:
		return v4s_splat_lane(source, 3);
	case PIXEL_BLEND_INVSRCALPHA:
		return v4s_sub(v4s_splat(255), v4s_splat_lane(source, 3));
	case PIXEL_BLEND_DSTALPHA:
		return v4s_splat_lane(dst, 3);
	case PIXEL_BLEND_INVDSTALPHA:
		return v4s_sub(v4s_splat(255), v4s_splat_lane(dst, 3));
	case PIXEL_BLEND_DOUBLESRCALPHA:
		return v4s_splat(2 * v4s_lane(source, 3));
	case PIXEL_BLEND_DOUBLEINVSRCALPHA:
		/* Can be negative, see signed_blend(). */
		return v4s_splat(255 - 2 * v4s_lane(source, 3));
	case PIXEL_BLEND_DOUBLEDSTALPHA:
		return v4s_splat(2 * v4s_lane(dst, 3));
	case PIXEL_BLEND_DOUBLEINVDSTALPHA:
		return v4s_splat(255 - 2 * v4s_lane(dst, 3));
	case PIXEL_BLEND_ZERO:
		return v4s_splat(0);
	case PIXEL_BLEND_ONE:
		return v4s_splat(255);
	default:
		/* All others (> 10) are treated as fixed. */
		return v4s_from_rgba(fix);
	}
}

static bool is_signed_factor(unsigned int factor)
{
	return factor == PIXEL_BLEND_DOUBLEINVSRCALPHA || factor == PIXEL_BLEND_DOUBLEINVDSTALPHA;
}

/* 255 - 2a goes negative for a >= 128, and then the term subtracts: -(((2c + 1) * (2|f| + 1)) >> 10)
 * (gpu/probe exp116, all factors and equations exact). */
static int signed_term(int c, int f)
{
	const int t = ((2 * c + 1) * (2 * abs(f) + 1)) >> 10;

	return f < 0 ? -t : t;
}

static v4s signed_blend(unsigned int eq, v4s srcfactor, v4s dstfactor, v4s source, v4s dst)
{
	s32 sf[4], df[4], s[4], d[4];
	int i;

	v4s_store(sf, srcfactor);
	v4s_store(df, dstfactor);
	v4s_store(s, source);
	v4s_store(d, dst);
	for (i = 0; i < 3; i++)
	{
		s[i] = signed_term(s[i], sf[i]);
		d[i] = signed_term(d[i], df[i]);
		if (eq == GE_BLENDMODE_MUL_AND_SUBTRACT)
			s[i] -= d[i];
		else if (eq == GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE)
			s[i] = d[i] - s[i];
		else
			s[i] += d[i];
	}
	return v4s_load(s);
}

/* color * factor, both with half a bit more: ((2c + 1) * (2f + 1)) >> 10 */
static INLINE v4s blend_term(v4s color, v4s factor)
{
	const v4s one = v4s_splat(1);

	return v4s_shr(v4s_mul16(v4s_add(v4s_shl(color, 1), one), v4s_add(v4s_shl(factor, 1), one)), 10);
}

/* The jit clamps what is subtracted before dithering, and so does this where there is one. */
static INLINE v4s blend_difference(v4s a, v4s b)
{
	a = v4s_sub(a, b);
#if PPSSPP_ARCH(SSE2)
	a = v4s_max(a, v4s_splat(0));
#endif
	return a;
}

static v4s blend(const PixelFuncID *id, v4s source, v4s dst)
{
	const unsigned int eq = id->alphaBlendEq;
	v4s sf, df;

	switch (eq)
	{
	case GE_BLENDMODE_MUL_AND_ADD:
	case GE_BLENDMODE_MUL_AND_SUBTRACT:
	case GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE:
		sf = blend_factor(id->alphaBlendSrc, dst, source, dst, id->cached.alphaBlendSrc);
		df = blend_factor(id->alphaBlendDst, source, source, dst, id->cached.alphaBlendDst);
		if (is_signed_factor(id->alphaBlendSrc) || is_signed_factor(id->alphaBlendDst))
			return signed_blend(eq, sf, df, source, dst);
		sf = blend_term(source, sf);
		df = blend_term(dst, df);
		if (eq == GE_BLENDMODE_MUL_AND_ADD)
			return v4s_add(sf, df);
		return eq == GE_BLENDMODE_MUL_AND_SUBTRACT ? blend_difference(sf, df) : blend_difference(df, sf);
	case GE_BLENDMODE_MIN:
		return v4s_min(source, dst);
	case GE_BLENDMODE_MAX:
		return v4s_max(source, dst);
	case GE_BLENDMODE_ABSDIFF:
		return v4s_max(v4s_sub(source, dst), v4s_sub(dst, source));
	default:
		return source;
	}
}

static FORCE_INLINE void draw_pixel(bool clearMode, GEBufferFormat fbFormat, int x, int y, int z, int fog, v4s prim_color, const PixelFuncID *id)
{
	u32 targetWriteMask, old_color, new_color;
	u8 stencil;

	prim_color = v4s_max(v4s_min(prim_color, v4s_splat(255)), v4s_splat(0));

	/* Depth range test - applied in clear mode, if not through mode. */
	if (id->applyDepthRange && !id->earlyZChecks)
		if (z < id->cached.minz || z > id->cached.maxz)
			return;

	if (id->alphaTestFunc != GE_COMP_ALWAYS && !clearMode)
		if (!alpha_test_passed(id, v4s_lane(prim_color, 3)))
			return;

	/* Fog is applied prior to color test. */
	if (id->applyFog && !clearMode)
	{
		/* This is very similar to the BLEND texfunc, and simply always rounds up. */
		const v4s fogged = v4s_add(v4s_mul16(prim_color, v4s_splat(fog)), v4s_mul16(v4s_from_rgba(id->cached.fogColor), v4s_splat(255 - fog)));

		prim_color = v4s_with_lane3(v4s_shr(v4s_add(fogged, v4s_splat(255)), 8), prim_color);
	}

	if (id->colorTest && !clearMode)
		if (!color_test_passed(id, prim_color))
			return;

	/* In clear mode, it uses the alpha color as stencil. */
	targetWriteMask = id->applyColorWriteMask ? id->cached.colorWriteMask : 0;
	stencil = clearMode ? v4s_lane(prim_color, 3) : get_stencil(fbFormat, id->cached.framebufStride, x, y);
	if (clearMode)
	{
		if (id->depthWrite)
			depthbuf.as16[x + y * id->cached.depthbufStride] = (u16)z;
	}
	else if (id->stencilTest)
	{
		const u8 stencilReplace = id->hasStencilTestMask ? id->cached.stencilRef : id->stencilTestRef;

		if (!stencil_test_passed(id, stencil))
		{
			stencil = apply_stencil_op(fbFormat, stencilReplace, id->sFail, stencil);
			set_stencil(fbFormat, id->cached.framebufStride, targetWriteMask, x, y, stencil);
			return;
		}

		/* Also apply depth at the same time.  If disabled, same as passing. */
		if (!id->earlyZChecks && id->depthTestFunc != GE_COMP_ALWAYS && !depth_test_passed(id->depthTestFunc, x, y, id->cached.depthbufStride, z))
		{
			stencil = apply_stencil_op(fbFormat, stencilReplace, id->zFail, stencil);
			set_stencil(fbFormat, id->cached.framebufStride, targetWriteMask, x, y, stencil);
			return;
		}

		stencil = apply_stencil_op(fbFormat, stencilReplace, id->zPass, stencil);
	}
	else if (!id->earlyZChecks)
	{
		if (id->depthTestFunc != GE_COMP_ALWAYS && !depth_test_passed(id->depthTestFunc, x, y, id->cached.depthbufStride, z))
			return;
	}

	if (id->depthWrite && !clearMode)
		depthbuf.as16[x + y * id->cached.depthbufStride] = (u16)z;

	old_color = get_color(fbFormat, id->cached.framebufStride, x, y);

	/* Dithering happens before the logic op and regardless of framebuffer format or clear mode.
	 * It's after alpha blending because it happens before clamping. */
	if (id->alphaBlend && !clearMode)
		prim_color = blend(id, prim_color, v4s_from_rgba(old_color));
	if (id->dithering)
		prim_color = v4s_add(prim_color, v4s_splat(id->cached.ditherMatrix[(y & 3) * 4 + (x & 3)]));
	new_color = (v4s_to_rgba(prim_color) & 0x00FFFFFF) | ((u32)stencil << 24);

	/* Logic ops are applied after blending (if blending is enabled.) */
	if (id->applyLogicOp && !clearMode)
	{
		/* Logic ops don't affect stencil, which happens inside apply_logic_op. */
		new_color = apply_logic_op((GELogicOp)id->cached.logicOp, old_color, new_color);
	}

	if (clearMode)
	{
		if (!id->colorTest)
			new_color = (new_color & 0xFF000000) | (old_color & 0x00FFFFFF);
		if (!id->stencilTest)
			new_color = (new_color & 0x00FFFFFF) | (old_color & 0xFF000000);
	}

	set_color(fbFormat, id->cached.framebufStride, x, y, new_color, old_color, targetWriteMask);
}

#define DRAW_PIXEL(name, clear, format)                                                               \
	static void SOFTRAST_CALL name(int x, int y, int z, int fog, v4s color_in, const PixelFuncID *id) \
	{                                                                                                 \
		draw_pixel(clear, format, x, y, z, fog, color_in, id);                                        \
	}
DRAW_PIXEL(clear_565, true, GE_FORMAT_565)
DRAW_PIXEL(clear_5551, true, GE_FORMAT_5551)
DRAW_PIXEL(clear_4444, true, GE_FORMAT_4444)
DRAW_PIXEL(clear_8888, true, GE_FORMAT_8888)
DRAW_PIXEL(draw_565, false, GE_FORMAT_565)
DRAW_PIXEL(draw_5551, false, GE_FORMAT_5551)
DRAW_PIXEL(draw_4444, false, GE_FORMAT_4444)
DRAW_PIXEL(draw_8888, false, GE_FORMAT_8888)
#undef DRAW_PIXEL

pixel_func_t pixel_func_generic(const PixelFuncID *id)
{
	/* By GE_FORMAT_ */
	static const pixel_func_t funcs[2][4] = {
		{ draw_565, draw_5551, draw_4444, draw_8888 },
		{ clear_565, clear_5551, clear_4444, clear_8888 }
	};

	return funcs[id->clearMode][id->fbFormat];
}

#ifdef HAVE_SOFT_JIT
static void compile(const void *missing)
{
	const PixelFuncID *id = (const PixelFuncID *)missing;
	void *func;

	if (soft_jit_get(&jit, id->fullKey, &func))
		return;
	/* x64 is typically 200-500 bytes, but let's be safe. */
	if (soft_jit_full(&jit, 65536))
	{
		soft_jit_clear(&jit);
		pixel_compile_reset();
	}
	soft_jit_insert(&jit, id->fullKey, pixel_compile(&jit.space, id));
}
#endif

pixel_func_t pixel_func(const PixelFuncID *id, void *binner)
{
#ifdef HAVE_SOFT_JIT
	/* The jit clamps blend factors at 0. */
	if (g_Config.bSoftwareRenderingJit && !(id->alphaBlend && (is_signed_factor(id->alphaBlendSrc) || is_signed_factor(id->alphaBlendDst))))
	{
		pixel_func_t func = (pixel_func_t)(uintptr_t)soft_jit_find(&jit, id->fullKey, id, sizeof(*id), binner, compile);

		if (func)
			return func;
	}
#endif
	return pixel_func_generic(id);
}

bool pixel_jit_init(void)
{
#ifdef HAVE_SOFT_JIT
	pixel_compile_reset();
#endif
	return soft_jit_init(&jit);
}

void pixel_jit_free(void)
{
	soft_jit_free(&jit);
}

void pixel_jit_flush(void)
{
#ifdef HAVE_SOFT_JIT
	soft_jit_flush(&jit, sizeof(PixelFuncID), compile);
#endif
}

int pixel_jit_clear_generation(void)
{
	return retro_atomic_load_relaxed_int(&jit.clear_generation);
}

void compute_pixel_blend_state(PixelBlendState *state, const PixelFuncID *id)
{
	memset(state, 0, sizeof(*state));
	state->readsDstPixel = true;

	switch (id->alphaBlendEq)
	{
	case GE_BLENDMODE_MUL_AND_ADD:
	case GE_BLENDMODE_MUL_AND_SUBTRACT:
	case GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE:
		state->usesFactors = true;
		break;

	case GE_BLENDMODE_MIN:
	case GE_BLENDMODE_MAX:
	case GE_BLENDMODE_ABSDIFF:
		break;
	}

	if (state->usesFactors)
	{
		switch (id->alphaBlendSrc)
		{
		case PIXEL_BLEND_DSTALPHA:
		case PIXEL_BLEND_INVDSTALPHA:
		case PIXEL_BLEND_DOUBLEDSTALPHA:
		case PIXEL_BLEND_DOUBLEINVDSTALPHA:
			state->usesDstAlpha = true;
			break;

		case PIXEL_BLEND_OTHERCOLOR:
		case PIXEL_BLEND_INVOTHERCOLOR:
			state->dstColorAsFactor = true;
			break;

		case PIXEL_BLEND_SRCALPHA:
		case PIXEL_BLEND_INVSRCALPHA:
		case PIXEL_BLEND_DOUBLESRCALPHA:
		case PIXEL_BLEND_DOUBLEINVSRCALPHA:
			state->srcColorAsFactor = true;
			break;

		default:
			break;
		}

		switch (id->alphaBlendDst)
		{
		case PIXEL_BLEND_INVSRCALPHA:
			state->dstFactorIsInverse = id->alphaBlendSrc == PIXEL_BLEND_SRCALPHA;
			state->srcColorAsFactor = true;
			break;

		case PIXEL_BLEND_DOUBLEINVSRCALPHA:
			state->dstFactorIsInverse = id->alphaBlendSrc == PIXEL_BLEND_DOUBLESRCALPHA;
			state->srcColorAsFactor = true;
			break;

		case PIXEL_BLEND_DSTALPHA:
			state->usesDstAlpha = true;
			break;

		case PIXEL_BLEND_INVDSTALPHA:
			state->dstFactorIsInverse = id->alphaBlendSrc == PIXEL_BLEND_DSTALPHA;
			state->usesDstAlpha = true;
			break;

		case PIXEL_BLEND_DOUBLEDSTALPHA:
			state->usesDstAlpha = true;
			break;

		case PIXEL_BLEND_DOUBLEINVDSTALPHA:
			state->dstFactorIsInverse = id->alphaBlendSrc == PIXEL_BLEND_DOUBLEDSTALPHA;
			state->usesDstAlpha = true;
			break;

		case PIXEL_BLEND_OTHERCOLOR:
		case PIXEL_BLEND_INVOTHERCOLOR:
			state->srcColorAsFactor = true;
			break;

		case PIXEL_BLEND_SRCALPHA:
		case PIXEL_BLEND_DOUBLESRCALPHA:
			state->srcColorAsFactor = true;
			break;

		case PIXEL_BLEND_ZERO:
			state->readsDstPixel = state->dstColorAsFactor || state->usesDstAlpha;
			break;

		default:
			break;
		}
	}
}
