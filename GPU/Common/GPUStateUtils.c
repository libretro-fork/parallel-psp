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

#include "ppsspp_config.h"

#include "Common/LogOnce.h"
#include "Core/CompatFlags.h"
#include "Core/Config.h"
#include "Core/System.h"
#include "GPU/ge_constants.h"
#include "GPU/GPUState.h"
#include "GPU/Common/DisplayRect.h"
#include "GPU/Common/GPUStateUtils.h"

bool IsStencilTestOutputDisabled(void)
{
	/* The mask applies on all stencil ops. */
	if (gstate_is_stencil_test_enabled() && (gstate.pmska & 0xFF) != 0xFF)
	{
		if (gstate_c.framebufFormat == GE_FORMAT_565)
			return true;
		return gstate_stencil_op_z_pass() == GE_STENCILOP_KEEP && gstate_stencil_op_z_fail() == GE_STENCILOP_KEEP && gstate_stencil_op_s_fail() == GE_STENCILOP_KEEP;
	}
	return true;
}

/* This is used to figure out when we can replace discard with alpha blending. */
bool NeedsTestDiscard(void)
{
	/* We assume this is called only when enabled and not trivially true (may also be for color testing.) */
	if (gstate_is_stencil_test_enabled() && (gstate.pmska & 0xFF) != 0xFF)
		return true;
	if (gstate_is_depth_test_enabled() && gstate_is_depth_write_enabled())
		return true;
	if (!gstate_is_alpha_blend_enabled())
		return true;
	if (gstate_blend_func_a() != GE_SRCBLEND_SRCALPHA && gstate_blend_func_a() != GE_SRCBLEND_DOUBLESRCALPHA)
		return true;
	/* GE_DSTBLEND_DOUBLEINVSRCALPHA is actually inverse double src alpha, and doubling zero is still zero. */
	if (gstate_blend_func_b() != GE_DSTBLEND_INVSRCALPHA && gstate_blend_func_b() != GE_DSTBLEND_DOUBLEINVSRCALPHA)
	{
		if (gstate_blend_func_b() != GE_DSTBLEND_FIXB || gstate_fix_b() != 0xFFFFFF)
			return true;
	}
	if (gstate_blend_eq() != GE_BLENDMODE_MUL_AND_ADD && gstate_blend_eq() != GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE)
		return true;
	if (gstate_is_logic_op_enabled() && gstate_logic_op() != GE_LOGIC_COPY)
		return true;

	return false;
}

bool IsAlphaTestTriviallyTrue(void)
{
	switch (gstate_alpha_test_function())
	{
	case GE_COMP_NEVER:
		return false;

	case GE_COMP_ALWAYS:
		return true;

	case GE_COMP_GEQUAL:
		if (gstate_c.vertexFullAlpha && (gstate_c.textureSolidAlpha || !gstate_is_texture_alpha_used()))
			return true; /* If alpha is full, it doesn't matter what the ref value is. */
		return gstate_alpha_test_ref() == 0;

		/* Non-zero check. If we have no depth testing (and thus no depth writing), and an alpha func that will result in no change if zero alpha, get rid of the alpha test.
		 * Speeds up Lumines by a LOT on PowerVR. */
	case GE_COMP_NOTEQUAL:
		if (gstate_alpha_test_ref() == 255)
		{
			/* Likely to be rare. Let's just skip the vertexFullAlpha optimization here instead of adding
			 * complicated code to discard the draw or whatnot. */
			return false;
		}
		/* fallthrough */

	case GE_COMP_GREATER:
	{
		/* If the texture and vertex only use 1.0 alpha, then the ref value doesn't matter. */
		if (gstate_c.vertexFullAlpha && (gstate_c.textureSolidAlpha || !gstate_is_texture_alpha_used()))
			return true;
		return gstate_alpha_test_ref() == 0 && !NeedsTestDiscard();
	}

	case GE_COMP_LEQUAL:
		return gstate_alpha_test_ref() == 255;

	case GE_COMP_EQUAL:
	case GE_COMP_LESS:
		return false;

	default:
		return false;
	}
}

bool IsAlphaTestAgainstZero(void)
{
	return gstate_alpha_test_ref() == 0 && gstate_alpha_test_mask() == 0xFF;
}

bool IsColorTestAgainstZero(void)
{
	return gstate_color_test_ref() == 0 && gstate_color_test_mask() == 0xFFFFFF;
}

bool IsColorTestTriviallyTrue(void)
{
	switch (gstate_color_test_function())
	{
	case GE_COMP_NEVER:
		return false;

	case GE_COMP_ALWAYS:
		return true;

	case GE_COMP_EQUAL:
	case GE_COMP_NOTEQUAL:
		return false;
	default:
		return false;
	}
}

bool IsDepthTestEffectivelyDisabled(void)
{
	if (!gstate_is_depth_test_enabled())
		return true;
	/* We can ignore stencil, because ALWAYS and disabled choose the same stencil path. */
	if (gstate_depth_test_function() != GE_COMP_ALWAYS)
		return false;
	return !gstate_is_depth_write_enabled();
}

static const bool nonAlphaSrcFactors[16] = {
	true, /* GE_SRCBLEND_DSTCOLOR, */
	true, /* GE_SRCBLEND_INVDSTCOLOR, */
	false, /* GE_SRCBLEND_SRCALPHA, */
	false, /* GE_SRCBLEND_INVSRCALPHA, */
	true, /* GE_SRCBLEND_DSTALPHA, */
	true, /* GE_SRCBLEND_INVDSTALPHA, */
	false, /* GE_SRCBLEND_DOUBLESRCALPHA, */
	false, /* GE_SRCBLEND_DOUBLEINVSRCALPHA, */
	true, /* GE_SRCBLEND_DOUBLEDSTALPHA, */
	true, /* GE_SRCBLEND_DOUBLEINVDSTALPHA, */
	true, /* GE_SRCBLEND_FIXA, */
	true,
	true,
	true,
	true,
	true,
};

static const bool nonAlphaDestFactors[16] = {
	true, /* GE_DSTBLEND_SRCCOLOR, */
	true, /* GE_DSTBLEND_INVSRCCOLOR, */
	false, /* GE_DSTBLEND_SRCALPHA, */
	false, /* GE_DSTBLEND_INVSRCALPHA, */
	true, /* GE_DSTBLEND_DSTALPHA, */
	true, /* GE_DSTBLEND_INVDSTALPHA, */
	false, /* GE_DSTBLEND_DOUBLESRCALPHA, */
	false, /* GE_DSTBLEND_DOUBLEINVSRCALPHA, */
	true, /* GE_DSTBLEND_DOUBLEDSTALPHA, */
	true, /* GE_DSTBLEND_DOUBLEINVDSTALPHA, */
	true, /* GE_DSTBLEND_FIXB, */
	true,
	true,
	true,
	true,
	true,
};

ReplaceAlphaType ReplaceAlphaWithStencil(ReplaceBlendType replaceBlend)
{
	if (IsStencilTestOutputDisabled() || gstate_is_mode_clear())
		return REPLACE_ALPHA_NO;

	if (replaceBlend != REPLACE_BLEND_NO && replaceBlend != REPLACE_BLEND_READ_FRAMEBUFFER)
	{
		if (nonAlphaSrcFactors[gstate_blend_func_a()] && nonAlphaDestFactors[gstate_blend_func_b()])
			return REPLACE_ALPHA_YES;
		else if (gstate_c_use(GPU_USE_DUALSOURCE_BLEND))
			return REPLACE_ALPHA_DUALSOURCE;
		else
			return REPLACE_ALPHA_NO;
	}

	if (replaceBlend == REPLACE_BLEND_BLUE_TO_ALPHA)
		return REPLACE_ALPHA_NO; /* irrelevant */

	return REPLACE_ALPHA_YES;
}

StencilValueType ReplaceAlphaWithStencilType(void)
{
	switch (gstate_c.framebufFormat)
	{
	case GE_FORMAT_565:
		/* There's never a stencil value.  Maybe the right alpha is 1? */
		return STENCIL_VALUE_ONE;

	case GE_FORMAT_5551:
		switch (gstate_stencil_op_z_pass())
		{
			/* Technically, this should only ever use zero/one. */
		case GE_STENCILOP_REPLACE:
			return (gstate_stencil_test_ref() & 0x80) != 0 ? STENCIL_VALUE_ONE : STENCIL_VALUE_ZERO;

			/* Decrementing always zeros, since there's only one bit. */
		case GE_STENCILOP_DECR:
		case GE_STENCILOP_ZERO:
			return STENCIL_VALUE_ZERO;

			/* Incrementing always fills, since there's only one bit. */
		case GE_STENCILOP_INCR:
			return STENCIL_VALUE_ONE;

		case GE_STENCILOP_INVERT:
			return STENCIL_VALUE_INVERT;

		case GE_STENCILOP_KEEP:
			return STENCIL_VALUE_KEEP;
		}
		break;

	case GE_FORMAT_4444:
	case GE_FORMAT_8888:
	default:
		switch (gstate_stencil_op_z_pass())
		{
		case GE_STENCILOP_REPLACE:
			/* TODO: Could detect zero here and force ZERO - less uniform updates? */
			return STENCIL_VALUE_UNIFORM;

		case GE_STENCILOP_ZERO:
			return STENCIL_VALUE_ZERO;

		case GE_STENCILOP_DECR:
			return gstate_c.framebufFormat == GE_FORMAT_4444 ? STENCIL_VALUE_DECR_4BIT : STENCIL_VALUE_DECR_8BIT;

		case GE_STENCILOP_INCR:
			return gstate_c.framebufFormat == GE_FORMAT_4444 ? STENCIL_VALUE_INCR_4BIT : STENCIL_VALUE_INCR_8BIT;

		case GE_STENCILOP_INVERT:
			return STENCIL_VALUE_INVERT;

		case GE_STENCILOP_KEEP:
			return STENCIL_VALUE_KEEP;
		}
		break;
	}

	return STENCIL_VALUE_KEEP;
}

ReplaceBlendType ReplaceBlendWithShader(GEBufferFormat bufferFormat)
{
	GEBlendMode eq;
	GEBlendSrcFactor funcA;
	GEBlendDstFactor funcB;

	if (gstate_c.blueToAlpha)
		return REPLACE_BLEND_BLUE_TO_ALPHA;

	if (!gstate_is_alpha_blend_enabled() || gstate_is_mode_clear())
		return REPLACE_BLEND_NO;

	eq = gstate_blend_eq();
	/* Let's get the non-factor modes out of the way first. */
	switch (eq)
	{
	case GE_BLENDMODE_ABSDIFF:
		return REPLACE_BLEND_READ_FRAMEBUFFER;

	case GE_BLENDMODE_MIN:
	case GE_BLENDMODE_MAX:
		if (gstate_c_use(GPU_USE_BLEND_MINMAX))
			return REPLACE_BLEND_STANDARD;
		else
			return REPLACE_BLEND_READ_FRAMEBUFFER;

	case GE_BLENDMODE_MUL_AND_ADD:
	case GE_BLENDMODE_MUL_AND_SUBTRACT:
	case GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE:
		/* Other blend equations simply don't blend on hardware. */
		break;

	default:
		return REPLACE_BLEND_NO;
	}

	funcA = gstate_blend_func_a();
	funcB = gstate_blend_func_b();

	switch (funcA)
	{
	case GE_SRCBLEND_DOUBLESRCALPHA:
	case GE_SRCBLEND_DOUBLEINVSRCALPHA:
		/* 2x alpha in the source function and not in the dest = source color doubling.
		 * Even dest alpha is safe, since we're moving the * 2.0 into the src color. */
		switch (funcB)
		{
		case GE_DSTBLEND_SRCCOLOR:
		case GE_DSTBLEND_INVSRCCOLOR:
			/* When inversing, alpha clamping isn't an issue. */
			if (funcA == GE_SRCBLEND_DOUBLEINVSRCALPHA)
				return REPLACE_BLEND_2X_ALPHA;
			/* Can't double, we need the source color to be correct.
			 * Doubling only alpha would clamp the src alpha incorrectly. */
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		case GE_DSTBLEND_DOUBLEDSTALPHA:
		case GE_DSTBLEND_DOUBLEINVDSTALPHA:
			if (bufferFormat == GE_FORMAT_565)
				return REPLACE_BLEND_2X_ALPHA;
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		case GE_DSTBLEND_DOUBLESRCALPHA:
			/* We can't technically do this correctly (due to clamping) without reading the dst color.
			 * Using a copy isn't accurate either, though, when there's overlap. */
			if (gstate_c_use(GPU_USE_FRAMEBUFFER_FETCH))
				return REPLACE_BLEND_READ_FRAMEBUFFER;
			return REPLACE_BLEND_PRE_SRC_2X_ALPHA;

		case GE_DSTBLEND_DOUBLEINVSRCALPHA:
			/* For the inverse, doubling alpha is safe, because it will clamp correctly. */
			return REPLACE_BLEND_PRE_SRC_2X_ALPHA;

		case GE_DSTBLEND_SRCALPHA:
		case GE_DSTBLEND_INVSRCALPHA:
		case GE_DSTBLEND_DSTALPHA:
		case GE_DSTBLEND_INVDSTALPHA:
		case GE_DSTBLEND_FIXB:
		default:
			/* TODO: Could use vertexFullAlpha, but it's not calculated yet.
			 * This outputs the original alpha for the dest factor. */
			return REPLACE_BLEND_PRE_SRC;
		}

	case GE_SRCBLEND_DOUBLEDSTALPHA:
		switch (funcB)
		{
		case GE_DSTBLEND_SRCCOLOR:
		case GE_DSTBLEND_INVSRCCOLOR:
			if (bufferFormat == GE_FORMAT_565)
			{
				/* Dest alpha should be zero. */
				return REPLACE_BLEND_STANDARD;
			}
			/* Can't double, we need the source color to be correct. */
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		case GE_DSTBLEND_DOUBLEDSTALPHA:
		case GE_DSTBLEND_DOUBLEINVDSTALPHA:
			if (bufferFormat == GE_FORMAT_565)
			{
				/* Both blend factors are 0 or 1, no need to read it, since it's known.
				 * Doubling will have no effect here. */
				return REPLACE_BLEND_STANDARD;
			}
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		case GE_DSTBLEND_DOUBLESRCALPHA:
		case GE_DSTBLEND_DOUBLEINVSRCALPHA:
			if (bufferFormat == GE_FORMAT_565)
				return REPLACE_BLEND_2X_ALPHA;
			/* Double both src (for dst alpha) and alpha (for dst factor.)
			 * But to be accurate (clamping), we need to read the dst color. */
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		case GE_DSTBLEND_SRCALPHA:
		case GE_DSTBLEND_INVSRCALPHA:
		case GE_DSTBLEND_DSTALPHA:
		case GE_DSTBLEND_INVDSTALPHA:
		case GE_DSTBLEND_FIXB:
		default:
			if (bufferFormat == GE_FORMAT_565)
				return REPLACE_BLEND_STANDARD;
			/* We can't technically do this correctly (due to clamping) without reading the dst alpha. */
			return REPLACE_BLEND_READ_FRAMEBUFFER;
		}

	case GE_SRCBLEND_DOUBLEINVDSTALPHA:
		/* Inverse double dst alpha is tricky.  Doubling the src color is probably the wrong direction,
		 * halving might be more correct.  We really need to read the dst color. */
		switch (funcB)
		{
		case GE_DSTBLEND_SRCCOLOR:
		case GE_DSTBLEND_INVSRCCOLOR:
		case GE_DSTBLEND_DOUBLEDSTALPHA:
		case GE_DSTBLEND_DOUBLEINVDSTALPHA:
			if (bufferFormat == GE_FORMAT_565)
				return REPLACE_BLEND_STANDARD;
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		case GE_DSTBLEND_DOUBLESRCALPHA:
		case GE_DSTBLEND_DOUBLEINVSRCALPHA:
			if (bufferFormat == GE_FORMAT_565)
				return REPLACE_BLEND_2X_ALPHA;
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		case GE_DSTBLEND_SRCALPHA:
		case GE_DSTBLEND_INVSRCALPHA:
		case GE_DSTBLEND_DSTALPHA:
		case GE_DSTBLEND_INVDSTALPHA:
		case GE_DSTBLEND_FIXB:
		default:
			if (bufferFormat == GE_FORMAT_565)
				return REPLACE_BLEND_STANDARD;
			return REPLACE_BLEND_READ_FRAMEBUFFER;
		}

	case GE_SRCBLEND_FIXA:
	default:
		switch (funcB)
		{
		case GE_DSTBLEND_DOUBLESRCALPHA:
		{
			/* L.A. Rush ends up here (detail textures at the end of the frame). It uses FIXA = 0 (no src color contribution)
			 * but I still can't find a way to replicate the formula.
			 * If our framebuffer was floating point we could make it work (since that turns off clamping before blending)
			 * by just doubling src_alpha in the shader.
			 *
			 * It might be possible to replicate it if we implement a 2-pass decomposition:
			 * * First pass just does:
			 *   src=ZERO dst=SRC_ALPHA.
			 * * Second pass renders with white input color. To double the resulting destination color:
			 *   src=DST_COLOR dst=ONE */
			return REPLACE_BLEND_READ_FRAMEBUFFER;
		}

		case GE_DSTBLEND_DOUBLEINVSRCALPHA:
			/* Doubling alpha is safe for the inverse, will clamp to zero either way. */
			return REPLACE_BLEND_2X_ALPHA;

		case GE_DSTBLEND_DOUBLEDSTALPHA:
		case GE_DSTBLEND_DOUBLEINVDSTALPHA:
			if (bufferFormat == GE_FORMAT_565)
			{
				/* Alpha is irrelevant with this format. */
				return REPLACE_BLEND_STANDARD;
			}
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		case GE_DSTBLEND_FIXB:
		default:
			if (gstate_fix_a() == 0xFFFFFF && gstate_fix_b() == 0x000000)
			{
				/* Some games specify this. Some GPUs may prefer blending off entirely. */
				return REPLACE_BLEND_NO;
			}
			else if (gstate_fix_a() == 0xFFFFFF || gstate_fix_a() == 0x000000 || gstate_fix_b() == 0xFFFFFF || gstate_fix_b() == 0x000000)
			{
				/* We can represent this with standard factors. */
				return REPLACE_BLEND_STANDARD;
			}
			else
			{
				/* Multiply the src color in the shader, that way it's always accurate. */
				return REPLACE_BLEND_PRE_SRC;
			}

		case GE_DSTBLEND_SRCCOLOR:
		case GE_DSTBLEND_INVSRCCOLOR:
		case GE_DSTBLEND_SRCALPHA:
		case GE_DSTBLEND_INVSRCALPHA:
		case GE_DSTBLEND_DSTALPHA:
		case GE_DSTBLEND_INVDSTALPHA:
			return REPLACE_BLEND_STANDARD;
		}

	case GE_SRCBLEND_DSTCOLOR:
	case GE_SRCBLEND_INVDSTCOLOR:
	case GE_SRCBLEND_SRCALPHA:
	case GE_SRCBLEND_INVSRCALPHA:
	case GE_SRCBLEND_DSTALPHA:
	case GE_SRCBLEND_INVDSTALPHA:
		switch (funcB)
		{
		case GE_DSTBLEND_DOUBLESRCALPHA:
			if (funcA == GE_SRCBLEND_SRCALPHA || funcA == GE_SRCBLEND_INVSRCALPHA)
			{
				/* Can't safely double alpha, will clamp.  However, a copy may easily be worse due to overlap. */
				if (gstate_c_use(GPU_USE_FRAMEBUFFER_FETCH))
					return REPLACE_BLEND_READ_FRAMEBUFFER;
				/* Hm, this is similar to the L.A. Rush case above. This will not be accurate.
				 * Wonder in which games we encounter this? */
				return REPLACE_BLEND_PRE_SRC_2X_ALPHA;
			}
			else
			{
				/* This means dst alpha/color is used in the src factor.
				 * Unfortunately, copying here causes overlap problems in Silent Hill games (it seems?)
				 * We will just hope that doubling alpha for the dst factor will not clamp too badly. */
				if (gstate_c_use(GPU_USE_FRAMEBUFFER_FETCH))
					return REPLACE_BLEND_READ_FRAMEBUFFER;
				/* Hm, this is similar to the L.A. Rush case above. This will not be accurate.
				 * Wonder in which games we encounter this? One example is MotorStorm. */
				return REPLACE_BLEND_2X_ALPHA;
			}

		case GE_DSTBLEND_DOUBLEINVSRCALPHA:
			/* For inverse, things are simpler.  Clamping isn't an issue, as long as we avoid
			 * messing with the other factor's components. */
			if (funcA == GE_SRCBLEND_SRCALPHA || funcA == GE_SRCBLEND_INVSRCALPHA)
				return REPLACE_BLEND_PRE_SRC_2X_ALPHA;
			return REPLACE_BLEND_2X_ALPHA;

		case GE_DSTBLEND_DOUBLEDSTALPHA:
		case GE_DSTBLEND_DOUBLEINVDSTALPHA:
			if (bufferFormat == GE_FORMAT_565)
				return REPLACE_BLEND_STANDARD;
			return REPLACE_BLEND_READ_FRAMEBUFFER;

		default:
			return REPLACE_BLEND_STANDARD;
		}
	}

	/* Should never get here. */
	return REPLACE_BLEND_STANDARD;
}

/* Viewport and scissor really could be treated entirely separately, but the non-buffered case is nicer by doing them "together". */
void ConvertViewportAndScissor(bool useBufferedRendering, float renderWidth, float renderHeight, int bufferWidth, int bufferHeight, ViewportAndScissor *out)
{
	/* Scissor. The scissor needs to be offset by the framebuffer offset. */
	const int scissorX1 = gstate_scissor_x1();
	const int scissorY1 = gstate_scissor_y1();
	const int scissorW = gstate_scissor_x2() + 1 - scissorX1;
	const int scissorH = gstate_scissor_y2() + 1 - scissorY1;

	if (useBufferedRendering)
	{
		const float renderWidthFactor = (float)renderWidth / (float)bufferWidth;
		const float renderHeightFactor = (float)renderHeight / (float)bufferHeight;

		if (scissorW < 0 || scissorH < 0)
		{
			/* Bad scissor, kill all drawing with a valid scissor setup. */
			out->scissorX = 0;
			out->scissorY = 0;
			out->scissorW = 0;
			out->scissorH = 0;
		}
		else
		{
			out->scissorX = (scissorX1 + gstate_c.curRTOffsetX) * renderWidthFactor;
			out->scissorY = (scissorY1 + gstate_c.curRTOffsetY) * renderHeightFactor;
			out->scissorW = scissorW * renderWidthFactor;
			out->scissorH = scissorH * renderHeightFactor;
		}
		out->viewportX = 0.0f;
		out->viewportY = 0.0f;
		out->viewportW = gstate_c.curRTWidth * renderWidthFactor;
		out->viewportH = gstate_c.curRTHeight * renderHeightFactor;
	}
	else
	{
		/* Hacky path for non-buffered rendering. */
		float pixelW = g_CoreParameter.pixelWidth;
		float pixelH = g_CoreParameter.pixelHeight;
		FRect rc;
		float displayOffsetX;
		float displayOffsetY;
		float renderWidthFactor;
		float renderHeightFactor;

		CalculateDisplayOutputRect(&rc, pixelW, pixelH);
		displayOffsetX = rc.x;
		displayOffsetY = rc.y;
		renderWidth = rc.w;
		renderHeight = rc.h;
		renderWidthFactor = renderWidth / 480.0f;
		renderHeightFactor = renderHeight / 272.0f;
		if (scissorW < 0 || scissorH < 0)
		{
			/* Bad scissor, kill all drawing with a valid scissor setup. */
			out->scissorX = 0;
			out->scissorY = 0;
			out->scissorW = 0;
			out->scissorH = 0;
		}
		else
		{
			out->scissorX = displayOffsetX + (scissorX1 + gstate_c.curRTOffsetX) * renderWidthFactor;
			out->scissorY = displayOffsetY + (scissorY1 + gstate_c.curRTOffsetY) * renderHeightFactor;
			out->scissorW = scissorW * renderWidthFactor;
			out->scissorH = scissorH * renderHeightFactor;
		}

		out->viewportX = displayOffsetX;
		out->viewportY = displayOffsetY;
		out->viewportW = gstate_c.curRTWidth * renderWidthFactor;
		out->viewportH = gstate_c.curRTHeight * renderHeightFactor;
	}
}

static const GenericBlendFactor genericALookup[11] = {
	BLENDFACTOR_DST_COLOR,
	BLENDFACTOR_ONE_MINUS_DST_COLOR,
	BLENDFACTOR_SRC_ALPHA,
	BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
	BLENDFACTOR_DST_ALPHA,
	BLENDFACTOR_ONE_MINUS_DST_ALPHA,
	BLENDFACTOR_SRC_ALPHA, /* GE_SRCBLEND_DOUBLESRCALPHA */
	BLENDFACTOR_ONE_MINUS_SRC_ALPHA, /* GE_SRCBLEND_DOUBLEINVSRCALPHA */
	BLENDFACTOR_DST_ALPHA, /* GE_SRCBLEND_DOUBLEDSTALPHA */
	BLENDFACTOR_ONE_MINUS_DST_ALPHA, /* GE_SRCBLEND_DOUBLEINVDSTALPHA */
	BLENDFACTOR_CONSTANT_COLOR, /* FIXA */
};

static const GenericBlendFactor genericBLookup[11] = {
	BLENDFACTOR_SRC_COLOR,
	BLENDFACTOR_ONE_MINUS_SRC_COLOR,
	BLENDFACTOR_SRC_ALPHA,
	BLENDFACTOR_ONE_MINUS_SRC_ALPHA,
	BLENDFACTOR_DST_ALPHA,
	BLENDFACTOR_ONE_MINUS_DST_ALPHA,
	BLENDFACTOR_SRC_ALPHA, /* GE_SRCBLEND_DOUBLESRCALPHA */
	BLENDFACTOR_ONE_MINUS_SRC_ALPHA, /* GE_SRCBLEND_DOUBLEINVSRCALPHA */
	BLENDFACTOR_DST_ALPHA, /* GE_SRCBLEND_DOUBLEDSTALPHA */
	BLENDFACTOR_ONE_MINUS_DST_ALPHA, /* GE_SRCBLEND_DOUBLEINVDSTALPHA */
	BLENDFACTOR_CONSTANT_COLOR, /* FIXB */
};

static const GenericBlendEq eqLookupNoMinMax[] = {
	BLENDEQ_ADD,
	BLENDEQ_SUBTRACT,
	BLENDEQ_REVERSE_SUBTRACT,
	BLENDEQ_ADD, /* GE_BLENDMODE_MIN */
	BLENDEQ_ADD, /* GE_BLENDMODE_MAX */
	BLENDEQ_ADD, /* GE_BLENDMODE_ABSDIFF */
	BLENDEQ_ADD,
	BLENDEQ_ADD,
};

static const GenericBlendEq eqLookup[] = {
	BLENDEQ_ADD,
	BLENDEQ_SUBTRACT,
	BLENDEQ_REVERSE_SUBTRACT,
	BLENDEQ_MIN, /* GE_BLENDMODE_MIN */
	BLENDEQ_MAX, /* GE_BLENDMODE_MAX */
	BLENDEQ_MAX, /* GE_BLENDMODE_ABSDIFF */
	BLENDEQ_ADD,
	BLENDEQ_ADD,
};

static INLINE void set_factors(GenericBlendState *state, GenericBlendFactor srcC, GenericBlendFactor dstC, GenericBlendFactor srcA, GenericBlendFactor dstA)
{
	state->srcColor = srcC;
	state->dstColor = dstC;
	state->srcAlpha = srcA;
	state->dstAlpha = dstA;
}

static INLINE void set_equation(GenericBlendState *state, GenericBlendEq eqC, GenericBlendEq eqA)
{
	state->eqColor = eqC;
	state->eqAlpha = eqA;
}

static INLINE void set_blend_color(GenericBlendState *state, uint32_t color, uint8_t alpha)
{
	state->blendColor = color | ((uint32_t)alpha << 24);
	state->useBlendColor = true;
}

static GenericBlendFactor toDualSource(GenericBlendFactor blendfunc)
{
	switch (blendfunc)
	{
	case BLENDFACTOR_SRC_ALPHA:
		return BLENDFACTOR_SRC1_ALPHA;
	case BLENDFACTOR_ONE_MINUS_SRC_ALPHA:
		return BLENDFACTOR_ONE_MINUS_SRC1_ALPHA;
	default:
		return blendfunc;
	}
}

static GenericBlendFactor blendColor2Func(u32 fix, bool *approx)
{
	int r;
	int g;
	int b;

	if (fix == 0xFFFFFF)
		return BLENDFACTOR_ONE;
	if (fix == 0)
		return BLENDFACTOR_ZERO;

	/* Otherwise, it's approximate if we pick ONE/ZERO. */
	*approx = true;

	/* Within 1%. */
	r = fix & 0xFF;
	g = (fix >> 8) & 0xFF;
	b = (fix >> 16) & 0xFF;
	if (r >= 253 && g >= 253 && b >= 253)
		return BLENDFACTOR_ONE;
	else if (r <= 2 && g <= 2 && b <= 2)
		return BLENDFACTOR_ZERO;
	return BLENDFACTOR_INVALID;
}

static INLINE int iabs(int x)
{
	return x >= 0 ? x : -x;
}

static INLINE bool blendColorSimilar(uint32_t a, uint32_t b, int margin)
{
	int diffx = iabs((a & 0xff) - (b & 0xff));
	int diffy = iabs(((a >> 8) & 0xff) - ((b >> 8) & 0xff));
	int diffz = iabs(((a >> 16) & 0xff) - ((b >> 16) & 0xff));

	if (diffx <= margin && diffy <= margin && diffz <= margin)
		return true;
	return false;
}

/* Try to simulate some common logic ops by using blend, if needed.
 * The shader might also need modification, the below function SimulateLogicOpShaderTypeIfNeeded
 * takes care of that. */
static bool SimulateLogicOpIfNeeded(GenericBlendState *blendState)
{
	if (!gstate_is_logic_op_enabled())
		return false;

	/* Note: our shader solution applies logic ops BEFORE blending, not correctly after.
	 * This is however fine for the most common ones, like CLEAR/NOOP/SET, etc. */
	if (!gstate_c_use(GPU_USE_LOGIC_OP))
	{
		switch (gstate_logic_op())
		{
		case GE_LOGIC_CLEAR:
			blendState->srcColor = BLENDFACTOR_ZERO;
			blendState->dstColor = BLENDFACTOR_ZERO;
			blendState->eqColor = BLENDEQ_ADD;
			return true;
		case GE_LOGIC_AND:
		case GE_LOGIC_AND_REVERSE:
			WARN_LOG_ONCE(d3dLogicOpAnd, LOG_G3D, "Unsupported AND logic op: %x", gstate_logic_op());
			break;
		case GE_LOGIC_COPY:
			/* This is the same as off. */
			break;
		case GE_LOGIC_COPY_INVERTED:
			/* Handled in the shader. */
			break;
		case GE_LOGIC_AND_INVERTED:
		case GE_LOGIC_NOR:
		case GE_LOGIC_NAND:
		case GE_LOGIC_EQUIV:
			/* Handled in the shader. */
			WARN_LOG_ONCE(d3dLogicOpAndInverted, LOG_G3D, "Attempted invert for logic op: %x", gstate_logic_op());
			break;
		case GE_LOGIC_INVERTED:
			blendState->srcColor = BLENDFACTOR_ONE;
			blendState->dstColor = BLENDFACTOR_ONE;
			blendState->eqColor = BLENDEQ_SUBTRACT;
			WARN_LOG_ONCE(d3dLogicOpInverted, LOG_G3D, "Attempted inverse for logic op: %x", gstate_logic_op());
			return true;
		case GE_LOGIC_NOOP:
			blendState->srcColor = BLENDFACTOR_ZERO;
			blendState->dstColor = BLENDFACTOR_ONE;
			blendState->eqColor = BLENDEQ_ADD;
			return true;
		case GE_LOGIC_XOR:
			WARN_LOG_ONCE(d3dLogicOpOrXor, LOG_G3D, "Unsupported XOR logic op: %x", gstate_logic_op());
			break;
		case GE_LOGIC_OR:
		case GE_LOGIC_OR_INVERTED:
			/* Inverted in shader. */
			blendState->srcColor = BLENDFACTOR_ONE;
			blendState->dstColor = BLENDFACTOR_ONE;
			blendState->eqColor = BLENDEQ_ADD;
			WARN_LOG_ONCE(d3dLogicOpOr, LOG_G3D, "Attempted or for logic op: %x", gstate_logic_op());
			return true;
		case GE_LOGIC_OR_REVERSE:
			WARN_LOG_ONCE(d3dLogicOpOrReverse, LOG_G3D, "Unsupported OR REVERSE logic op: %x", gstate_logic_op());
			break;
		case GE_LOGIC_SET:
			blendState->srcColor = BLENDFACTOR_ONE;
			blendState->dstColor = BLENDFACTOR_ONE;
			blendState->eqColor = BLENDEQ_ADD;
			WARN_LOG_ONCE(d3dLogicOpSet, LOG_G3D, "Attempted set for logic op: %x", gstate_logic_op());
			return true;
		}
	}
	else
	{
		/* Even if we support hardware logic ops, alpha is handled wrong.
		 * It's better to override blending for the simple cases. */
		switch (gstate_logic_op())
		{
		case GE_LOGIC_CLEAR:
			blendState->srcColor = BLENDFACTOR_ZERO;
			blendState->dstColor = BLENDFACTOR_ZERO;
			blendState->eqColor = BLENDEQ_ADD;
			return true;
		case GE_LOGIC_NOOP:
			blendState->srcColor = BLENDFACTOR_ZERO;
			blendState->dstColor = BLENDFACTOR_ONE;
			blendState->eqColor = BLENDEQ_ADD;
			return true;

		default:
			/* Let's hope hardware gets it right. */
			return false;
		}
	}
	return false;
}

/* Choose the shader part of the above logic op fallback simulation. */
SimulateLogicOpType SimulateLogicOpShaderTypeIfNeeded(void)
{
	if (!gstate_c_use(GPU_USE_LOGIC_OP) && gstate_is_logic_op_enabled())
	{
		switch (gstate_logic_op())
		{
		case GE_LOGIC_COPY_INVERTED:
		case GE_LOGIC_AND_INVERTED:
		case GE_LOGIC_OR_INVERTED:
		case GE_LOGIC_NOR:
		case GE_LOGIC_NAND:
		case GE_LOGIC_EQUIV:
			return LOGICOPTYPE_INVERT;
		case GE_LOGIC_INVERTED:
			return LOGICOPTYPE_ONE;
		case GE_LOGIC_SET:
			return LOGICOPTYPE_ONE;
		default:
			return LOGICOPTYPE_NORMAL;
		}
	}
	return LOGICOPTYPE_NORMAL;
}

void ApplyStencilReplaceAndLogicOpIgnoreBlend(ReplaceAlphaType replaceAlphaWithStencil, GenericBlendState *blendState)
{
	StencilValueType stencilType = STENCIL_VALUE_KEEP;
	GenericBlendFactor srcBlend;
	GenericBlendFactor dstBlend;
	GenericBlendEq blendEq;

	if (replaceAlphaWithStencil == REPLACE_ALPHA_YES)
		stencilType = ReplaceAlphaWithStencilType();

	/* Normally, we would add src + 0 with blending off, but the logic op may have us do differently. */
	srcBlend = BLENDFACTOR_ONE;
	dstBlend = BLENDFACTOR_ZERO;
	blendEq = BLENDEQ_ADD;

	/* We're not blending, but we may still want to "blend" for stencil.
	 * This is only useful for INCR/DECR/INVERT.  Others can write directly. */
	switch (stencilType)
	{
	case STENCIL_VALUE_INCR_4BIT:
	case STENCIL_VALUE_INCR_8BIT:
		/* We'll add the incremented value output by the shader. */
		blendState->blendEnabled = true;
		set_factors(blendState, srcBlend, dstBlend, BLENDFACTOR_ONE, BLENDFACTOR_ONE);
		set_equation(blendState, blendEq, BLENDEQ_ADD);
		break;

	case STENCIL_VALUE_DECR_4BIT:
	case STENCIL_VALUE_DECR_8BIT:
		/* We'll subtract the incremented value output by the shader. */
		blendState->blendEnabled = true;
		set_factors(blendState, srcBlend, dstBlend, BLENDFACTOR_ONE, BLENDFACTOR_ONE);
		set_equation(blendState, blendEq, BLENDEQ_SUBTRACT);
		break;

	case STENCIL_VALUE_INVERT:
		/* The shader will output one, and reverse subtracting will essentially invert. */
		blendState->blendEnabled = true;
		set_factors(blendState, srcBlend, dstBlend, BLENDFACTOR_ONE, BLENDFACTOR_ONE);
		set_equation(blendState, blendEq, BLENDEQ_REVERSE_SUBTRACT);
		break;

	default:
		if (srcBlend == BLENDFACTOR_ONE && dstBlend == BLENDFACTOR_ZERO && blendEq == BLENDEQ_ADD)
		{
			blendState->blendEnabled = false;
		}
		else
		{
			blendState->blendEnabled = true;
			set_factors(blendState, srcBlend, dstBlend, BLENDFACTOR_ONE, BLENDFACTOR_ZERO);
			set_equation(blendState, blendEq, BLENDEQ_ADD);
		}
		break;
	}
}

enum FBReadSetting
{
	FB_READ_FORCED,
	FB_READ_ALLOWED,
	FB_READ_DISALLOWED
};
typedef enum FBReadSetting FBReadSetting;

/* If we can we emulate the colorMask by simply toggling the full R G B A masks offered
 * by modern hardware, we do that. This is 99.9% of the time.
 * When that's not enough, we fall back on a technique similar to shader blending,
 * we read from the framebuffer (or a copy of it).
 * We also prepare uniformMask so that if doing this in the shader gets forced-on,
 * we have the right mask already. */
static void ConvertMaskState(GenericMaskState *maskState, FBReadSetting useShader)
{
	uint32_t colorMask;
	int i;

	if (gstate_c.blueToAlpha)
	{
		maskState->applyFramebufferRead = false;
		maskState->uniformMask = 0xFF000000;
		maskState->channelMask = 0x8;
		return;
	}

	/* Invert to convert masks from the PSP's format where 1 is don't draw to PC where 1 is draw. */
	colorMask = ~((gstate.pmskc & 0xFFFFFF) | (gstate.pmska << 24));

	maskState->uniformMask = colorMask;
	maskState->applyFramebufferRead = false;
	maskState->channelMask = 0;
	for (i = 0; i < 4; i++)
	{
		uint32_t channelMask = (colorMask >> (i * 8)) & 0xFF;

		switch (channelMask)
		{
		case 0x0:
			break;
		case 0xFF:
			maskState->channelMask |= 1 << i;
			break;
		default:
			if (useShader != FB_READ_DISALLOWED && psp_compat_flags()->ShaderColorBitmask)
			{
				/* Shaders can emulate masking accurately. Let's make use of that. */
				maskState->applyFramebufferRead = true;
				maskState->channelMask |= 1 << i;
			}
			else
			{
				/* Use the old inaccurate heuristic. */
				if (channelMask >= 128)
					maskState->channelMask |= 1 << i;
			}
		}
	}

	/* Let's not write to alpha if stencil isn't enabled.
	 * Also if the stencil type is set to KEEP, we shouldn't write to the stencil/alpha channel. */
	if (IsStencilTestOutputDisabled() || ReplaceAlphaWithStencilType() == STENCIL_VALUE_KEEP)
	{
		maskState->channelMask &= ~8;
		maskState->uniformMask &= ~0xFF000000;
	}

	/* For 5551, only the top alpha bit matters.  We might even want to swizzle 4444.
	 * Alpha should correctly read as 255 from a 5551 texture. */
	if (gstate_frame_buf_format() == GE_FORMAT_5551)
	{
		if ((maskState->uniformMask & 0x80000000) != 0)
			maskState->uniformMask |= 0xFF000000;
		else
			maskState->uniformMask &= ~0xFF000000;
	}
}

/* Called even if AlphaBlendEnable == false - it also deals with stencil-related blend state. */
static void ConvertBlendState(GenericBlendState *blendState, FBReadSetting useFBRead)
{
	ReplaceBlendType replaceBlend;
	ReplaceAlphaType replaceAlphaWithStencil;
	bool usePreSrc;
	bool blueToAlpha;
	GEBlendMode blendFuncEq;
	GEBlendSrcFactor blendFuncA;
	GEBlendDstFactor blendFuncB;
	u32 fixA;
	u32 fixB;
	int constantAlpha;
	GenericBlendFactor constantAlphaGL;
	bool approxFuncA;
	GenericBlendFactor glBlendFuncA;
	bool approxFuncB;
	GenericBlendFactor glBlendFuncB;
	GenericBlendEq colorEq;
	GenericBlendEq alphaEq;
	/* Blending is a bit complex to emulate.  This is due to several reasons:
	 *
	 *  * Doubled blend modes (src, dst, inversed) aren't supported in OpenGL.
	 *    If possible, we double the src color or src alpha in the shader to account for these.
	 *    These may clip incorrectly, so we avoid unfortunately.
	 *  * OpenGL only has one arbitrary fixed color.  We premultiply the other in the shader.
	 *  * The written output alpha should actually be the stencil value.  Alpha is not written.
	 *
	 * If we can't apply blending, we make a copy of the framebuffer and do it manually. */

	if (gstate_c.dstSquared && useFBRead != FB_READ_FORCED)
	{
		blendState->blendEnabled = true;
		blendState->applyFramebufferRead = false;
		blendState->dirtyShaderBlendFixValues = false;
		blendState->useBlendColor = false;
		blendState->replaceBlend = REPLACE_BLEND_NO;
		blendState->simulateLogicOpType = SimulateLogicOpShaderTypeIfNeeded();
		blendState->replaceAlphaWithStencil = REPLACE_ALPHA_NO;
		set_equation(blendState, BLENDEQ_ADD, BLENDEQ_ADD);
		set_factors(blendState, BLENDFACTOR_ZERO, BLENDFACTOR_DST_COLOR, BLENDFACTOR_ZERO, BLENDFACTOR_ONE);
		return;
	}

	blendState->applyFramebufferRead = false;
	blendState->dirtyShaderBlendFixValues = false;
	blendState->useBlendColor = false;

	replaceBlend = ReplaceBlendWithShader(gstate_c.framebufFormat);
	if (useFBRead == FB_READ_FORCED)
	{
		/* Enforce blend replacement if enabled. If not, shouldn't do anything of course. */
		replaceBlend = gstate_is_alpha_blend_enabled() ? REPLACE_BLEND_READ_FRAMEBUFFER : REPLACE_BLEND_NO;
	}

	blendState->replaceBlend = replaceBlend;

	blendState->simulateLogicOpType = SimulateLogicOpShaderTypeIfNeeded();

	replaceAlphaWithStencil = ReplaceAlphaWithStencil(replaceBlend);
	blendState->replaceAlphaWithStencil = replaceAlphaWithStencil;

	usePreSrc = false;

	blueToAlpha = false;

	switch (replaceBlend)
	{
	case REPLACE_BLEND_NO:
		/* We may still want to do something about stencil -> alpha. */
		ApplyStencilReplaceAndLogicOpIgnoreBlend(replaceAlphaWithStencil, blendState);

		if (useFBRead == FB_READ_FORCED)
		{
			/* If this is true, the logic and mask replacements will be applied, at least. In that case,
			 * we should not apply any logic op simulation. */
			blendState->simulateLogicOpType = LOGICOPTYPE_NORMAL;
		}
		return;

	case REPLACE_BLEND_BLUE_TO_ALPHA:
		blueToAlpha = true;
		blendState->blendEnabled = gstate_is_alpha_blend_enabled();
		/* We'll later convert the color blend to blend in the alpha channel. */
		break;

	case REPLACE_BLEND_READ_FRAMEBUFFER:
		blendState->blendEnabled = true;
		blendState->applyFramebufferRead = true;
		blendState->simulateLogicOpType = LOGICOPTYPE_NORMAL;
		break;

	case REPLACE_BLEND_PRE_SRC:
	case REPLACE_BLEND_PRE_SRC_2X_ALPHA:
		blendState->blendEnabled = true;
		usePreSrc = true;
		break;

	case REPLACE_BLEND_STANDARD:
	case REPLACE_BLEND_2X_ALPHA:
	case REPLACE_BLEND_2X_SRC:
		blendState->blendEnabled = true;
		break;
	}

	blendFuncEq = gstate_blend_eq();
	blendFuncA = gstate_blend_func_a();
	blendFuncB = gstate_blend_func_b();
	fixA = gstate_fix_a();
	fixB = gstate_fix_b();

	if (blendFuncA > GE_SRCBLEND_FIXA)
		blendFuncA = GE_SRCBLEND_FIXA;
	if (blendFuncB > GE_DSTBLEND_FIXB)
		blendFuncB = GE_DSTBLEND_FIXB;

	constantAlpha = 255;
	constantAlphaGL = BLENDFACTOR_ONE;
	if (!IsStencilTestOutputDisabled() && replaceAlphaWithStencil == REPLACE_ALPHA_NO)
	{
		switch (ReplaceAlphaWithStencilType())
		{
		case STENCIL_VALUE_UNIFORM:
			constantAlpha = gstate_stencil_test_ref();
			break;

		case STENCIL_VALUE_INCR_4BIT:
		case STENCIL_VALUE_DECR_4BIT:
			constantAlpha = 16;
			break;

		case STENCIL_VALUE_INCR_8BIT:
		case STENCIL_VALUE_DECR_8BIT:
			constantAlpha = 1;
			break;

		default:
			break;
		}

		/* Otherwise it will stay GL_ONE. */
		if (constantAlpha <= 0)
			constantAlphaGL = BLENDFACTOR_ZERO;
		else if (constantAlpha < 255)
			constantAlphaGL = BLENDFACTOR_CONSTANT_ALPHA;
	}

	/* Shortcut by using GL_ONE where possible, no need to set blendcolor */
	approxFuncA = false;
	glBlendFuncA = blendFuncA == GE_SRCBLEND_FIXA ? blendColor2Func(fixA, &approxFuncA) : genericALookup[blendFuncA];
	approxFuncB = false;
	glBlendFuncB = blendFuncB == GE_DSTBLEND_FIXB ? blendColor2Func(fixB, &approxFuncB) : genericBLookup[blendFuncB];

	if (gstate_c.framebufFormat == GE_FORMAT_565)
	{
		if (blendFuncA == GE_SRCBLEND_DSTALPHA || blendFuncA == GE_SRCBLEND_DOUBLEDSTALPHA)
			glBlendFuncA = BLENDFACTOR_ZERO;
		if (blendFuncA == GE_SRCBLEND_INVDSTALPHA || blendFuncA == GE_SRCBLEND_DOUBLEINVDSTALPHA)
			glBlendFuncA = BLENDFACTOR_ONE;
		if (blendFuncB == GE_DSTBLEND_DSTALPHA || blendFuncB == GE_DSTBLEND_DOUBLEDSTALPHA)
			glBlendFuncB = BLENDFACTOR_ZERO;
		if (blendFuncB == GE_DSTBLEND_INVDSTALPHA || blendFuncB == GE_DSTBLEND_DOUBLEINVDSTALPHA)
			glBlendFuncB = BLENDFACTOR_ONE;
	}

	if (usePreSrc)
	{
		glBlendFuncA = BLENDFACTOR_ONE;
		/* Need to pull in the fixed color. TODO: If it hasn't changed, no need to dirty. */
		if (blendFuncA == GE_SRCBLEND_FIXA)
			blendState->dirtyShaderBlendFixValues = true;
	}

	if (replaceAlphaWithStencil == REPLACE_ALPHA_DUALSOURCE)
	{
		glBlendFuncA = toDualSource(glBlendFuncA);
		glBlendFuncB = toDualSource(glBlendFuncB);
	}

	if (blendFuncA == GE_SRCBLEND_FIXA || blendFuncB == GE_DSTBLEND_FIXB)
	{
		if (glBlendFuncA == BLENDFACTOR_INVALID && glBlendFuncB != BLENDFACTOR_INVALID)
		{
			/* Can use blendcolor trivially. */
			set_blend_color(blendState, fixA, constantAlpha);
			glBlendFuncA = BLENDFACTOR_CONSTANT_COLOR;
		}
		else if (glBlendFuncA != BLENDFACTOR_INVALID && glBlendFuncB == BLENDFACTOR_INVALID)
		{
			/* Can use blendcolor trivially. */
			set_blend_color(blendState, fixB, constantAlpha);
			glBlendFuncB = BLENDFACTOR_CONSTANT_COLOR;
		}
		else if (glBlendFuncA == BLENDFACTOR_INVALID && glBlendFuncB == BLENDFACTOR_INVALID)
		{
			if (blendColorSimilar(fixA, 0xFFFFFF ^ fixB, 25))
			{
				glBlendFuncA = BLENDFACTOR_CONSTANT_COLOR;
				glBlendFuncB = BLENDFACTOR_ONE_MINUS_CONSTANT_COLOR;
				set_blend_color(blendState, fixA, constantAlpha);
			}
			else if (blendColorSimilar(fixA, fixB, 25))
			{
				glBlendFuncA = BLENDFACTOR_CONSTANT_COLOR;
				glBlendFuncB = BLENDFACTOR_CONSTANT_COLOR;
				set_blend_color(blendState, fixA, constantAlpha);
			}
			else
			{
				bool nearZeroA;
				bool nearZeroB;

				DEBUG_LOG(LOG_G3D, "ERROR INVALID blendcolorstate: FixA=%06x FixB=%06x FuncA=%i FuncB=%i", fixA, fixB, blendFuncA, blendFuncB);
				/* Let's approximate, at least.  Close is better than totally off. */
				nearZeroA = blendColorSimilar(fixA, 0, 64);
				nearZeroB = blendColorSimilar(fixB, 0, 64);
				if (nearZeroA || blendColorSimilar(fixA, 0xFFFFFF, 64))
				{
					glBlendFuncA = nearZeroA ? BLENDFACTOR_ZERO : BLENDFACTOR_ONE;
					glBlendFuncB = BLENDFACTOR_CONSTANT_COLOR;
					set_blend_color(blendState, fixB, constantAlpha);
				}
				else
				{
					/* We need to pick something.  Let's go with A as the fixed color. */
					glBlendFuncA = BLENDFACTOR_CONSTANT_COLOR;
					glBlendFuncB = nearZeroB ? BLENDFACTOR_ZERO : BLENDFACTOR_ONE;
					set_blend_color(blendState, fixA, constantAlpha);
				}
			}
		}
		else
		{
			/* We optimized both, but that's probably not necessary, so let's pick one to be constant. */
			if (blendFuncA == GE_SRCBLEND_FIXA && !usePreSrc && approxFuncA)
			{
				glBlendFuncA = BLENDFACTOR_CONSTANT_COLOR;
				set_blend_color(blendState, fixA, constantAlpha);
			}
			else if (approxFuncB)
			{
				glBlendFuncB = BLENDFACTOR_CONSTANT_COLOR;
				set_blend_color(blendState, fixB, constantAlpha);
			}
			else
			{
				if (constantAlphaGL == BLENDFACTOR_CONSTANT_ALPHA)
					set_blend_color(blendState, 0xFFFFFF, constantAlpha);
			}
		}
	}
	else
	{
		if (constantAlphaGL == BLENDFACTOR_CONSTANT_ALPHA)
			set_blend_color(blendState, 0xFFFFFF, constantAlpha);
	}

	/* Some Android devices (especially old Mali, it seems) composite badly if there's alpha in the backbuffer.
	 * So in non-buffered rendering, we will simply consider the dest alpha to be zero in blending equations. */
#if PPSSPP_PLATFORM(ANDROID)
	if (g_Config.bSkipBufferEffects)
	{
		if (glBlendFuncA == BLENDFACTOR_DST_ALPHA)
			glBlendFuncA = BLENDFACTOR_ZERO;
		if (glBlendFuncB == BLENDFACTOR_DST_ALPHA)
			glBlendFuncB = BLENDFACTOR_ZERO;
		if (glBlendFuncA == BLENDFACTOR_ONE_MINUS_DST_ALPHA)
			glBlendFuncA = BLENDFACTOR_ONE;
		if (glBlendFuncB == BLENDFACTOR_ONE_MINUS_DST_ALPHA)
			glBlendFuncB = BLENDFACTOR_ONE;
	}
#endif

	/* At this point, through all paths above, glBlendFuncA and glBlendFuncB will be set right somehow. */
	if (gstate_c_use(GPU_USE_BLEND_MINMAX))
		colorEq = eqLookup[blendFuncEq];
	else
		colorEq = eqLookupNoMinMax[blendFuncEq];

	/* The stencil-to-alpha in fragment shader doesn't apply here (blending is enabled), and we shouldn't
	 * do any blending in the alpha channel as that doesn't seem to happen on PSP.  So, we attempt to
	 * apply the stencil to the alpha, since that's what should be stored. */
	alphaEq = BLENDEQ_ADD;
	if (replaceAlphaWithStencil != REPLACE_ALPHA_NO)
	{
		/* Let the fragment shader take care of it. */
		switch (ReplaceAlphaWithStencilType())
		{
		case STENCIL_VALUE_INCR_4BIT:
		case STENCIL_VALUE_INCR_8BIT:
			/* We'll add the increment value. */
			set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ONE, BLENDFACTOR_ONE);
			break;

		case STENCIL_VALUE_DECR_4BIT:
		case STENCIL_VALUE_DECR_8BIT:
			/* Like add with a small value, but subtracting. */
			set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ONE, BLENDFACTOR_ONE);
			alphaEq = BLENDEQ_SUBTRACT;
			break;

		case STENCIL_VALUE_INVERT:
			/* This will subtract by one, effectively inverting the bits. */
			set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ONE, BLENDFACTOR_ONE);
			alphaEq = BLENDEQ_REVERSE_SUBTRACT;
			break;

		default:
			set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ONE, BLENDFACTOR_ZERO);
			break;
		}
	}
	else if (!IsStencilTestOutputDisabled())
	{
		StencilValueType stencilValue = ReplaceAlphaWithStencilType();

		if (stencilValue == STENCIL_VALUE_UNIFORM && constantAlpha == 0x00)
			stencilValue = STENCIL_VALUE_ZERO;
		else if (stencilValue == STENCIL_VALUE_UNIFORM && constantAlpha == 0xFF)
			stencilValue = STENCIL_VALUE_ONE;
		switch (stencilValue)
		{
		case STENCIL_VALUE_KEEP:
			set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ZERO, BLENDFACTOR_ONE);
			break;
		case STENCIL_VALUE_ONE:
			/* This won't give one but it's our best shot... */
			set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ONE, BLENDFACTOR_ONE);
			break;
		case STENCIL_VALUE_ZERO:
			set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ZERO, BLENDFACTOR_ZERO);
			break;
		case STENCIL_VALUE_UNIFORM:
			/* This won't give a correct value (it multiplies) but it may be better than random values. */
			set_factors(blendState, glBlendFuncA, glBlendFuncB, constantAlphaGL, BLENDFACTOR_ZERO);
			break;
		case STENCIL_VALUE_INCR_4BIT:
		case STENCIL_VALUE_INCR_8BIT:
			/* This won't give a correct value always, but it will try to increase at least. */
			set_factors(blendState, glBlendFuncA, glBlendFuncB, constantAlphaGL, BLENDFACTOR_ONE);
			break;
		case STENCIL_VALUE_DECR_4BIT:
		case STENCIL_VALUE_DECR_8BIT:
			/* This won't give a correct value always, but it will try to decrease at least. */
			set_factors(blendState, glBlendFuncA, glBlendFuncB, constantAlphaGL, BLENDFACTOR_ONE);
			alphaEq = BLENDEQ_SUBTRACT;
			break;
		case STENCIL_VALUE_INVERT:
			set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ONE, BLENDFACTOR_ONE);
			/* If the output alpha is near 1, this will basically invert.  It's our best shot. */
			alphaEq = BLENDEQ_REVERSE_SUBTRACT;
			break;
		}
	}
	else if (blueToAlpha)
	{
		set_factors(blendState, BLENDFACTOR_ZERO, BLENDFACTOR_ZERO, BLENDFACTOR_ONE, glBlendFuncB);
		set_equation(blendState, BLENDEQ_ADD, colorEq);
		return;
	}
	else
	{
		/* Retain the existing value when stencil testing is off. */
		set_factors(blendState, glBlendFuncA, glBlendFuncB, BLENDFACTOR_ZERO, BLENDFACTOR_ONE);
	}

	set_equation(blendState, colorEq, alphaEq);
}

static void ConvertLogicOpState(GenericLogicState *logicOpState, bool logicSupported, bool shaderBitOpsSupported, FBReadSetting useFBRead)
{
	/* TODO: We can get more detailed with checks here. Some logic ops don't involve the destination at all.
	 * Several can be trivially supported even without any bitwise logic. */
	if (!gstate_is_logic_op_enabled() || gstate_logic_op() == GE_LOGIC_COPY)
	{
		/* No matter what, don't need to do anything. */
		logicOpState->logicOpEnabled = false;
		logicOpState->logicOp = GE_LOGIC_COPY;
		logicOpState->applyFramebufferRead = useFBRead == FB_READ_FORCED;
		return;
	}

	/* TODO: Brave story uses GE_INVERTED, this is easy to convert to a blend function - unless blend is also enabled simultaneously. */

	if (useFBRead == FB_READ_FORCED && shaderBitOpsSupported)
	{
		/* We have to emulate logic ops in the shader. */
		logicOpState->logicOpEnabled = false; /* Don't use any hardware logic op, supported or not. */
		logicOpState->applyFramebufferRead = true;
		logicOpState->logicOp = gstate_logic_op();
	}
	else if (logicSupported)
	{
		/* We can use hardware logic ops directly, if needed. */
		logicOpState->applyFramebufferRead = false;
		if (gstate_is_logic_op_enabled())
		{
			logicOpState->logicOpEnabled = true;
			logicOpState->logicOp = gstate_logic_op();
		}
		else
		{
			logicOpState->logicOpEnabled = false;
			logicOpState->logicOp = GE_LOGIC_COPY;
		}
	}
	else if (shaderBitOpsSupported && useFBRead != FB_READ_DISALLOWED)
	{
		/* D3D11 and some OpenGL versions will end up here.
		 * Logic ops not support, bitops supported. Let's punt to the shader.
		 * We should possibly always do this and never use the hardware ops, since they'll mishandle the alpha channel.. */
		logicOpState->logicOpEnabled = false; /* Don't use any hardware logic op, supported or not. */
		logicOpState->applyFramebufferRead = true;
		logicOpState->logicOp = gstate_logic_op();
	}
	else
	{
		/* In this case, the SIMULATE fallback should kick in.
		 * Need to make sure this is checking for the same things though... */
		logicOpState->logicOpEnabled = false;
		logicOpState->logicOp = GE_LOGIC_COPY;
		logicOpState->applyFramebufferRead = false;
	}
}

static void rewrite_func(GenericStencilFuncState *state, bool usesRef, u8 usedRef, GEComparison func, u8 ref)
{
	/* We can only safely rewrite if it doesn't use the ref, or if the ref is the same. */
	if (!usesRef || usedRef == ref)
	{
		state->testFunc = func;
		state->testRef = ref;
		state->testMask = 0xFF;
	}
}

/* For a test that doesn't need the ref. What REPLACE writes becomes 0x00 or 0xFF (the "best" values),
 * and if nothing uses it, 0xFF, which is a useful value later. */
static void rewrite_ref(GenericStencilFuncState *state, bool usesRef, u8 usedRef, bool always)
{
	state->testFunc = always ? GE_COMP_ALWAYS : GE_COMP_NEVER;
	state->testRef = usesRef ? usedRef : 0xFF;
	state->testMask = 0xFF;
}

static void rewrite_ops(GenericStencilFuncState *state, GEStencilOp from, GEStencilOp to)
{
	if (state->sFail == from)
		state->sFail = to;
	if (state->zFail == from)
		state->zFail = to;
	if (state->zPass == from)
		state->zPass = to;
}

static void ConvertStencilFunc5551(GenericStencilFuncState *state)
{
	/* Flaws:
	 * - INVERT should convert 1, 5, 0xFF to 0.  Currently it won't always.
	 * - INCR twice shouldn't change the value.
	 * - REPLACE should write 0 for 0x00 - 0x7F, and non-zero for 0x80 - 0xFF.
	 * - Write mask may need double checking, but likely only the top bit matters. */

	const bool usesRef = state->sFail == GE_STENCILOP_REPLACE || state->zFail == GE_STENCILOP_REPLACE || state->zPass == GE_STENCILOP_REPLACE;
	const u8 maskedRef = state->testRef & state->testMask;
	const u8 usedRef = (state->testRef & 0x80) != 0 ? 0xFF : 0x00;

	/* For 5551, we treat any non-zero value in the buffer as 255.  Only zero is treated as zero.
	 * See: https://github.com/hrydgard/ppsspp/pull/4150#issuecomment-26211193 */
	switch (state->testFunc)
	{
	case GE_COMP_NEVER:
	case GE_COMP_ALWAYS:
		/* Fine as is. */
		rewrite_ref(state, usesRef, usedRef, state->testFunc == GE_COMP_ALWAYS);
		break;
	case GE_COMP_EQUAL: /* maskedRef == maskedBuffer */
		if (maskedRef == 0)
		{
			/* Remove any mask, we might have bits less than 255 but that should not match. */
			rewrite_func(state, usesRef, usedRef, GE_COMP_EQUAL, 0);
		}
		else if (maskedRef == (0xFF & state->testMask) && state->testMask != 0)
		{
			/* Equal to 255, for our buffer, means not equal to zero. */
			rewrite_func(state, usesRef, usedRef, GE_COMP_NOTEQUAL, 0);
		}
		else
		{
			/* This should never pass, regardless of buffer value.  Only 0 and 255 are directly equal. */
			rewrite_ref(state, usesRef, usedRef, false);
		}
		break;
	case GE_COMP_NOTEQUAL: /* maskedRef != maskedBuffer */
		if (maskedRef == 0)
		{
			/* Remove the mask, since our buffer might not be exactly 255. */
			rewrite_func(state, usesRef, usedRef, GE_COMP_NOTEQUAL, 0);
		}
		else if (maskedRef == (0xFF & state->testMask) && state->testMask != 0)
		{
			/* The only value != 255 is 0, in our buffer. */
			rewrite_func(state, usesRef, usedRef, GE_COMP_EQUAL, 0);
		}
		else
		{
			/* Every other value evaluates as not equal, always. */
			rewrite_ref(state, usesRef, usedRef, true);
		}
		break;
	case GE_COMP_LESS: /* maskedRef < maskedBuffer */
		if (maskedRef == (0xFF & state->testMask) && state->testMask != 0)
		{
			/* No possible value is less than 255. */
			rewrite_ref(state, usesRef, usedRef, false);
		}
		else
		{
			/* "0 < (0 or 255)" and "254 < (0 or 255)" can only work for non zero. */
			rewrite_func(state, usesRef, usedRef, GE_COMP_NOTEQUAL, 0);
		}
		break;
	case GE_COMP_LEQUAL: /* maskedRef <= maskedBuffer */
		if (maskedRef == 0)
		{
			/* 0 is <= every possible value. */
			rewrite_ref(state, usesRef, usedRef, true);
		}
		else
		{
			/* "1 <= (0 or 255)" and "255 <= (0 or 255)" simply mean, anything but zero. */
			rewrite_func(state, usesRef, usedRef, GE_COMP_NOTEQUAL, 0);
		}
		break;
	case GE_COMP_GREATER: /* maskedRef > maskedBuffer */
		if (maskedRef > 0)
		{
			/* "1 > (0 or 255)" and "255 > (0 or 255)" can only match 0. */
			rewrite_func(state, usesRef, usedRef, GE_COMP_EQUAL, 0);
		}
		else
		{
			/* 0 is never greater than any possible value. */
			rewrite_ref(state, usesRef, usedRef, false);
		}
		break;
	case GE_COMP_GEQUAL: /* maskedRef >= maskedBuffer */
		if (maskedRef == (0xFF & state->testMask) && state->testMask != 0)
		{
			/* 255 is >= every possible value. */
			rewrite_ref(state, usesRef, usedRef, true);
		}
		else
		{
			/* "0 >= (0 or 255)" and "254 >= "(0 or 255)" are the same, equal to zero. */
			rewrite_func(state, usesRef, usedRef, GE_COMP_EQUAL, 0);
		}
		break;
	}

	/* Decrement always zeros, so let's rewrite those to be safe (even if it's not 1.) */
	rewrite_ops(state, GE_STENCILOP_DECR, GE_STENCILOP_ZERO);

	if (state->testFunc == GE_COMP_NOTEQUAL && state->testRef == 0 && state->testMask != 0)
	{
		/* If it's != 0 (as optimized above), then we can rewrite INVERT to ZERO.
		 * With 1 bit of stencil, INVERT != 0 can only make it 0. */
		rewrite_ops(state, GE_STENCILOP_INVERT, GE_STENCILOP_ZERO);
	}
	if (state->testFunc == GE_COMP_EQUAL && state->testRef == 0 && state->testMask != 0)
	{
		/* If it's == 0 (as optimized above), then we can rewrite INCR to INVERT.
		 * Otherwise we get 1, which we mostly handle, but won't INVERT correctly. */
		rewrite_ops(state, GE_STENCILOP_INCR, GE_STENCILOP_INVERT);
	}
	if (!usesRef && state->testRef == 0xFF)
	{
		/* Safe to use REPLACE instead of INCR. */
		rewrite_ops(state, GE_STENCILOP_INCR, GE_STENCILOP_REPLACE);
	}
}

static void ConvertStencilMask5551(GenericStencilFuncState *state)
{
	state->writeMask = state->writeMask >= 0x80 ? 0xff : 0x00;
}

void ConvertStencilFuncState(GenericStencilFuncState *state)
{
	bool depthTest;
	/* The PSP's mask is reversed (bits not to write.)  Ignore enabled, used for clears too. */
	state->writeMask = (~gstate_stencil_write_mask()) & 0xFF;
	state->enabled = gstate_is_stencil_test_enabled();
	if (!state->enabled)
	{
		if (gstate_c.framebufFormat == GE_FORMAT_5551)
			ConvertStencilMask5551(state);
		return;
	}

	state->sFail = gstate_stencil_op_s_fail();
	state->zFail = gstate_stencil_op_z_fail();
	state->zPass = gstate_stencil_op_z_pass();

	state->testFunc = gstate_stencil_test_function();
	state->testRef = gstate_stencil_test_ref();
	state->testMask = gstate_stencil_test_mask();

	depthTest = gstate_is_depth_test_enabled();
	if ((state->sFail == state->zFail || !depthTest) && state->sFail == state->zPass)
	{
		/* Common case: we're writing only to stencil (usually REPLACE/REPLACE/REPLACE.)
		 * We want to write stencil to alpha in this case, so switch to ALWAYS if already masked. */
		bool depthWrite = gstate_is_depth_write_enabled();

		if ((gstate_color_mask() & 0x00FFFFFF) == 0x00FFFFFF && (!depthTest || !depthWrite))
			state->testFunc = GE_COMP_ALWAYS;
	}

	switch (gstate_c.framebufFormat)
	{
	case GE_FORMAT_565:
		state->writeMask = 0;
		break;

	case GE_FORMAT_5551:
		ConvertStencilMask5551(state);
		ConvertStencilFunc5551(state);
		break;

	default:
		/* Hard to do anything useful for 4444, and 8888 is fine. */
		break;
	}
}

static void convert_to_shader_blend(GenericMaskState *maskState, GenericLogicState *logicState)
{
	/* If we have to do it in the shader, we simply pass through all channels but mask only in the shader instead.
	 * Some GPUs have minor penalties for masks that are not all-channels-on or all-channels-off. */
	maskState->channelMask = 0xF;
	maskState->applyFramebufferRead = true;

	if (logicState->logicOp != GE_LOGIC_COPY)
	{
		logicState->logicOpEnabled = false;
		logicState->applyFramebufferRead = true;
	}
}

static void apply_logic_to_blend_state(GenericLogicState *logicState, GenericBlendState *blendState)
{
	if (SimulateLogicOpIfNeeded(blendState))
	{
		if (!blendState->blendEnabled)
		{
			/* If it wasn't turned on, make sure it is now. */
			blendState->blendEnabled = true;
			blendState->srcAlpha = BLENDFACTOR_ONE;
			blendState->dstAlpha = BLENDFACTOR_ZERO;
			blendState->eqAlpha = BLENDEQ_ADD;
		}
		logicState->logicOpEnabled = false;
		logicState->logicOp = GE_LOGIC_COPY;
	}
}

void ConvertPipelineState(ComputedPipelineState *state, bool shaderBitOpsSupported, bool fbReadAllowed)
{
	const FBReadSetting unforced = fbReadAllowed ? FB_READ_ALLOWED : FB_READ_DISALLOWED;

	/* Passing on the previous applyFramebufferRead as forceFrameBuffer read in the next one,
	 * thus propagating forward. */
	ConvertMaskState(&state->maskState, shaderBitOpsSupported ? unforced : FB_READ_DISALLOWED);
	ConvertLogicOpState(&state->logicState, gstate_c_use(GPU_USE_LOGIC_OP), shaderBitOpsSupported,
		state->maskState.applyFramebufferRead ? FB_READ_FORCED : unforced);
	ConvertBlendState(&state->blendState, state->logicState.applyFramebufferRead ? FB_READ_FORCED : unforced);

	/* Note: If the blend state decided it had to use framebuffer reads,
	 * we need to make sure that both mask and logic also use it, otherwise things will go wrong. */
	if (state->blendState.applyFramebufferRead || state->logicState.applyFramebufferRead)
		convert_to_shader_blend(&state->maskState, &state->logicState);
	/* If it isn't a read, we may need to change blending to apply the logic op. */
	else
		apply_logic_to_blend_state(&state->logicState, &state->blendState);
}

/* See issue #15898 */
bool SpongebobDepthInverseConditions(const GenericStencilFuncState *stencilState)
{
	/* Check that the depth/stencil state matches the conditions exactly.
	 * Always with a depth test that's not writing to the depth buffer (only stencil.) */
	if (!gstate_is_depth_test_enabled() || gstate_is_depth_write_enabled())
		return false;
	/* Always GREATER_EQUAL, which we flip to LESS. */
	if (gstate_depth_test_function() != GE_COMP_GEQUAL)
		return false;

	/* The whole purpose here is a depth fail that we need to write to alpha. */
	if (stencilState->zFail != GE_STENCILOP_ZERO || stencilState->sFail != GE_STENCILOP_KEEP || stencilState->zPass != GE_STENCILOP_KEEP)
		return false;
	if (stencilState->testFunc != GE_COMP_ALWAYS || stencilState->writeMask != 0xFF)
		return false;

	/* Lastly, verify no color is written.  Natural way is a mask, in case another game uses it.
	 * Note that the PSP masks are reversed compared to typical APIs. */
	if (gstate_color_mask() == 0xFFFFFF00)
		return true;

	/* These games specifically use simple alpha blending with a constant zero alpha. */
	if (!gstate_is_alpha_blend_enabled() || gstate_blend_func_a() != GE_SRCBLEND_SRCALPHA || gstate_blend_func_b() != GE_DSTBLEND_INVSRCALPHA)
		return false;

	/* Also make sure there's no texture, in case its alpha gets involved. */
	if (gstate_is_texture_map_enabled())
		return false;

	/* Spongebob uses material alpha. */
	if (gstate_material_ambient_a() == 0x00 && gstate_material_update() == 0)
		return true;
	/* MX vs ATV : Reflex uses vertex colors, should really check them... */
	if (gstate_material_update() == 1)
		return true;

	/* Okay, color is most likely being used if we didn't hit the above. */
	return false;
}
