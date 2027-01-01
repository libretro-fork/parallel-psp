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

#include <retro_posix_source.h>

#include <retro_miscellaneous.h>

#include "GPU/Vulkan/GPU_Vulkan.h"

#include "GPU/GPUState.h"

static const u8 blend_factors[BLENDFACTOR_COUNT] = {
	VK_BLEND_FACTOR_ZERO,
	VK_BLEND_FACTOR_ONE,
	VK_BLEND_FACTOR_SRC_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
	VK_BLEND_FACTOR_DST_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
	VK_BLEND_FACTOR_SRC_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
	VK_BLEND_FACTOR_DST_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
	VK_BLEND_FACTOR_CONSTANT_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
	VK_BLEND_FACTOR_CONSTANT_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
	VK_BLEND_FACTOR_SRC1_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
	VK_BLEND_FACTOR_SRC1_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA,
	VK_BLEND_FACTOR_ONE /* not one */
};

static const u8 blend_ops[BLENDEQ_COUNT] = {
	VK_BLEND_OP_ADD,
	VK_BLEND_OP_SUBTRACT,
	VK_BLEND_OP_REVERSE_SUBTRACT,
	VK_BLEND_OP_MIN,
	VK_BLEND_OP_MAX
};

/* The rest are in the order of the GE. */
static const u8 compare_ops[8] = {
	VK_COMPARE_OP_NEVER,
	VK_COMPARE_OP_ALWAYS,
	VK_COMPARE_OP_EQUAL,
	VK_COMPARE_OP_NOT_EQUAL,
	VK_COMPARE_OP_LESS,
	VK_COMPARE_OP_LESS_OR_EQUAL,
	VK_COMPARE_OP_GREATER,
	VK_COMPARE_OP_GREATER_OR_EQUAL
};

static const u8 stencil_ops[8] = {
	VK_STENCIL_OP_KEEP,
	VK_STENCIL_OP_ZERO,
	VK_STENCIL_OP_REPLACE,
	VK_STENCIL_OP_INVERT,
	VK_STENCIL_OP_INCREMENT_AND_CLAMP, /* TODO: Are we sure we shouldn't wrap? */
	VK_STENCIL_OP_DECREMENT_AND_CLAMP,
	VK_STENCIL_OP_KEEP, /* reserved, both */
	VK_STENCIL_OP_KEEP
};

static const u8 topologies[8] = {
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, /* Points, lines and line strips are turned into triangles. */
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST /* and so are rectangles. */
};

/* These are actually the same exact values/order/etc. as the GE ones, but for clarity... */
static const u8 logic_ops[16] = {
	VK_LOGIC_OP_CLEAR,
	VK_LOGIC_OP_AND,
	VK_LOGIC_OP_AND_REVERSE,
	VK_LOGIC_OP_COPY,
	VK_LOGIC_OP_AND_INVERTED,
	VK_LOGIC_OP_NO_OP,
	VK_LOGIC_OP_XOR,
	VK_LOGIC_OP_OR,
	VK_LOGIC_OP_NOR,
	VK_LOGIC_OP_EQUIVALENT,
	VK_LOGIC_OP_INVERT,
	VK_LOGIC_OP_OR_REVERSE,
	VK_LOGIC_OP_COPY_INVERTED,
	VK_LOGIC_OP_OR_INVERTED,
	VK_LOGIC_OP_NAND,
	VK_LOGIC_OP_SET
};

enum
{
	COLOR_MASK = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT,
	ALPHA_MASK = VK_COLOR_COMPONENT_A_BIT
};

static void no_blending(vk_raster_key_t *key)
{
	key->blendEnable = 0;
	key->blendOpColor = VK_BLEND_OP_ADD;
	key->blendOpAlpha = VK_BLEND_OP_ADD;
	key->srcColor = VK_BLEND_FACTOR_ONE;
	key->srcAlpha = VK_BLEND_FACTOR_ONE;
	key->destColor = VK_BLEND_FACTOR_ZERO;
	key->destAlpha = VK_BLEND_FACTOR_ZERO;
}

static void convert_blend(vk_draw_engine_t *e)
{
	draw_engine_t *de = &e->base;
	vk_raster_key_t *key = &e->key;
	GenericBlendState *blend = &de->pipelineState.blendState;
	const GenericLogicState *logic = &de->pipelineState.logicState;
	u32 mask;

	ConvertPipelineState(&de->pipelineState, e->draw->shaderLanguageDesc.bitwiseOps, gstate_c_use(GPU_USE_SHADER_BLENDING));
	if (PipelineStateReadsFramebuffer(&de->pipelineState) && e->framebuffers->useBufferedRendering)
	{
		e->fbo_tex = draw_engine_read_framebuffer();
		/* The shader takes over the responsibility for blending, so recompute. We might still end up using blend to write
		 * something to alpha. */
		ApplyStencilReplaceAndLogicOpIgnoreBlend(blend->replaceAlphaWithStencil, blend);
		de->dirtyRequiresRecheck |= DIRTY_FRAGMENTSHADER_STATE;
		gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
	}
	else if (de->fboTexBound)
	{
		e->secondary = VK_NULL_HANDLE;
		de->fboTexBound = false;
		de->dirtyRequiresRecheck |= DIRTY_FRAGMENTSHADER_STATE;
		gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
	}

	if (blend->blendEnabled)
	{
		key->blendEnable = 1;
		key->blendOpColor = blend_ops[blend->eqColor];
		key->blendOpAlpha = blend_ops[blend->eqAlpha];
		key->srcColor = blend_factors[blend->srcColor];
		key->srcAlpha = blend_factors[blend->srcAlpha];
		key->destColor = blend_factors[blend->dstColor];
		key->destAlpha = blend_factors[blend->dstAlpha];
		if (blend->dirtyShaderBlendFixValues)
		{
			de->dirtyRequiresRecheck |= DIRTY_SHADERBLEND;
			gstate_c_dirty(DIRTY_SHADERBLEND);
		}
		if (blend->useBlendColor)
			e->blend_color = blend->blendColor;
	}
	else
		no_blending(key);

	key->logicOpEnable = logic->logicOpEnabled;
	key->logicOp = logic->logicOpEnabled ? logic_ops[logic->logicOp] : VK_LOGIC_OP_COPY;

	mask = de->pipelineState.maskState.channelMask; /* The bits are the same. */
	key->colorWriteMask = mask;
	/* Workaround proposed in #10421, for bug where the color write mask is not applied correctly on Adreno. */
	if ((gstate.pmskc & 0x00FFFFFF) == 0x00FFFFFF && (e->draw->bugs & GPU_BUG_COLORWRITEMASK_BROKEN_WITH_DEPTHTEST))
	{
		key->colorWriteMask = COLOR_MASK | ALPHA_MASK;
		if (!key->blendEnable)
		{
			key->blendEnable = 1;
			key->blendOpAlpha = VK_BLEND_OP_ADD;
			key->srcAlpha = (mask & ALPHA_MASK) ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_ZERO;
			key->destAlpha = (mask & ALPHA_MASK) ? VK_BLEND_FACTOR_ZERO : VK_BLEND_FACTOR_ONE;
		}
		key->blendOpColor = VK_BLEND_OP_ADD;
		key->srcColor = VK_BLEND_FACTOR_ZERO;
		key->destColor = VK_BLEND_FACTOR_ONE;
	}
}

static void convert_blend_clear(vk_raster_key_t *key)
{
	no_blending(key);
	key->logicOpEnable = 0;
	key->logicOp = VK_LOGIC_OP_CLEAR;
	key->colorWriteMask = (gstate_is_clear_mode_color_mask() ? COLOR_MASK : 0) | (gstate_is_clear_mode_alpha_mask() ? ALPHA_MASK : 0);
}

static void convert_raster(vk_raster_key_t *key, int prim)
{
	const bool cull = !gstate_is_mode_clear() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP && gstate_is_cull_enabled();

	key->cullMode = cull ? (gstate_cull_mode() ? VK_CULL_MODE_FRONT_BIT : VK_CULL_MODE_BACK_BIT) : VK_CULL_MODE_NONE;
	/* We get some extra clamping behavior if clipping is enabled, for a depth range that reaches either end. Else we just
	 * want to clip, as the clamp would be clipped anyway.
	 * TODO: Might happen in clear mode if not through... */
	key->depthClampEnable = !gstate_is_mode_clear() && !gstate_is_mode_through() && (gstate_depth_range_min() == 0 || gstate_depth_range_max() == 65535) && gstate_is_depth_clip_enabled() && gstate_c_use(GPU_USE_DEPTH_CLAMP);
}

static void no_stencil(vk_draw_engine_t *e)
{
	e->key.stencilTestEnable = 0;
	e->key.stencilCompareOp = VK_COMPARE_OP_ALWAYS;
	e->key.stencilPassOp = VK_STENCIL_OP_REPLACE;
	e->key.stencilFailOp = VK_STENCIL_OP_REPLACE;
	e->key.stencilDepthFailOp = VK_STENCIL_OP_REPLACE;
	e->use_stencil = false;
}

static void convert_depth_stencil(vk_draw_engine_t *e)
{
	draw_engine_t *de = &e->base;
	vk_raster_key_t *key = &e->key;
	GenericStencilFuncState stencil;

	ConvertStencilFuncState(&stencil);
	no_stencil(e);
	if (gstate_is_mode_clear())
	{
		key->depthTestEnable = 1;
		key->depthCompareOp = VK_COMPARE_OP_ALWAYS;
		key->depthWriteEnable = gstate_is_clear_mode_depth_mask();
		if (gstate_is_clear_mode_alpha_mask())
		{
			key->stencilTestEnable = 1;
			e->use_stencil = true;
			/* In clear mode, the stencil value is set to the alpha value of the vertex. A normal clear will be 2 points, the
			 * second point has the color. Software transform gives another one for clear rectangles. */
			e->stencil_ref = 0xFF;
			/* But we still apply the stencil write mask. */
			e->stencil_write = stencil.writeMask;
		}
		return;
	}

	if (!IsDepthTestEffectivelyDisabled())
	{
		key->depthTestEnable = 1;
		key->depthCompareOp = compare_ops[gstate_depth_test_function()];
		key->depthWriteEnable = gstate_is_depth_write_enabled();
		draw_engine_note_depth_test(de, gstate_depth_test_function());
	}
	else
	{
		key->depthTestEnable = 0;
		key->depthWriteEnable = 0;
		key->depthCompareOp = VK_COMPARE_OP_ALWAYS;
	}

	if (!stencil.enabled)
		return;
	key->stencilTestEnable = 1;
	key->stencilCompareOp = compare_ops[stencil.testFunc];
	key->stencilPassOp = stencil_ops[stencil.zPass];
	key->stencilFailOp = stencil_ops[stencil.sFail];
	key->stencilDepthFailOp = stencil_ops[stencil.zFail];
	e->use_stencil = true;
	e->stencil_ref = stencil.testRef;
	e->stencil_compare = stencil.testMask;
	e->stencil_write = stencil.writeMask;

	/* Nasty special case for Spongebob and similar where it tries to write zeros to alpha/stencil during depth-fail. We
	 * can't write to alpha then because the pixel is killed. However, we can invert the depth test and modify the alpha
	 * function... */
	if (SpongebobDepthInverseConditions(&stencil))
	{
		key->blendEnable = 1;
		key->blendOpAlpha = VK_BLEND_OP_ADD;
		key->blendOpColor = VK_BLEND_OP_ADD;
		key->srcColor = VK_BLEND_FACTOR_ZERO;
		key->destColor = VK_BLEND_FACTOR_ZERO;
		key->logicOpEnable = 0;
		key->srcAlpha = VK_BLEND_FACTOR_ZERO;
		key->destAlpha = VK_BLEND_FACTOR_ZERO;
		key->colorWriteMask = ALPHA_MASK;
		key->depthCompareOp = VK_COMPARE_OP_LESS; /* Inverse of GREATER_EQUAL */
		key->stencilCompareOp = VK_COMPARE_OP_ALWAYS;
		/* Invert */
		key->stencilPassOp = VK_STENCIL_OP_ZERO;
		key->stencilFailOp = VK_STENCIL_OP_ZERO;
		key->stencilDepthFailOp = VK_STENCIL_OP_KEEP;
		de->dirtyRequiresRecheck |= DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE;
		gstate_c_dirty(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE);
	}
}

static void convert_viewport(vk_draw_engine_t *e)
{
	framebuffer_manager_t *framebuffers = e->framebuffers;
	ViewportAndScissor v;

	ConvertViewportAndScissor(framebuffers->useBufferedRendering, fbm_render_width(framebuffers), fbm_render_height(framebuffers),
		fbm_buffer_width(framebuffers), fbm_buffer_height(framebuffers), &v);
	e->viewport.x = v.viewportX;
	e->viewport.y = v.viewportY;
	e->viewport.width = v.viewportW;
	e->viewport.height = v.viewportH;
	e->viewport.minDepth = 0.0f;
	e->viewport.maxDepth = 1.0f;
	e->scissor[0] = v.scissorX;
	e->scissor[1] = v.scissorY;
	e->scissor[2] = MAX(0, v.scissorW);
	e->scissor[3] = MAX(0, v.scissorH);
}

void vk_convert_state(vk_draw_engine_t *e, int prim)
{
	e->key.topology = topologies[prim];
	if (gstate_c_is_dirty(DIRTY_BLEND_STATE))
	{
		if (gstate_is_mode_clear())
			convert_blend_clear(&e->key);
		else
			convert_blend(e);
	}
	if (gstate_c_is_dirty(DIRTY_RASTER_STATE))
		convert_raster(&e->key, prim);
	if (gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE))
		convert_depth_stencil(e);
	if (gstate_c_is_dirty(DIRTY_VIEWPORTSCISSOR_STATE))
		convert_viewport(e);
}

void vk_bind_blend_texture(vk_draw_engine_t *e)
{
	/* TODO: At this point, we know if the vertices are full alpha or not. Set the nearest/linear here (since we correctly
	 * know if alpha/color tests are needed)? */
	if (gstate_is_mode_clear() || e->fbo_tex != FBO_TEX_COPY_BIND_TEX)
	{
		/* Without buffer effects there is nothing to copy, but the shader reads something. */
		if (!e->framebuffers->useBufferedRendering && PipelineStateReadsFramebuffer(&e->base.pipelineState))
			e->secondary = (VkImageView)draw_native(e->draw, DRAW_NATIVE_NULL_IMAGEVIEW_ARRAY);
		else
			e->secondary = VK_NULL_HANDLE;
		return;
	}
	fbm_bind_as_texture(e->framebuffers, 1, e->framebuffers->currentRenderVfb, BINDFBCOLOR_MAY_COPY | BINDFBCOLOR_UNCACHED, DRAW_ALL_LAYERS);
	e->secondary = (VkImageView)draw_native(e->draw, DRAW_NATIVE_BOUND_TEXTURE1_IMAGEVIEW);
	e->base.fboTexBound = true;
	e->fbo_tex = FBO_TEX_NONE;
	/* Must dirty blend state here so we re-copy next time. Example: Lunar's spell effects. */
	e->base.dirtyRequiresRecheck |= DIRTY_BLEND_STATE;
}

void vk_apply_state_late(vk_draw_engine_t *e, bool setStencil, u8 stencilValue)
{
	if (gstate_c_is_dirty(DIRTY_VIEWPORTSCISSOR_STATE))
	{
		vkr_set_scissor(e->render, e->scissor[0], e->scissor[1], e->scissor[2], e->scissor[3]);
		vkr_set_viewport(e->render, &e->viewport);
	}
	if ((gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE) && e->use_stencil) || setStencil)
		vkr_set_stencil(e->render, e->stencil_write, e->stencil_compare, setStencil ? stencilValue : e->stencil_ref);
	if (gstate_c_is_dirty(DIRTY_BLEND_STATE) && (e->pipeline->desc.uses & VKR_USES_BLEND_COLOR))
		vkr_set_blend_color(e->render, e->blend_color);
}
