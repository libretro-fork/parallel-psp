/* Copyright (c) 2012- PPSSPP Project.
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

/* Alpha/stencil is a convoluted mess. Some good comments are here:
 * https://github.com/hrydgard/ppsspp/issues/3768 */

#include <retro_posix_source.h>

#include <stddef.h>

#include "ppsspp_config.h"

#include "GPU/GLES/GPU_GLES.h"

#include "Common/Data/Convert/SmallDataConvert.h"
#include "GPU/GPUState.h"

static const u16 blend_factors[BLENDFACTOR_COUNT] = {
	GL_ZERO,
	GL_ONE,
	GL_SRC_COLOR,
	GL_ONE_MINUS_SRC_COLOR,
	GL_DST_COLOR,
	GL_ONE_MINUS_DST_COLOR,
	GL_SRC_ALPHA,
	GL_ONE_MINUS_SRC_ALPHA,
	GL_DST_ALPHA,
	GL_ONE_MINUS_DST_ALPHA,
	GL_CONSTANT_COLOR,
	GL_ONE_MINUS_CONSTANT_COLOR,
	GL_CONSTANT_ALPHA,
	GL_ONE_MINUS_CONSTANT_ALPHA,
#if !defined(USING_GLES2) /* TODO: Remove when we have better headers */
	GL_SRC1_COLOR,
	GL_ONE_MINUS_SRC1_COLOR,
	GL_SRC1_ALPHA,
	GL_ONE_MINUS_SRC1_ALPHA,
#elif !PPSSPP_PLATFORM(IOS)
	GL_SRC1_COLOR_EXT,
	GL_ONE_MINUS_SRC1_COLOR_EXT,
	GL_SRC1_ALPHA_EXT,
	GL_ONE_MINUS_SRC1_ALPHA_EXT,
#else
	GL_INVALID_ENUM,
	GL_INVALID_ENUM,
	GL_INVALID_ENUM,
	GL_INVALID_ENUM,
#endif
	GL_INVALID_ENUM
};

static const u16 blend_equations[BLENDEQ_COUNT] = {
	GL_FUNC_ADD,
	GL_FUNC_SUBTRACT,
	GL_FUNC_REVERSE_SUBTRACT,
	GL_MIN,
	GL_MAX
};

static const u16 cull_faces[] = {
	GL_FRONT,
	GL_BACK
};

static const u16 compare_ops[] = {
	GL_NEVER, GL_ALWAYS, GL_EQUAL, GL_NOTEQUAL,
	GL_LESS, GL_LEQUAL, GL_GREATER, GL_GEQUAL
};

static const u16 stencil_ops[] = {
	GL_KEEP,
	GL_ZERO,
	GL_REPLACE,
	GL_INVERT,
	GL_INCR,
	GL_DECR,
	GL_KEEP, /* reserved */
	GL_KEEP /* reserved */
};

#if !defined(USING_GLES2)
static const u16 logic_ops[] = {
	GL_CLEAR,
	GL_AND,
	GL_AND_REVERSE,
	GL_COPY,
	GL_AND_INVERTED,
	GL_NOOP,
	GL_XOR,
	GL_OR,
	GL_NOR,
	GL_EQUIV,
	GL_INVERT,
	GL_OR_REVERSE,
	GL_COPY_INVERTED,
	GL_OR_INVERTED,
	GL_NAND,
	GL_SET
};
#endif

/* Whether it has to be worked out again the next time */
static void again(u64 *recheck, u64 flags)
{
	*recheck |= flags;
	gstate_c_dirty(flags);
}

static void apply_blend(gl_draw_engine_t *e, u64 *recheck)
{
	draw_engine_t *de = &e->base;
	gl_render_manager_t *render = e->render;
	GenericBlendState *blend = &de->pipelineState.blendState;

	if (gstate_is_mode_clear())
	{
		glr_set_no_blend(render, (gstate_is_clear_mode_color_mask() ? 7 : 0) | (gstate_is_clear_mode_alpha_mask() ? 8 : 0));
		return;
	}
	ConvertPipelineState(&de->pipelineState, e->draw->shaderLanguageDesc.bitwiseOps, gstate_c_use(GPU_USE_SHADER_BLENDING));

	if (PipelineStateReadsFramebuffer(&de->pipelineState))
	{
		const FBOTexState how = draw_engine_read_framebuffer();

		/* The shader takes over the responsibility for blending, so recompute. */
		ApplyStencilReplaceAndLogicOpIgnoreBlend(blend->replaceAlphaWithStencil, blend);

		/* We copy the framebuffer here, as doing so will wipe any blend state if we do it later. */
		if (how == FBO_TEX_COPY_BIND_TEX)
		{
			/* Note that this is positions, not UVs, that we need the copy from. */
			fbm_bind_as_texture(e->framebuffers, TEX_SLOT_SHADERBLEND_SRC, e->framebuffers->currentRenderVfb, BINDFBCOLOR_MAY_COPY | BINDFBCOLOR_UNCACHED, 0);
			/* If we are rendering at a higher resolution, linear is probably best for the dest color. */
			glr_set_sampler(render, TEX_SLOT_SHADERBLEND_SRC, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_LINEAR, GL_LINEAR, 0.0f);
			de->fboTexBound = true;

			fbm_rebind(e->framebuffers, "RebindFramebuffer - ApplyDrawState");
			/* Must dirty blend state here so we re-copy next time.  Example: Lunar's spell effects. */
			again(recheck, DIRTY_BLEND_STATE);
		}
		again(recheck, DIRTY_FRAGMENTSHADER_STATE);
	}
	else if (de->fboTexBound)
	{
		glr_bind_texture(render, TEX_SLOT_SHADERBLEND_SRC, NULL);
		de->fboTexBound = false;
		again(recheck, DIRTY_FRAGMENTSHADER_STATE);
	}

	if (blend->blendEnabled)
	{
		/* Not quite sure how necessary this is. */
		if (blend->dirtyShaderBlendFixValues)
			again(recheck, DIRTY_SHADERBLEND);
		if (blend->useBlendColor)
		{
			float color[4];

			Uint8x4ToFloat4(color, blend->blendColor);
			glr_set_blend_color(render, color);
		}
		glr_set_blend(render, de->pipelineState.maskState.channelMask,
			blend_factors[blend->srcColor], blend_factors[blend->dstColor],
			blend_factors[blend->srcAlpha], blend_factors[blend->dstAlpha],
			blend_equations[blend->eqColor], blend_equations[blend->eqAlpha]);
	}
	else
		glr_set_no_blend(render, de->pipelineState.maskState.channelMask);

#ifndef USING_GLES2
	if (gstate_c_use(GPU_USE_LOGIC_OP))
		glr_set_logic_op(render, de->pipelineState.logicState.logicOpEnabled, logic_ops[de->pipelineState.logicState.logicOp]);
#endif
}

static void apply_raster(gl_draw_engine_t *e, int prim)
{
	const bool flipped = !e->framebuffers->useBufferedRendering;
	const bool cull = !gstate_is_mode_clear() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP && gstate_is_cull_enabled();
	bool depthClamp = false;

	/* TODO: Might happen in clear mode if not through...
	 * With another range we just want to clip, the clamp would be clipped anyway. */
	if (!gstate_is_mode_clear() && !gstate_is_mode_through() && (gstate_depth_range_min() == 0 || gstate_depth_range_max() == 65535))
	{
		/* We get some extra clamping behavior if clipping is enabled. */
		depthClamp = gstate_is_depth_clip_enabled() && gstate_c_use(GPU_USE_DEPTH_CLAMP);
	}
	glr_set_raster(e->render, cull, GL_CCW, cull_faces[(gstate_cull_mode() ? 1 : 0) ^ (flipped ? 1 : 0)], gstate_is_dither_enabled(), depthClamp);
}

static void apply_depth_stencil(gl_draw_engine_t *e, u64 *recheck)
{
	const GenericStencilFuncState *stencil = &e->stencil;
	gl_render_manager_t *render = e->render;
	bool depthTest;

	ConvertStencilFuncState(&e->stencil);
	if (gstate_is_mode_clear())
	{
		glr_set_stencil(render, gstate_is_clear_mode_alpha_mask(), GL_ALWAYS, 0xFF, 0xFF, stencil->writeMask, GL_REPLACE, GL_REPLACE, GL_REPLACE);
		glr_set_depth(render, true, gstate_is_clear_mode_depth_mask(), GL_ALWAYS);
		return;
	}

	depthTest = !IsDepthTestEffectivelyDisabled();
	glr_set_depth(render, depthTest, gstate_is_depth_write_enabled(), compare_ops[gstate_depth_test_function()]);
	if (depthTest)
		draw_engine_note_depth_test(&e->base, gstate_depth_test_function());

	if (!stencil->enabled)
	{
		glr_set_stencil_disabled(render);
		return;
	}
	/* Nasty special case for Spongebob and similar where it tries to write zeros to alpha/stencil during depth-fail. We
	 * can't write to alpha then because the pixel is killed. However, we can invert the depth test and modify the alpha
	 * function... */
	if (SpongebobDepthInverseConditions(stencil))
	{
		glr_set_blend(render, 0x8, GL_ZERO, GL_ZERO, GL_ZERO, GL_ZERO, GL_FUNC_ADD, GL_FUNC_ADD);
		glr_set_depth(render, true, false, GL_LESS);
		glr_set_stencil(render, true, GL_ALWAYS, 0xFF, 0xFF, 0xFF, GL_ZERO, GL_KEEP, GL_ZERO);
		again(recheck, DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE);
		return;
	}
	glr_set_stencil(render, true, compare_ops[stencil->testFunc], stencil->testRef, stencil->testMask, stencil->writeMask,
		stencil_ops[stencil->sFail], stencil_ops[stencil->zFail], stencil_ops[stencil->zPass]);
}

static void apply_viewport(gl_draw_engine_t *e)
{
	const framebuffer_manager_t *fbm = e->framebuffers;
	ViewportAndScissor *v = &e->viewport;

	ConvertViewportAndScissor(fbm->useBufferedRendering, fbm_render_width(fbm), fbm_render_height(fbm), fbm_buffer_width(fbm), fbm_buffer_height(fbm), v);
	glr_set_scissor(e->render, v->scissorX, v->scissorY, v->scissorW, v->scissorH);
	glr_set_viewport(e->render, v->viewportX, v->viewportY, v->viewportW, v->viewportH, 0.0f, 1.0f);
}

void gl_apply_state(gl_draw_engine_t *e, int prim)
{
	u64 recheck = 0;

	if (gstate_c_is_dirty(DIRTY_BLEND_STATE))
		apply_blend(e, &recheck);
	if (gstate_c_is_dirty(DIRTY_RASTER_STATE))
		apply_raster(e, prim);
	if (gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE))
		apply_depth_stencil(e, &recheck);
	if (gstate_c_is_dirty(DIRTY_VIEWPORTSCISSOR_STATE))
		apply_viewport(e);
	gstate_c_clean(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_BLEND_STATE);
	gstate_c_dirty(recheck);
}

/* At this point, we know if the vertices are full alpha or not. */
void gl_apply_state_late(gl_draw_engine_t *e, bool setStencil, u8 stencilValue)
{
	if (setStencil)
	{
		/* NOTE: The write mask goes in the writeMask slot, not the enabled slot - see the clear-mode call above. */
		glr_set_stencil(e->render, true, GL_ALWAYS, stencilValue, 255, e->stencil.writeMask, GL_REPLACE, GL_REPLACE, GL_REPLACE);
		gstate_c_dirty(DIRTY_DEPTHSTENCIL_STATE); /* For the next time. */
	}
	if (!gstate_is_mode_clear() && gstate_c_use(GPU_USE_FRAGMENT_TEST_CACHE) && (gstate_is_alpha_test_enabled() || gstate_is_color_test_enabled()))
		gl_tests_bind(e->tests, TEX_SLOT_ALPHATEST);
}
