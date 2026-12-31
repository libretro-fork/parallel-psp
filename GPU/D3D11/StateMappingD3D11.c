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

#include <string.h>

#include <retro_miscellaneous.h>

#include "GPU/D3D11/GPU_D3D11.h"

#include "Common/Data/Convert/SmallDataConvert.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/GPUState.h"

/* These tables all fit into u8s. */
static const D3D11_BLEND blend_factors[BLENDFACTOR_COUNT] = {
	D3D11_BLEND_ZERO,
	D3D11_BLEND_ONE,
	D3D11_BLEND_SRC_COLOR,
	D3D11_BLEND_INV_SRC_COLOR,
	D3D11_BLEND_DEST_COLOR,
	D3D11_BLEND_INV_DEST_COLOR,
	D3D11_BLEND_SRC_ALPHA,
	D3D11_BLEND_INV_SRC_ALPHA,
	D3D11_BLEND_DEST_ALPHA,
	D3D11_BLEND_INV_DEST_ALPHA,
	D3D11_BLEND_BLEND_FACTOR,
	D3D11_BLEND_INV_BLEND_FACTOR,
	D3D11_BLEND_BLEND_FACTOR,
	D3D11_BLEND_INV_BLEND_FACTOR,
	D3D11_BLEND_SRC1_COLOR,
	D3D11_BLEND_INV_SRC1_COLOR,
	D3D11_BLEND_SRC1_ALPHA,
	D3D11_BLEND_INV_SRC1_ALPHA
};

static const D3D11_BLEND_OP blend_ops[BLENDEQ_COUNT] = {
	D3D11_BLEND_OP_ADD,
	D3D11_BLEND_OP_SUBTRACT,
	D3D11_BLEND_OP_REV_SUBTRACT,
	D3D11_BLEND_OP_MIN,
	D3D11_BLEND_OP_MAX
};

static const D3D11_COMPARISON_FUNC compare_ops[] = {
	D3D11_COMPARISON_NEVER,
	D3D11_COMPARISON_ALWAYS,
	D3D11_COMPARISON_EQUAL,
	D3D11_COMPARISON_NOT_EQUAL,
	D3D11_COMPARISON_LESS,
	D3D11_COMPARISON_LESS_EQUAL,
	D3D11_COMPARISON_GREATER,
	D3D11_COMPARISON_GREATER_EQUAL
};

static const D3D11_STENCIL_OP stencil_ops[] = {
	D3D11_STENCIL_OP_KEEP,
	D3D11_STENCIL_OP_ZERO,
	D3D11_STENCIL_OP_REPLACE,
	D3D11_STENCIL_OP_INVERT,
	D3D11_STENCIL_OP_INCR_SAT,
	D3D11_STENCIL_OP_DECR_SAT,
	D3D11_STENCIL_OP_KEEP, /* reserved */
	D3D11_STENCIL_OP_KEEP /* reserved */
};

static const D3D11_LOGIC_OP logic_ops[] = {
	D3D11_LOGIC_OP_CLEAR,
	D3D11_LOGIC_OP_AND,
	D3D11_LOGIC_OP_AND_REVERSE,
	D3D11_LOGIC_OP_COPY,
	D3D11_LOGIC_OP_AND_INVERTED,
	D3D11_LOGIC_OP_NOOP,
	D3D11_LOGIC_OP_XOR,
	D3D11_LOGIC_OP_OR,
	D3D11_LOGIC_OP_NOR,
	D3D11_LOGIC_OP_EQUIV,
	D3D11_LOGIC_OP_INVERT,
	D3D11_LOGIC_OP_OR_REVERSE,
	D3D11_LOGIC_OP_COPY_INVERTED,
	D3D11_LOGIC_OP_OR_INVERTED,
	D3D11_LOGIC_OP_NAND,
	D3D11_LOGIC_OP_SET
};

/* The state objects are tried again if they fail, like all that isn't in a map. */
static ID3D11BlendState *blend_state(d3d11_draw_engine_t *e)
{
	ID3D11BlendState *state;

	void **found = key_map_find(&e->blends, &e->blendKey.value);
	state = NULL;
	if (found)
		return (ID3D11BlendState *)*found;
	if (!e->device1)
	{
		D3D11_BLEND_DESC desc;
		D3D11_RENDER_TARGET_BLEND_DESC *rt = &desc.RenderTarget[0];

		memset(&desc, 0, sizeof(desc));
		rt->BlendEnable = e->blendKey.b.blendEnable;
		rt->BlendOp = (D3D11_BLEND_OP)e->blendKey.b.blendOpColor;
		rt->BlendOpAlpha = (D3D11_BLEND_OP)e->blendKey.b.blendOpAlpha;
		rt->SrcBlend = (D3D11_BLEND)e->blendKey.b.srcColor;
		rt->DestBlend = (D3D11_BLEND)e->blendKey.b.destColor;
		rt->SrcBlendAlpha = (D3D11_BLEND)e->blendKey.b.srcAlpha;
		rt->DestBlendAlpha = (D3D11_BLEND)e->blendKey.b.destAlpha;
		rt->RenderTargetWriteMask = e->blendKey.b.colorWriteMask;
		D3D11_CHECK(ID3D11Device_CreateBlendState(e->device, &desc, &state));
	}
	else
	{
		/* This can be bound by the base context too. */
		ID3D11BlendState1 *state1 = NULL;
		D3D11_BLEND_DESC1 desc;
		D3D11_RENDER_TARGET_BLEND_DESC1 *rt = &desc.RenderTarget[0];

		memset(&desc, 0, sizeof(desc));
		rt->BlendEnable = e->blendKey.b.blendEnable;
		rt->BlendOp = (D3D11_BLEND_OP)e->blendKey.b.blendOpColor;
		rt->BlendOpAlpha = (D3D11_BLEND_OP)e->blendKey.b.blendOpAlpha;
		rt->SrcBlend = (D3D11_BLEND)e->blendKey.b.srcColor;
		rt->DestBlend = (D3D11_BLEND)e->blendKey.b.destColor;
		rt->SrcBlendAlpha = (D3D11_BLEND)e->blendKey.b.srcAlpha;
		rt->DestBlendAlpha = (D3D11_BLEND)e->blendKey.b.destAlpha;
		rt->RenderTargetWriteMask = e->blendKey.b.colorWriteMask;
		rt->LogicOpEnable = e->blendKey.b.logicOpEnable;
		rt->LogicOp = (D3D11_LOGIC_OP)e->blendKey.b.logicOp;
		D3D11_CHECK(ID3D11Device1_CreateBlendState1(e->device1, &desc, &state1));
		state = (ID3D11BlendState *)state1;
	}
	if (state)
		key_map_add(&e->blends, &e->blendKey.value, state);
	return state;
}

static ID3D11RasterizerState *raster_state(d3d11_draw_engine_t *e)
{
	ID3D11RasterizerState *state;
	D3D11_RASTERIZER_DESC desc;

	void **found = key_map_find(&e->rasters, &e->rasterKey.value);
	state = NULL;
	if (found)
		return (ID3D11RasterizerState *)*found;
	memset(&desc, 0, sizeof(desc));
	desc.CullMode = (D3D11_CULL_MODE)e->rasterKey.b.cullMode;
	desc.FillMode = D3D11_FILL_SOLID;
	desc.ScissorEnable = TRUE;
	desc.FrontCounterClockwise = TRUE;
	desc.DepthClipEnable = e->rasterKey.b.depthClipEnable;
	D3D11_CHECK(ID3D11Device_CreateRasterizerState(e->device, &desc, &state));
	if (state)
		key_map_add(&e->rasters, &e->rasterKey.value, state);
	return state;
}

static ID3D11DepthStencilState *depth_state(d3d11_draw_engine_t *e)
{
	d3d11_depth_key_t key;
	ID3D11DepthStencilState *state;
	D3D11_DEPTH_STENCIL_DESC desc;

	void **found = key_map_find(&e->depths, &e->depthKey.value);
	key = e->depthKey;
	state = NULL;
	if (found)
		return (ID3D11DepthStencilState *)*found;
	memset(&desc, 0, sizeof(desc));
	desc.DepthEnable = key.b.depthTestEnable;
	desc.DepthWriteMask = key.b.depthWriteEnable ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
	desc.DepthFunc = (D3D11_COMPARISON_FUNC)key.b.depthCompareOp;
	desc.StencilEnable = key.b.stencilTestEnable;
	desc.StencilReadMask = key.b.stencilCompareMask;
	desc.StencilWriteMask = key.b.stencilWriteMask;
	desc.FrontFace.StencilFailOp = (D3D11_STENCIL_OP)key.b.stencilFailOp;
	desc.FrontFace.StencilPassOp = (D3D11_STENCIL_OP)key.b.stencilPassOp;
	desc.FrontFace.StencilDepthFailOp = (D3D11_STENCIL_OP)key.b.stencilDepthFailOp;
	desc.FrontFace.StencilFunc = (D3D11_COMPARISON_FUNC)key.b.stencilCompareFunc;
	desc.BackFace = desc.FrontFace;
	D3D11_CHECK(ID3D11Device_CreateDepthStencilState(e->device, &desc, &state));
	if (state)
		key_map_add(&e->depths, &e->depthKey.value, state);
	return state;
}

void d3d11_convert_state(d3d11_draw_engine_t *e, int prim)
{
	draw_engine_t *de = &e->base;
	d3d11_blend_key_t *blend = &e->blendKey;
	d3d11_depth_key_t *depth = &e->depthKey;
	d3d11_raster_key_t *raster = &e->rasterKey;
	const bool useBufferedRendering = e->framebuffers->useBufferedRendering;

	if (!gstate_c_is_dirty(DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE))
	{
		/* nothing to do */
		return;
	}

	/* Blend */
	if (gstate_c_is_dirty(DIRTY_BLEND_STATE))
	{
		if (gstate_is_mode_clear())
		{
			bool alphaMask;
			bool colorMask;

			blend->value = 0; /* full wipe */
			blend->b.blendEnable = false;
			/* Color Test */
			alphaMask = gstate_is_clear_mode_alpha_mask();
			colorMask = gstate_is_clear_mode_color_mask();
			blend->b.colorWriteMask = (colorMask ? (1 | 2 | 4) : 0) | (alphaMask ? 8 : 0);
		}
		else
		{
			const GenericMaskState *maskState;
			GenericBlendState *blendState;

			blend->value = 0;

			ConvertPipelineState(&de->pipelineState, e->draw->shaderLanguageDesc.bitwiseOps, gstate_c_use(GPU_USE_SHADER_BLENDING));
			maskState = &de->pipelineState.maskState;
			blendState = &de->pipelineState.blendState;
			/* We ignore the logicState on D3D since there's no support, the emulation of it is blend-and-shader only. */

			if (PipelineStateReadsFramebuffer(&de->pipelineState))
			{
				const FBOTexState fboTexBindState = draw_engine_read_framebuffer();
				/* The shader takes over the responsibility for blending, so recompute. */
				ApplyStencilReplaceAndLogicOpIgnoreBlend(blendState->replaceAlphaWithStencil, blendState);

				if (fboTexBindState == FBO_TEX_COPY_BIND_TEX)
				{
					fbm_bind_as_texture(e->framebuffers, 1, e->framebuffers->currentRenderVfb, BINDFBCOLOR_MAY_COPY | BINDFBCOLOR_UNCACHED, 0);
					/* No sampler required, we do a plain Load in the pixel shader. */
					de->fboTexBound = true;

					fbm_rebind(e->framebuffers, "RebindFramebuffer - ApplyDrawState");
					/* Must dirty blend state here so we re-copy next time.  Example: Lunar's spell effects. */
					de->dirtyRequiresRecheck |= DIRTY_BLEND_STATE;
					gstate_c_dirty(DIRTY_BLEND_STATE);
				}

				de->dirtyRequiresRecheck |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
			}
			else if (de->fboTexBound)
			{
				de->fboTexBound = false;
				de->dirtyRequiresRecheck |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
			}

			if (blendState->blendEnabled)
			{
				blend->b.blendEnable = true;
				blend->b.logicOpEnable = false;
				blend->b.blendOpColor = blend_ops[(size_t)blendState->eqColor];
				blend->b.blendOpAlpha = blend_ops[(size_t)blendState->eqAlpha];
				blend->b.srcColor = blend_factors[(size_t)blendState->srcColor];
				blend->b.srcAlpha = blend_factors[(size_t)blendState->srcAlpha];
				blend->b.destColor = blend_factors[(size_t)blendState->dstColor];
				blend->b.destAlpha = blend_factors[(size_t)blendState->dstAlpha];
				if (blendState->dirtyShaderBlendFixValues)
				{
					de->dirtyRequiresRecheck |= DIRTY_SHADERBLEND;
					gstate_c_dirty(DIRTY_SHADERBLEND);
				}
				if (blendState->useBlendColor)
					e->blendColor = blendState->blendColor;
			}
			else
			{
				blend->b.blendEnable = false;
			}

			if (gstate_c_use(GPU_USE_LOGIC_OP))
			{
				/* Logic Ops */
				if (gstate_is_logic_op_enabled() && gstate_logic_op() != GE_LOGIC_COPY)
				{
					blend->b.blendEnable = false; /* Can't have both blend & logic op - although I think the PSP can! */
					blend->b.logicOpEnable = true;
					blend->b.logicOp = logic_ops[gstate_logic_op()];
				}
				else
				{
					blend->b.logicOpEnable = false;
				}
			}

			blend->b.colorWriteMask = maskState->channelMask;
		}
	}

	if (gstate_c_is_dirty(DIRTY_RASTER_STATE))
	{
		bool wantCull;

		raster->value = 0;
		wantCull = !gstate_is_mode_clear() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP && gstate_is_cull_enabled();
		raster->b.cullMode = wantCull ? (gstate_cull_mode() ? D3D11_CULL_FRONT : D3D11_CULL_BACK) : D3D11_CULL_NONE;

		/* In D3D11, depth clamping is on by default, we have to enable clipping. This is the opposite from the
		 * other APIs. */
		if (gstate_is_mode_clear() || gstate_is_mode_through())
		{
			/* TODO: Might happen in clear mode if not through... */
			raster->b.depthClipEnable = 1;
		}
		else if (gstate_depth_range_min() == 0 || gstate_depth_range_max() == 65535)
		{
			/* We get some extra clamping behavior if clipping is enabled. */
			const bool clamp = gstate_is_depth_clip_enabled() && gstate_c_use(GPU_USE_DEPTH_CLAMP);

			raster->b.depthClipEnable = !clamp;
		}
		else
		{
			/* We just want to clip in this case, the clamp would be clipped anyway. */
			raster->b.depthClipEnable = 1;
		}
	}

	if (gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE))
	{
		GenericStencilFuncState stencilState;

		ConvertStencilFuncState(&stencilState);

		if (gstate_is_mode_clear())
		{
			bool alphaMask;

			depth->value = 0;
			depth->b.depthTestEnable = true;
			depth->b.depthCompareOp = D3D11_COMPARISON_ALWAYS;
			depth->b.depthWriteEnable = gstate_is_clear_mode_depth_mask();

			/* Stencil Test */
			alphaMask = gstate_is_clear_mode_alpha_mask();
			if (alphaMask)
			{
				depth->b.stencilTestEnable = true;
				depth->b.stencilCompareFunc = D3D11_COMPARISON_ALWAYS;
				depth->b.stencilPassOp = D3D11_STENCIL_OP_REPLACE;
				depth->b.stencilFailOp = D3D11_STENCIL_OP_REPLACE;
				depth->b.stencilDepthFailOp = D3D11_STENCIL_OP_REPLACE;
				/* In clear mode, the stencil value is set to the alpha value of the vertex.
				 * A normal clear will be 2 points, the second point has the color.
				 * We override this value in the pipeline from software transform for clear rectangles. */
				e->stencilRef = 0xFF;
				/* But we still apply the stencil write mask. */
				depth->b.stencilWriteMask = stencilState.writeMask;
			}
			else
			{
				depth->b.stencilTestEnable = false;
			}
		}
		else
		{
			depth->value = 0;
			/* Depth Test */
			if (!IsDepthTestEffectivelyDisabled())
			{
				depth->b.depthTestEnable = true;
				depth->b.depthCompareOp = compare_ops[gstate_depth_test_function()];
				depth->b.depthWriteEnable = gstate_is_depth_write_enabled();
				draw_engine_note_depth_test(de, gstate_depth_test_function());
			}
			else
			{
				depth->b.depthTestEnable = false;
				depth->b.depthWriteEnable = false;
				depth->b.depthCompareOp = D3D11_COMPARISON_ALWAYS;
			}

			/* Stencil Test */
			if (stencilState.enabled)
			{
				depth->b.stencilTestEnable = true;
				depth->b.stencilCompareFunc = compare_ops[stencilState.testFunc];
				depth->b.stencilPassOp = stencil_ops[stencilState.zPass];
				depth->b.stencilFailOp = stencil_ops[stencilState.sFail];
				depth->b.stencilDepthFailOp = stencil_ops[stencilState.zFail];
				depth->b.stencilCompareMask = stencilState.testMask;
				depth->b.stencilWriteMask = stencilState.writeMask;
				e->stencilRef = stencilState.testRef;

				/* Nasty special case for Spongebob and similar where it tries to write zeros to alpha/stencil during
				 * depth-fail. We can't write to alpha then because the pixel is killed. However, we can invert the depth
				 * test and modify the alpha function... */
				if (SpongebobDepthInverseConditions(&stencilState))
				{
					blend->b.blendEnable = true;
					blend->b.blendOpAlpha = D3D11_BLEND_OP_ADD;
					blend->b.blendOpColor = D3D11_BLEND_OP_ADD;
					blend->b.srcColor = D3D11_BLEND_ZERO;
					blend->b.destColor = D3D11_BLEND_ZERO;
					blend->b.logicOpEnable = false;
					blend->b.srcAlpha = D3D11_BLEND_ZERO;
					blend->b.destAlpha = D3D11_BLEND_ZERO;
					blend->b.colorWriteMask = D3D11_COLOR_WRITE_ENABLE_ALPHA;

					depth->b.depthCompareOp = D3D11_COMPARISON_LESS; /* Inverse of GREATER_EQUAL */
					depth->b.stencilCompareFunc = D3D11_COMPARISON_ALWAYS;
					/* Invert */
					depth->b.stencilPassOp = D3D11_STENCIL_OP_ZERO;
					depth->b.stencilFailOp = D3D11_STENCIL_OP_ZERO;
					depth->b.stencilDepthFailOp = D3D11_STENCIL_OP_KEEP;

					de->dirtyRequiresRecheck |= DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE;
					gstate_c_dirty(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE);
				}
			}
			else
			{
				depth->b.stencilTestEnable = false;
			}
		}
	}

	if (gstate_c_is_dirty(DIRTY_VIEWPORTSCISSOR_STATE))
	{
		ViewportAndScissor vpAndScissor;
		DrawViewport *vp;
		D3D11_RECT *scissor;

		ConvertViewportAndScissor(
			useBufferedRendering,
			fbm_render_width(e->framebuffers), fbm_render_height(e->framebuffers),
			fbm_buffer_width(e->framebuffers), fbm_buffer_height(e->framebuffers),
			&vpAndScissor);

		vp = &e->viewport;
		vp->TopLeftX = vpAndScissor.viewportX;
		vp->TopLeftY = vpAndScissor.viewportY;
		vp->Width = vpAndScissor.viewportW;
		vp->Height = vpAndScissor.viewportH;
		vp->MinDepth = 0.0f;
		vp->MaxDepth = 1.0f;

		scissor = &e->scissor;
		scissor->left = vpAndScissor.scissorX;
		scissor->top = vpAndScissor.scissorY;
		scissor->right = vpAndScissor.scissorX + MAX(0, vpAndScissor.scissorW);
		scissor->bottom = vpAndScissor.scissorY + MAX(0, vpAndScissor.scissorH);
	}

	/* Only after all the state is worked out: there might have been interactions between depth and blend above. */
	if (gstate_c_is_dirty(DIRTY_BLEND_STATE))
		e->blendState = blend_state(e);
	if (gstate_c_is_dirty(DIRTY_RASTER_STATE))
		e->rasterState = raster_state(e);
	if (gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE))
		e->depthState = depth_state(e);
}

void d3d11_set_state(d3d11_draw_engine_t *e, bool setStencil, uint8_t stencilValue)
{
	draw_engine_t *de = &e->base;
	/* we go through Draw here because it automatically handles screen rotation, as needed in UWP on mobiles. */
	if (gstate_c_is_dirty(DIRTY_VIEWPORTSCISSOR_STATE))
	{
		draw_set_viewport(e->draw, &e->viewport);
		draw_set_scissor(e->draw, e->scissor.left, e->scissor.top, e->scissor.right - e->scissor.left, e->scissor.bottom - e->scissor.top);
	}
	if (gstate_c_is_dirty(DIRTY_RASTER_STATE))
		ID3D11DeviceContext_RSSetState(e->context, e->rasterState);
	if (gstate_c_is_dirty(DIRTY_BLEND_STATE))
	{
		/* Need to do this AFTER ApplyTexture because the process of depalettization can ruin the blend state. */
		float blendColor[4];

		Uint8x4ToFloat4(blendColor, e->blendColor);
		ID3D11DeviceContext_OMSetBlendState(e->context, e->blendState, blendColor, 0xFFFFFFFF);
	}
	if (gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE) || setStencil)
		ID3D11DeviceContext_OMSetDepthStencilState(e->context, e->depthState, setStencil ? stencilValue : e->stencilRef);
	gstate_c_clean(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_BLEND_STATE);
	gstate_c_dirty(de->dirtyRequiresRecheck);
	de->dirtyRequiresRecheck = 0;
}
