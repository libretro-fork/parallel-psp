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

#include "GPU/Directx9/GPU_DX9.h"

#include "Common/GPU/D3D9/D3D9StateCache.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/GPUState.h"

static const D3DBLEND blend_factors[BLENDFACTOR_COUNT] = {
	D3DBLEND_ZERO,
	D3DBLEND_ONE,
	D3DBLEND_SRCCOLOR,
	D3DBLEND_INVSRCCOLOR,
	D3DBLEND_DESTCOLOR,
	D3DBLEND_INVDESTCOLOR,
	D3DBLEND_SRCALPHA,
	D3DBLEND_INVSRCALPHA,
	D3DBLEND_DESTALPHA,
	D3DBLEND_INVDESTALPHA,
	D3DBLEND_BLENDFACTOR,
	D3DBLEND_INVBLENDFACTOR,
	D3DBLEND_BLENDFACTOR,
	D3DBLEND_INVBLENDFACTOR,
	/* The second color of the source would need D3D9Ex. */
	D3DBLEND_FORCE_DWORD,
	D3DBLEND_FORCE_DWORD,
	D3DBLEND_FORCE_DWORD
};

static const D3DBLENDOP blend_ops[BLENDEQ_COUNT] = {
	D3DBLENDOP_ADD,
	D3DBLENDOP_SUBTRACT,
	D3DBLENDOP_REVSUBTRACT,
	D3DBLENDOP_MIN,
	D3DBLENDOP_MAX
};

static const D3DCMPFUNC compare_ops[] = {
	D3DCMP_NEVER, D3DCMP_ALWAYS, D3DCMP_EQUAL, D3DCMP_NOTEQUAL,
	D3DCMP_LESS, D3DCMP_LESSEQUAL, D3DCMP_GREATER, D3DCMP_GREATEREQUAL
};

static const D3DSTENCILOP stencil_ops[] = {
	D3DSTENCILOP_KEEP,
	D3DSTENCILOP_ZERO,
	D3DSTENCILOP_REPLACE,
	D3DSTENCILOP_INVERT,
	D3DSTENCILOP_INCRSAT,
	D3DSTENCILOP_DECRSAT,
	D3DSTENCILOP_KEEP, /* reserved */
	D3DSTENCILOP_KEEP /* reserved */
};

/* If we are rendering at a higher resolution, linear is probably best for the dest color. */
static void set_target_sampler(IDirect3DDevice9 *device)
{
	IDirect3DDevice9_SetSamplerState(device, 1, D3DSAMP_MAGFILTER, D3DTEXF_LINEAR);
	IDirect3DDevice9_SetSamplerState(device, 1, D3DSAMP_MINFILTER, D3DTEXF_LINEAR);
	IDirect3DDevice9_SetSamplerState(device, 1, D3DSAMP_ADDRESSU, D3DTADDRESS_CLAMP);
	IDirect3DDevice9_SetSamplerState(device, 1, D3DSAMP_ADDRESSV, D3DTADDRESS_CLAMP);
}

void d3d9_apply_state(d3d9_draw_engine_t *e, int prim)
{
	draw_engine_t *de = &e->base;
	const bool useBufferedRendering = e->framebuffers->useBufferedRendering;

	if (!gstate_c_is_dirty(DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE))
	{
		/* nothing to do */
		return;
	}

	if (!gstate_is_mode_clear())
	{
		if (e->fboTexBindState == FBO_TEX_COPY_BIND_TEX)
		{
			/* Note that this is positions, not UVs, that we need the copy from. */
			fbm_bind_as_texture(e->framebuffers, 1, e->framebuffers->currentRenderVfb, BINDFBCOLOR_MAY_COPY, 0);
			set_target_sampler(e->device);
			de->fboTexBound = true;
			e->fboTexBindState = FBO_TEX_NONE;
		}
	}

	if (gstate_c_is_dirty(DIRTY_BLEND_STATE))
	{
		if (gstate_is_mode_clear())
		{
			u32 mask;

			dxstate_render(D3DRS_ALPHABLENDENABLE, FALSE);
			/* Color Mask */
			mask = 0;
			if (gstate_is_clear_mode_color_mask())
				mask |= 7;
			if (gstate_is_clear_mode_alpha_mask())
				mask |= 8;
			dxstate_render(D3DRS_COLORWRITEENABLE, mask);
		}
		else
		{
			const GenericMaskState *maskState;
			GenericBlendState *blendState;

			ConvertPipelineState(&de->pipelineState, e->draw->shaderLanguageDesc.bitwiseOps, gstate_c_use(GPU_USE_SHADER_BLENDING));
			maskState = &de->pipelineState.maskState;
			blendState = &de->pipelineState.blendState;
			/* We ignore the logicState on D3D since there's no support, the emulation of it is blend-and-shader only. */

			if (PipelineStateReadsFramebuffer(&de->pipelineState))
			{
				e->fboTexBindState = draw_engine_read_framebuffer();
				/* The shader takes over the responsibility for blending, so recompute. */
				ApplyStencilReplaceAndLogicOpIgnoreBlend(blendState->replaceAlphaWithStencil, blendState);

				if (e->fboTexBindState == FBO_TEX_COPY_BIND_TEX)
				{
					/* Note that this is positions, not UVs, that we need the copy from. */
					fbm_bind_as_texture(e->framebuffers, 1, e->framebuffers->currentRenderVfb, BINDFBCOLOR_MAY_COPY | BINDFBCOLOR_UNCACHED, DRAW_ALL_LAYERS);
					set_target_sampler(e->device);
					de->fboTexBound = true;
					e->fboTexBindState = FBO_TEX_NONE;
					de->dirtyRequiresRecheck |= DIRTY_BLEND_STATE;
					gstate_c_dirty(DIRTY_BLEND_STATE);
				}
				else if (e->fboTexBindState == FBO_TEX_READ_FRAMEBUFFER)
				{
					/* Not supported. */
					e->fboTexBindState = FBO_TEX_NONE;
				}

				de->dirtyRequiresRecheck |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
			}
			else if (de->fboTexBound)
			{
				de->dirtyRequiresRecheck |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
				de->fboTexBound = false;
			}

			if (blendState->blendEnabled)
			{
				dxstate_render(D3DRS_ALPHABLENDENABLE, TRUE);
				dxstate_render(D3DRS_SEPARATEALPHABLENDENABLE, TRUE);
				dxstate_blend_op(blend_ops[(size_t)blendState->eqColor], blend_ops[(size_t)blendState->eqAlpha]);
				dxstate_blend_func(
					blend_factors[(size_t)blendState->srcColor], blend_factors[(size_t)blendState->dstColor],
					blend_factors[(size_t)blendState->srcAlpha], blend_factors[(size_t)blendState->dstAlpha]);
				if (blendState->dirtyShaderBlendFixValues)
				{
					de->dirtyRequiresRecheck |= DIRTY_SHADERBLEND;
					gstate_c_dirty(DIRTY_SHADERBLEND);
				}
				if (blendState->useBlendColor)
					dxstate_blend_color(blendState->blendColor);
			}
			else
			{
				dxstate_render(D3DRS_ALPHABLENDENABLE, FALSE);
			}

			dxstate_render(D3DRS_COLORWRITEENABLE, maskState->channelMask);
		}
	}

	if (gstate_c_is_dirty(DIRTY_RASTER_STATE))
	{
		bool wantCull = !gstate_is_mode_clear() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP && gstate_is_cull_enabled();

		if (wantCull)
			if (gstate_cull_mode() == 1)
				dxstate_render(D3DRS_CULLMODE, D3DCULL_CCW);
			else
				dxstate_render(D3DRS_CULLMODE, D3DCULL_CW);
		else
			dxstate_render(D3DRS_CULLMODE, D3DCULL_NONE);
		if (gstate_is_mode_clear())
		{
			/* Well, probably doesn't matter... */
			dxstate_render(D3DRS_SHADEMODE, D3DSHADE_GOURAUD);
		}
		else
		{
			dxstate_render(D3DRS_SHADEMODE, gstate_shade_mode() == GE_SHADE_GOURAUD ? D3DSHADE_GOURAUD : D3DSHADE_FLAT);
		}

		/* We use fixed-function user clipping on D3D9, where available, for negative Z clipping. */
		if (e->draw->caps.clipPlanesSupported >= 1)
		{
			bool wantClip = !gstate_is_mode_through() && gstate_c.submitType == SUBMIT_DRAW;

			dxstate_render(D3DRS_CLIPPLANEENABLE, wantClip ? 1 : 0);
		}
	}

	if (gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE))
	{
		GenericStencilFuncState stencilState;

		ConvertStencilFuncState(&stencilState);

		/* Set Stencil/Depth */
		if (gstate_is_mode_clear())
		{
			bool alphaMask;
			/* Depth Test */
			dxstate_render(D3DRS_ZENABLE, TRUE);
			dxstate_render(D3DRS_ZFUNC, D3DCMP_ALWAYS);
			dxstate_render(D3DRS_ZWRITEENABLE, gstate_is_clear_mode_depth_mask());

			/* Stencil Test */
			alphaMask = gstate_is_clear_mode_alpha_mask();
			if (alphaMask)
			{
				dxstate_render(D3DRS_STENCILENABLE, TRUE);
				dxstate_stencil_op(D3DSTENCILOP_REPLACE, D3DSTENCILOP_REPLACE, D3DSTENCILOP_REPLACE);
				dxstate_render(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
				dxstate_render(D3DRS_STENCILREF, 0xFF);
				dxstate_render(D3DRS_STENCILMASK, 0xFF);
				dxstate_render(D3DRS_STENCILWRITEMASK, stencilState.writeMask);
			}
			else
			{
				dxstate_render(D3DRS_STENCILENABLE, FALSE);
			}
		}
		else
		{
			/* Depth Test */
			if (!IsDepthTestEffectivelyDisabled())
			{
				dxstate_render(D3DRS_ZENABLE, TRUE);
				dxstate_render(D3DRS_ZFUNC, compare_ops[gstate_depth_test_function()]);
				dxstate_render(D3DRS_ZWRITEENABLE, gstate_is_depth_write_enabled());
				draw_engine_note_depth_test(de, gstate_depth_test_function());
			}
			else
			{
				dxstate_render(D3DRS_ZENABLE, FALSE);
			}

			/* Stencil Test */
			if (stencilState.enabled)
			{
				dxstate_render(D3DRS_STENCILENABLE, TRUE);
				dxstate_render(D3DRS_STENCILFUNC, compare_ops[stencilState.testFunc]);
				dxstate_render(D3DRS_STENCILREF, stencilState.testRef);
				dxstate_render(D3DRS_STENCILMASK, stencilState.testMask);
				dxstate_stencil_op(stencil_ops[stencilState.sFail], stencil_ops[stencilState.zFail], stencil_ops[stencilState.zPass]);
				dxstate_render(D3DRS_STENCILWRITEMASK, stencilState.writeMask);

				/* Nasty special case for Spongebob and similar where it tries to write zeros to alpha/stencil during
				 * depth-fail. We can't write to alpha then because the pixel is killed. However, we can invert the depth
				 * test and modify the alpha function... */
				if (SpongebobDepthInverseConditions(&stencilState))
				{
					dxstate_render(D3DRS_ALPHABLENDENABLE, TRUE);
					dxstate_blend_op(D3DBLENDOP_ADD, D3DBLENDOP_ADD);
					dxstate_blend_func(D3DBLEND_ZERO, D3DBLEND_ZERO, D3DBLEND_ZERO, D3DBLEND_ZERO);
					dxstate_render(D3DRS_COLORWRITEENABLE, 8);

					dxstate_render(D3DRS_ZFUNC, D3DCMP_LESS);
					dxstate_render(D3DRS_STENCILFUNC, D3DCMP_ALWAYS);
					/* Invert */
					dxstate_stencil_op(D3DSTENCILOP_ZERO, D3DSTENCILOP_KEEP, D3DSTENCILOP_ZERO);

					de->dirtyRequiresRecheck |= DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE;
					gstate_c_dirty(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE);
				}
			}
			else
			{
				dxstate_render(D3DRS_STENCILENABLE, FALSE);
			}
		}
	}

	if (gstate_c_is_dirty(DIRTY_VIEWPORTSCISSOR_STATE))
	{
		ViewportAndScissor vpAndScissor;

		ConvertViewportAndScissor(useBufferedRendering,
			fbm_render_width(e->framebuffers), fbm_render_height(e->framebuffers),
			fbm_buffer_width(e->framebuffers), fbm_buffer_height(e->framebuffers),
			&vpAndScissor);

		dxstate_render(D3DRS_SCISSORTESTENABLE, TRUE);
		dxstate_scissor(vpAndScissor.scissorX, vpAndScissor.scissorY, vpAndScissor.scissorX + vpAndScissor.scissorW, vpAndScissor.scissorY + vpAndScissor.scissorH);

		dxstate_viewport(vpAndScissor.viewportX, vpAndScissor.viewportY, vpAndScissor.viewportW, vpAndScissor.viewportH, 0.0f, 1.0f);
	}

	gstate_c_clean(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_BLEND_STATE);
	gstate_c_dirty(de->dirtyRequiresRecheck);
	de->dirtyRequiresRecheck = 0;
}
