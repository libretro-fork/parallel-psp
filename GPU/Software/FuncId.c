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

#include <stdio.h>
#include <string.h>
#include <boolean.h>
#include <retro_miscellaneous.h>
#include <compat/strl.h>

#include "Common/Data/Convert/ColorConv.h"
#include "Core/MemMapC.h"
#include "GPU/Common/TextureDecoderC.h"
#include "GPU/GPUState.h"
#include "GPU/Software/FuncId.h"

static INLINE GEComparison OptimizeRefByteCompare(GEComparison func, u8 ref)
{
	/* Not equal tests are easier. */
	if (ref == 0 && func == GE_COMP_GREATER)
		return GE_COMP_NOTEQUAL;
	if (ref == 0xFF && func == GE_COMP_LESS)
		return GE_COMP_NOTEQUAL;

	/* Sometimes games pointlessly use tests like these. */
	if (ref == 0 && func == GE_COMP_GEQUAL)
		return GE_COMP_ALWAYS;
	if (ref == 0xFF && func == GE_COMP_LEQUAL)
		return GE_COMP_ALWAYS;
	return func;
}

/* The stencil test compares the other way around, ref against the buffer's value. */
static INLINE GEComparison OptimizeStencilRefCompare(GEComparison func, u8 ref)
{
	if (ref == 0 && func == GE_COMP_GREATER)
		return GE_COMP_NEVER;
	if (ref == 0xFF && func == GE_COMP_LESS)
		return GE_COMP_NEVER;
	if (ref == 0 && func == GE_COMP_LEQUAL)
		return GE_COMP_ALWAYS;
	if (ref == 0xFF && func == GE_COMP_GEQUAL)
		return GE_COMP_ALWAYS;
	return func;
}

static INLINE PixelBlendFactor OptimizeAlphaFactor(u32 color)
{
	if (color == 0x00000000)
		return PIXEL_BLEND_ZERO;
	if (color == 0x00FFFFFF)
		return PIXEL_BLEND_ONE;
	return PIXEL_BLEND_FIX;
}

void compute_pixel_func_id(PixelFuncID *id)
{
	id->fullKey = 0;

	/* TODO: Could this be minz > 0x0000 || maxz < 0xFFFF?  Maybe unsafe, depending on verts... */
	id->applyDepthRange = !gstate_is_mode_through();
	/* Dither happens even in clear mode. */
	id->dithering = gstate_is_dither_enabled();
	id->fbFormat = gstate_frame_buf_format();
	id->useStandardStride = gstate_frame_buf_stride() == 512;
	id->applyColorWriteMask = gstate_color_mask() != 0;

	id->clearMode = gstate_is_mode_clear();
	if (id->clearMode)
	{
		id->colorTest = gstate_is_clear_mode_color_mask();
		id->stencilTest = gstate_is_clear_mode_alpha_mask() && gstate_frame_buf_format() != GE_FORMAT_565;
		id->depthWrite = gstate_is_clear_mode_depth_mask();
		id->depthTestFunc = GE_COMP_ALWAYS;
		id->alphaTestFunc = GE_COMP_ALWAYS;
	}
	else
	{
		id->colorTest = gstate_is_color_test_enabled() && gstate_color_test_function() != GE_COMP_ALWAYS;
		if (gstate_is_stencil_test_enabled() && gstate_stencil_test_function() == GE_COMP_ALWAYS)
		{
			/* If stencil always passes, force off when we won't write any stencil bits. */
			bool stencilWrite = (gstate.pmska & 0xFF) != 0xFF && gstate_frame_buf_format() != GE_FORMAT_565;

			if (gstate_is_depth_test_enabled() && gstate_depth_test_function() != GE_COMP_ALWAYS)
				id->stencilTest = stencilWrite && (gstate_stencil_op_z_pass() != GE_STENCILOP_KEEP || gstate_stencil_op_z_fail() != GE_STENCILOP_KEEP);
			else
				id->stencilTest = stencilWrite && gstate_stencil_op_z_pass() != GE_STENCILOP_KEEP;
		}
		else
			id->stencilTest = gstate_is_stencil_test_enabled();
		id->depthWrite = gstate_is_depth_test_enabled() && gstate_is_depth_write_enabled();
		id->depthTestFunc = gstate_is_depth_test_enabled() ? gstate_depth_test_function() : GE_COMP_ALWAYS;

		if (id->stencilTest)
		{
			id->stencilTestRef = gstate_stencil_test_ref() & gstate_stencil_test_mask();
			id->stencilTestFunc = OptimizeStencilRefCompare(gstate_stencil_test_function(), id->stencilTestRef);
			id->hasStencilTestMask = gstate_stencil_test_mask() != 0xFF && gstate_frame_buf_format() != GE_FORMAT_565;

			/* Stencil can't be written on 565, and any invalid op acts like KEEP, which is 0. */
			if (gstate_frame_buf_format() != GE_FORMAT_565 && gstate_stencil_op_s_fail() <= GE_STENCILOP_DECR)
				id->sFail = gstate_stencil_op_s_fail();
			if (gstate_frame_buf_format() != GE_FORMAT_565 && gstate_stencil_op_z_fail() <= GE_STENCILOP_DECR)
				id->zFail = gstate_is_depth_test_enabled() ? gstate_stencil_op_z_fail() : GE_STENCILOP_KEEP;
			if (gstate_frame_buf_format() != GE_FORMAT_565 && gstate_stencil_op_z_pass() <= GE_STENCILOP_DECR)
				id->zPass = gstate_stencil_op_z_pass();

			/* Normalize REPLACE 00 to ZERO, especially if using a mask. */
			if (gstate_stencil_test_ref() == 0)
			{
				if (id->sFail == GE_STENCILOP_REPLACE)
					id->sFail = GE_STENCILOP_ZERO;
				if (id->zFail == GE_STENCILOP_REPLACE)
					id->zFail = GE_STENCILOP_ZERO;
				if (id->zPass == GE_STENCILOP_REPLACE)
					id->zPass = GE_STENCILOP_ZERO;
			}

			/* For 5551, DECR is also the same as ZERO. */
			if (id->fbFormat == GE_FORMAT_5551)
			{
				if (id->sFail == GE_STENCILOP_DECR)
					id->sFail = GE_STENCILOP_ZERO;
				if (id->zFail == GE_STENCILOP_DECR)
					id->zFail = GE_STENCILOP_ZERO;
				if (id->zPass == GE_STENCILOP_DECR)
					id->zPass = GE_STENCILOP_ZERO;
			}

			/* And same for sFail if there's no stencil test.  Prefer KEEP, though. */
			if (id->stencilTestFunc == GE_COMP_ALWAYS)
			{
				if (id->depthTestFunc == GE_COMP_ALWAYS)
					id->zFail = GE_STENCILOP_KEEP;
				id->sFail = GE_STENCILOP_KEEP;
				/* Always doesn't need a mask. */
				id->stencilTestRef = gstate_stencil_test_ref();
				id->hasStencilTestMask = false;

				/* Turn off stencil testing if it's doing nothing. */
				if (id->sFail == GE_STENCILOP_KEEP && id->zFail == GE_STENCILOP_KEEP && id->zPass == GE_STENCILOP_KEEP)
				{
					id->stencilTest = false;
					id->stencilTestFunc = 0;
					id->stencilTestRef = 0;
				}
			}
			else if (id->depthTestFunc == GE_COMP_ALWAYS)
			{
				/* Always treat zPass/zFail the same if there's no depth test. */
				id->zFail = id->zPass;
			}
		}

		id->alphaTestFunc = gstate_is_alpha_test_enabled() ? gstate_alpha_test_function() : GE_COMP_ALWAYS;
		if (id->alphaTestFunc != GE_COMP_ALWAYS)
		{
			id->alphaTestRef = gstate_alpha_test_ref() & gstate_alpha_test_mask();
			id->hasAlphaTestMask = gstate_alpha_test_mask() != 0xFF;
			/* Try to pick a more optimal variant. */
			id->alphaTestFunc = OptimizeRefByteCompare(id->alphaTestFunc, id->alphaTestRef);
			if (id->alphaTestFunc == GE_COMP_ALWAYS)
			{
				id->alphaTestRef = 0;
				id->hasAlphaTestMask = false;
			}
		}

		/* If invalid (6 or 7), doesn't do any blending, so force off. */
		id->alphaBlend = gstate_is_alpha_blend_enabled() && gstate_blend_eq() <= 5;
		/* Force it off if the factors are constant and don't blend.  Some games use this... */
		if (id->alphaBlend && gstate_blend_eq() == GE_BLENDMODE_MUL_AND_ADD)
		{
			bool srcFixedOne = gstate_blend_func_a() == GE_SRCBLEND_FIXA && gstate_fix_a() == 0x00FFFFFF;
			bool dstFixedZero = gstate_blend_func_b() == GE_DSTBLEND_FIXB && gstate_fix_b() == 0x00000000;

			if (srcFixedOne && dstFixedZero)
				id->alphaBlend = false;
		}
		if (id->alphaBlend)
			id->alphaBlendEq = gstate_blend_eq();
		if (id->alphaBlend && id->alphaBlendEq <= GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE)
		{
			id->alphaBlendSrc = gstate_blend_func_a();
			id->alphaBlendDst = gstate_blend_func_b();
			/* Special values. */
			if (id->alphaBlendSrc >= GE_SRCBLEND_FIXA)
				id->alphaBlendSrc = OptimizeAlphaFactor(gstate_fix_a());
			if (id->alphaBlendDst >= GE_DSTBLEND_FIXB)
				id->alphaBlendDst = OptimizeAlphaFactor(gstate_fix_b());
		}

		if (id->colorTest && gstate_color_test_function() == GE_COMP_NOTEQUAL && gstate_color_test_ref() == 0 && gstate_color_test_mask() == 0xFFFFFF)
		{
			if (!id->depthWrite && !id->stencilTest && id->alphaBlend && id->alphaBlendEq == GE_BLENDMODE_MUL_AND_ADD)
			{
				/* Might be a pointless color test (seen in Ridge Racer, for example.) */
				if (id->alphaBlendDst == PIXEL_BLEND_ONE)
					id->colorTest = false;
			}
		}

		id->applyLogicOp = gstate_is_logic_op_enabled() && gstate_logic_op() != GE_LOGIC_COPY;
		id->applyFog = gstate_is_fog_enabled() && !gstate_is_mode_through();

		id->earlyZChecks = id->depthTestFunc != GE_COMP_ALWAYS;
		if (id->stencilTest && id->earlyZChecks)
		{
			/* Can't do them early if stencil might need to write. */
			if (id->sFail != GE_STENCILOP_KEEP || id->zFail != GE_STENCILOP_KEEP)
				id->earlyZChecks = false;
		}
	}

	if (id->useStandardStride && (id->depthTestFunc != GE_COMP_ALWAYS || id->depthWrite))
		id->useStandardStride = gstate_depth_buf_stride() == 512;

	/* Cache some values for later convenience. */
	if (id->dithering)
	{
		int y;

		for (y = 0; y < 4; ++y)
		{
			int x;

			for (x = 0; x < 4; ++x)
				id->cached.ditherMatrix[y * 4 + x] = gstate_dither_value(x, y);
		}
	}
	if (id->applyColorWriteMask)
	{
		u32 mask = gstate_color_mask();

		/* This flag means stencil clear or stencil test, basically whether writing to stencil. */
		if (!id->stencilTest)
			mask |= 0xFF000000;

		switch (id->fbFormat)
		{
		case GE_FORMAT_565:
			id->cached.colorWriteMask = RGBA8888ToRGB565(mask);
			break;

		case GE_FORMAT_5551:
			id->cached.colorWriteMask = RGBA8888ToRGBA5551(mask);
			break;

		case GE_FORMAT_4444:
			id->cached.colorWriteMask = RGBA8888ToRGBA4444(mask);
			break;

		case GE_FORMAT_8888:
			id->cached.colorWriteMask = mask;
			break;
		}
	}
	if (id->applyFog)
		id->cached.fogColor = gstate.fogcolor & 0x00FFFFFF;
	if (id->applyLogicOp)
		id->cached.logicOp = gstate_logic_op();
	id->cached.minz = gstate_depth_range_min();
	id->cached.maxz = gstate_depth_range_max();
	id->cached.framebufStride = gstate_frame_buf_stride();
	id->cached.depthbufStride = gstate_depth_buf_stride();

	if (id->hasStencilTestMask)
	{
		/* Without the mask applied, unlike the one in the key. */
		id->cached.stencilRef = gstate_stencil_test_ref();
		id->cached.stencilTestMask = gstate_stencil_test_mask();
	}
	if (id->hasAlphaTestMask)
		id->cached.alphaTestMask = gstate_alpha_test_mask();
	if (!id->clearMode && id->colorTest)
	{
		id->cached.colorTestFunc = gstate_color_test_function();
		id->cached.colorTestMask = gstate_color_test_mask();
		id->cached.colorTestRef = gstate_color_test_ref() & id->cached.colorTestMask;
	}
	if (id->alphaBlendSrc == GE_SRCBLEND_FIXA)
		id->cached.alphaBlendSrc = gstate_fix_a();
	if (id->alphaBlendDst == GE_DSTBLEND_FIXB)
		id->cached.alphaBlendDst = gstate_fix_b();
}

static void append_number(char *desc, size_t size, const char *format, unsigned int value)
{
	char number[16];

	snprintf(number, sizeof(number), format, value);
	strlcat(desc, number, size);
}

static void invalid(char *desc, size_t size)
{
	char before[SOFT_DESC_SIZE];

	strlcpy(before, desc, sizeof(before));
	strlcpy(desc, "INVALID:", size);
	strlcat(desc, before, size);
}

void describe_pixel_func_id(const PixelFuncID *id, char *desc, size_t size)
{
	bool valid = true;

	desc[0] = 0;
	if (id->clearMode)
	{
		strlcpy(desc, "Clear", size);
		if (id->colorTest)
			strlcat(desc, "C", size);
		if (id->stencilTest)
			strlcat(desc, "S", size);
		if (id->depthWrite)
			strlcat(desc, "D", size);
		strlcat(desc, ":", size);
	}
	if (id->applyDepthRange)
		strlcat(desc, "DepthR:", size);
	if (id->useStandardStride)
		strlcat(desc, "Str512:", size);
	if (id->dithering)
		strlcat(desc, "Dith:", size);
	if (id->applyColorWriteMask)
		strlcat(desc, "Msk:", size);

	switch (id->fbFormat)
	{
	case GE_FORMAT_565: strlcat(desc, "5650:", size); break;
	case GE_FORMAT_5551: strlcat(desc, "5551:", size); break;
	case GE_FORMAT_4444: strlcat(desc, "4444:", size); break;
	case GE_FORMAT_8888: strlcat(desc, "8888:", size); break;
	}

	if (id->alphaTestFunc != GE_COMP_ALWAYS)
	{
		if (id->clearMode)
			valid = false;
		switch (id->alphaTestFunc)
		{
		case GE_COMP_NEVER: strlcat(desc, "ANever", size); break;
		case GE_COMP_ALWAYS: break;
		case GE_COMP_EQUAL: strlcat(desc, "AEQ", size); break;
		case GE_COMP_NOTEQUAL: strlcat(desc, "ANE", size); break;
		case GE_COMP_LESS: strlcat(desc, "ALT", size); break;
		case GE_COMP_LEQUAL: strlcat(desc, "ALE", size); break;
		case GE_COMP_GREATER: strlcat(desc, "AGT", size); break;
		case GE_COMP_GEQUAL: strlcat(desc, "AGE", size); break;
		}
		if (id->hasAlphaTestMask)
			strlcat(desc, "Msk", size);
		append_number(desc, size, "%02X:", id->alphaTestRef);
	}
	else if (id->hasAlphaTestMask || id->alphaTestRef != 0)
		valid = false;

	if (id->earlyZChecks)
		strlcat(desc, "ZEarly:", size);
	if (id->depthTestFunc != GE_COMP_ALWAYS)
	{
		if (id->clearMode)
			valid = false;
		switch (id->depthTestFunc)
		{
		case GE_COMP_NEVER: strlcat(desc, "ZNever:", size); break;
		case GE_COMP_ALWAYS: break;
		case GE_COMP_EQUAL: strlcat(desc, "ZEQ:", size); break;
		case GE_COMP_NOTEQUAL: strlcat(desc, "ZNE:", size); break;
		case GE_COMP_LESS: strlcat(desc, "ZLT:", size); break;
		case GE_COMP_LEQUAL: strlcat(desc, "ZLE:", size); break;
		case GE_COMP_GREATER: strlcat(desc, "ZGT:", size); break;
		case GE_COMP_GEQUAL: strlcat(desc, "ZGE:", size); break;
		}
	}
	if (id->depthWrite && !id->clearMode)
		strlcat(desc, "ZWr:", size);

	if (id->colorTest && !id->clearMode)
		strlcat(desc, "CTest:", size);

	if (id->stencilTest && !id->clearMode)
	{
		switch (id->stencilTestFunc)
		{
		case GE_COMP_NEVER: strlcat(desc, "SNever", size); break;
		case GE_COMP_ALWAYS: strlcat(desc, "SAlways", size); break;
		case GE_COMP_EQUAL: strlcat(desc, "SEQ", size); break;
		case GE_COMP_NOTEQUAL: strlcat(desc, "SNE", size); break;
		case GE_COMP_LESS: strlcat(desc, "SLT", size); break;
		case GE_COMP_LEQUAL: strlcat(desc, "SLE", size); break;
		case GE_COMP_GREATER: strlcat(desc, "SGT", size); break;
		case GE_COMP_GEQUAL: strlcat(desc, "SGE", size); break;
		}
		if (id->hasStencilTestMask)
			strlcat(desc, "Msk", size);
		if (id->stencilTestFunc != GE_COMP_ALWAYS || id->depthTestFunc != GE_COMP_ALWAYS)
			append_number(desc, size, "%02X:", id->stencilTestRef);
	}
	else if (id->hasStencilTestMask || id->stencilTestRef != 0 || id->stencilTestFunc != 0)
		valid = false;

	switch (id->sFail)
	{
	case GE_STENCILOP_KEEP: break;
	case GE_STENCILOP_ZERO: strlcat(desc, "STstF0:", size); break;
	case GE_STENCILOP_REPLACE: strlcat(desc, "STstFRpl:", size); break;
	case GE_STENCILOP_INVERT: strlcat(desc, "STstFXor:", size); break;
	case GE_STENCILOP_INCR: strlcat(desc, "STstFInc:", size); break;
	case GE_STENCILOP_DECR: strlcat(desc, "STstFDec:", size); break;
	}
	switch (id->zFail)
	{
	case GE_STENCILOP_KEEP: break;
	case GE_STENCILOP_ZERO: strlcat(desc, "ZTstF0:", size); break;
	case GE_STENCILOP_REPLACE: strlcat(desc, "ZTstFRpl:", size); break;
	case GE_STENCILOP_INVERT: strlcat(desc, "ZTstFXor:", size); break;
	case GE_STENCILOP_INCR: strlcat(desc, "ZTstFInc:", size); break;
	case GE_STENCILOP_DECR: strlcat(desc, "ZTstFDec:", size); break;
	}
	if (id->stencilTestFunc == GE_COMP_ALWAYS && id->depthTestFunc == GE_COMP_ALWAYS)
	{
		switch (id->zPass)
		{
		case GE_STENCILOP_KEEP: break;
		case GE_STENCILOP_ZERO: strlcat(desc, "Zero:", size); break;
		case GE_STENCILOP_REPLACE: append_number(desc, size, "Rpl%02X:", id->stencilTestRef); break;
		case GE_STENCILOP_INVERT: strlcat(desc, "Xor:", size); break;
		case GE_STENCILOP_INCR: strlcat(desc, "Inc:", size); break;
		case GE_STENCILOP_DECR: strlcat(desc, "Dec:", size); break;
		}
	}
	else
	{
		switch (id->zPass)
		{
		case GE_STENCILOP_KEEP: break;
		case GE_STENCILOP_ZERO: strlcat(desc, "ZTstT0:", size); break;
		case GE_STENCILOP_REPLACE: strlcat(desc, "ZTstTRpl:", size); break;
		case GE_STENCILOP_INVERT: strlcat(desc, "ZTstTXor:", size); break;
		case GE_STENCILOP_INCR: strlcat(desc, "ZTstTInc:", size); break;
		case GE_STENCILOP_DECR: strlcat(desc, "ZTstTDec:", size); break;
		}
	}
	if (!id->stencilTest || id->clearMode)
	{
		if (id->sFail != 0 || id->zFail != 0 || id->zPass != 0)
			valid = false;
	}

	if (id->alphaBlend)
	{
		if (id->clearMode)
			valid = false;
		switch (id->alphaBlendEq)
		{
		case GE_BLENDMODE_MUL_AND_ADD: strlcat(desc, "BlendAdd<", size); break;
		case GE_BLENDMODE_MUL_AND_SUBTRACT: strlcat(desc, "BlendSub<", size); break;
		case GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE: strlcat(desc, "BlendRSub<", size); break;
		case GE_BLENDMODE_MIN: strlcat(desc, "BlendMin<", size); break;
		case GE_BLENDMODE_MAX: strlcat(desc, "BlendMax<", size); break;
		case GE_BLENDMODE_ABSDIFF: strlcat(desc, "BlendDiff<", size); break;
		}
		switch (id->alphaBlendSrc)
		{
		case PIXEL_BLEND_OTHERCOLOR: strlcat(desc, "DstRGB,", size); break;
		case PIXEL_BLEND_INVOTHERCOLOR: strlcat(desc, "1-DstRGB,", size); break;
		case PIXEL_BLEND_SRCALPHA: strlcat(desc, "SrcA,", size); break;
		case PIXEL_BLEND_INVSRCALPHA: strlcat(desc, "1-SrcA,", size); break;
		case PIXEL_BLEND_DSTALPHA: strlcat(desc, "DstA,", size); break;
		case PIXEL_BLEND_INVDSTALPHA: strlcat(desc, "1-DstA,", size); break;
		case PIXEL_BLEND_DOUBLESRCALPHA: strlcat(desc, "2*SrcA,", size); break;
		case PIXEL_BLEND_DOUBLEINVSRCALPHA: strlcat(desc, "1-2*SrcA,", size); break;
		case PIXEL_BLEND_DOUBLEDSTALPHA: strlcat(desc, "2*DstA,", size); break;
		case PIXEL_BLEND_DOUBLEINVDSTALPHA: strlcat(desc, "1-2*DstA,", size); break;
		case PIXEL_BLEND_FIX: strlcat(desc, "Fix,", size); break;
		case PIXEL_BLEND_ZERO: strlcat(desc, "0,", size); break;
		case PIXEL_BLEND_ONE: strlcat(desc, "1,", size); break;
		}
		switch (id->alphaBlendDst)
		{
		case PIXEL_BLEND_OTHERCOLOR: strlcat(desc, "SrcRGB>:", size); break;
		case PIXEL_BLEND_INVOTHERCOLOR: strlcat(desc, "1-SrcRGB>:", size); break;
		case PIXEL_BLEND_SRCALPHA: strlcat(desc, "SrcA>:", size); break;
		case PIXEL_BLEND_INVSRCALPHA: strlcat(desc, "1-SrcA>:", size); break;
		case PIXEL_BLEND_DSTALPHA: strlcat(desc, "DstA>:", size); break;
		case PIXEL_BLEND_INVDSTALPHA: strlcat(desc, "1-DstA>:", size); break;
		case PIXEL_BLEND_DOUBLESRCALPHA: strlcat(desc, "2*SrcA>:", size); break;
		case PIXEL_BLEND_DOUBLEINVSRCALPHA: strlcat(desc, "1-2*SrcA>:", size); break;
		case PIXEL_BLEND_DOUBLEDSTALPHA: strlcat(desc, "2*DstA>:", size); break;
		case PIXEL_BLEND_DOUBLEINVDSTALPHA: strlcat(desc, "1-2*DstA>:", size); break;
		case PIXEL_BLEND_FIX: strlcat(desc, "Fix>:", size); break;
		case PIXEL_BLEND_ZERO: strlcat(desc, "0>:", size); break;
		case PIXEL_BLEND_ONE: strlcat(desc, "1>:", size); break;
		}
	}
	else if (id->alphaBlendEq != 0 || id->alphaBlendSrc != 0 || id->alphaBlendDst != 0)
		valid = false;

	if (id->applyLogicOp)
		strlcat(desc, "Logic:", size);
	else if (id->clearMode)
		valid = false;
	if (id->applyFog)
		strlcat(desc, "Fog:", size);
	else if (id->clearMode)
		valid = false;

	/* Without the last colon */
	if (desc[0])
		desc[strlen(desc) - 1] = 0;
	else
		valid = false;
	if (!valid)
		invalid(desc, size);
}

void compute_sampler_id(SamplerID *id)
{
	int maxLevel, i;
	GETextureFormat fmt;
	bool clutPerLevel;

	memset(id, 0, sizeof(*id));

	id->useStandardBufw = true;
	id->overReadSafe = true;
	maxLevel = gstate_is_mipmap_enabled() ? gstate_texture_max_level() : 0;
	fmt = gstate_texture_format();
	for (i = 0; i <= maxLevel; ++i)
	{
		u32 addr = gstate_texture_address(i);
		int bufw, bitspp, w, h, bytes;

		if (!IsValidAddress(addr))
			id->hasInvalidPtr = true;

		bufw = GetTextureBufw(i, addr, fmt);
		bitspp = textureBitsPerPixel[fmt];
		/* We use a 16 byte minimum for all small bufws, so allow those as standard. */
		w = gstate_texture_width(i);
		if (bitspp == 0 || MAX(w, 128 / bitspp) != bufw)
			id->useStandardBufw = false;
		/* TODO: Verify 16 bit bufw align handling in DXT. */
		if (fmt >= GE_TFMT_DXT1 && w != bufw)
			id->useStandardBufw = false;

		h = gstate_texture_height(i);
		bytes = h * (bufw * bitspp) / 8;
		if (bitspp < 32 && !IsValidAddress(addr + bytes + (32 - bitspp) / 8))
			id->overReadSafe = false;

		id->cached.sizes[i].w = w;
		id->cached.sizes[i].h = h;
	}
	/* TODO: What specifically happens if these are above 11? */
	id->width0Shift = gstate.texsize[0] & 0xF;
	id->height0Shift = (gstate.texsize[0] >> 8) & 0xF;
	id->hasAnyMips = maxLevel != 0;

	id->texfmt = fmt;
	id->swizzle = gstate_is_texture_swizzled();
	/* With separate CLUTs, level n puts n above the index bits, wrapped to the CLUT: CLUT4 adds n * 16,
	 * CLUT8 with a 16-bit palette (512 entries) adds (n & 1) * 256, and the rest wrap back to 0 (gpu/probe exp90). */
	clutPerLevel = fmt == GE_TFMT_CLUT4 || (fmt == GE_TFMT_CLUT8 && gstate_clut_palette_format() != GE_CMODE_32BIT_ABGR8888);
	id->useSharedClut = !clutPerLevel || maxLevel == 0 || !gstate_is_mipmap_enabled() || gstate_is_clut_shared_for_mipmaps();
	if (gstate_is_texture_format_indexed())
	{
		id->clutfmt = gstate_clut_palette_format();
		id->hasClutMask = gstate_clut_index_mask() != 0xFF;
		id->hasClutShift = gstate_clut_index_shift() != 0;
		id->hasClutOffset = gstate_clut_index_start_pos() != 0;
		id->cached.clutFormat = gstate.clutformat;
	}

	id->clampS = gstate_is_tex_coord_clamped_s();
	id->clampT = gstate_is_tex_coord_clamped_t();

	id->useTextureAlpha = gstate_is_texture_alpha_used();
	id->useColorDoubling = gstate_is_color_doubling_enabled();
	id->texFunc = gstate_texture_function();
	if (id->texFunc > GE_TEXFUNC_ADD)
		id->texFunc = GE_TEXFUNC_ADD;

	if (id->texFunc == GE_TEXFUNC_BLEND)
		id->cached.texBlendColor = gstate_texture_env_col_rgb();
}

void describe_sampler_id(const SamplerID *id, char *desc, size_t size)
{
	const char *name;
	char dims[32];

	switch (id->texfmt)
	{
	case GE_TFMT_5650: name = "5650"; break;
	case GE_TFMT_5551: name = "5551"; break;
	case GE_TFMT_4444: name = "4444"; break;
	case GE_TFMT_8888: name = "8888"; break;
	case GE_TFMT_CLUT4: name = "CLUT4"; break;
	case GE_TFMT_CLUT8: name = "CLUT8"; break;
	case GE_TFMT_CLUT16: name = "CLUT16"; break;
	case GE_TFMT_CLUT32: name = "CLUT32"; break;
	case GE_TFMT_DXT1: name = "DXT1"; break;
	case GE_TFMT_DXT3: name = "DXT3"; break;
	case GE_TFMT_DXT5: name = "DXT5"; break;
	default: name = "INVALID"; break;
	}
	strlcpy(desc, name, size);
	switch (id->clutfmt)
	{
	case GE_CMODE_16BIT_BGR5650:
		switch (id->texfmt)
		{
		case GE_TFMT_CLUT4:
		case GE_TFMT_CLUT8:
		case GE_TFMT_CLUT16:
		case GE_TFMT_CLUT32:
			strlcat(desc, ":C5650", size);
			break;
		default:
			/* Ignore 0 clutfmt when no clut. */
			break;
		}
		break;
	case GE_CMODE_16BIT_ABGR5551: strlcat(desc, ":C5551", size); break;
	case GE_CMODE_16BIT_ABGR4444: strlcat(desc, ":C4444", size); break;
	case GE_CMODE_32BIT_ABGR8888: strlcat(desc, ":C8888", size); break;
	}
	if (id->swizzle)
		strlcat(desc, ":SWZ", size);
	if (!id->useSharedClut)
		strlcat(desc, ":CMIP", size);
	if (id->hasInvalidPtr)
		strlcat(desc, ":INV", size);
	if (id->hasClutMask)
		strlcat(desc, ":CMASK", size);
	if (id->hasClutShift)
		strlcat(desc, ":CSHF", size);
	if (id->hasClutOffset)
		strlcat(desc, ":COFF", size);
	if (id->clampS || id->clampT)
	{
		strlcat(desc, ":CL", size);
		if (id->clampS)
			strlcat(desc, "S", size);
		if (id->clampT)
			strlcat(desc, "T", size);
	}
	if (!id->useStandardBufw)
		strlcat(desc, ":BUFW", size);
	if (!id->overReadSafe)
		strlcat(desc, ":XRD", size);
	if (id->hasAnyMips)
		strlcat(desc, ":MIP", size);
	if (id->linear)
		strlcat(desc, ":LERP", size);
	if (id->fetch)
		strlcat(desc, ":FETCH", size);
	if (id->useTextureAlpha)
		strlcat(desc, ":A", size);
	if (id->useColorDoubling)
		strlcat(desc, ":DBL", size);
	switch (id->texFunc)
	{
	case GE_TEXFUNC_MODULATE:
		strlcat(desc, ":MOD", size);
		break;
	case GE_TEXFUNC_DECAL:
		strlcat(desc, ":DECAL", size);
		break;
	case GE_TEXFUNC_BLEND:
		strlcat(desc, ":BLEND", size);
		break;
	case GE_TEXFUNC_REPLACE:
		break;
	case GE_TEXFUNC_ADD:
		strlcat(desc, ":ADD", size);
		break;
	default:
		break;
	}
	snprintf(dims, sizeof(dims), ":W%dH%d", 1 << id->width0Shift, 1 << id->height0Shift);
	strlcat(desc, dims, size);
	if (id->width0Shift > 10 || id->height0Shift > 10)
		invalid(desc, size);
}
