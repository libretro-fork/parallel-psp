/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <string.h>

#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/LogC.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/D3D12/GPU_D3D12.h"
#include "GPU/D3D12/psp_d3d12_motion.h"
#include "GPU/GPUState.h"

/* A constant buffer is read in blocks of 256 bytes. Either block of uniforms has two. */
enum
{
	UBO_ALIGN = 256,
	UBO_SIZE = 2 * UBO_ALIGN
};
typedef char base_block_fits[sizeof(UB_VS_FS_Base) <= UBO_SIZE ? 1 : -1];
typedef char light_block_fits[sizeof(UB_VS_Lights) <= UBO_SIZE ? 1 : -1];

static void init_device_objects(d3d12_draw_engine_t *e)
{
	pd3d12_sampler_desc_t samp;

	e->device = (pd3d12_t *)draw_native(e->draw, DRAW_NATIVE_DEVICE_EX);
	e->layout = pd3d12_game_layout(e->device);
	if (!e->layout)
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": no root signature for the draws");

	/* For the framebuffer copy and the palette: clamped, without mip levels. */
	memset(&samp, 0, sizeof(samp));
	samp.filter = 0; /* D3D12_FILTER_MIN_MAG_MIP_POINT */
	samp.address[0] = samp.address[1] = samp.address[2] = 3; /* D3D12_TEXTURE_ADDRESS_MODE_CLAMP */
	samp.max_lod = 1000.0f;
	e->samplerNearest = pd3d12_sampler(e->device, &samp);
	samp.filter = 0x14; /* D3D12_FILTER_MIN_MAG_LINEAR_MIP_POINT */
	e->samplerLinear = pd3d12_sampler(e->device, &samp);

#ifndef HAVE_DEKO3D
	/* Only with a frontend that has a temporal upscaler: its pipeline states are made here. */
	if (tu_has_interface())
	{
		e->motionPass = pd3d12_motion_create(e->device);
		if (!e->motionPass)
			WARN_LOG(LOG_G3D, "The temporal upscaler's motion vectors cannot be drawn on this device");
		tu_set_supported(e->motionPass != NULL);
	}
#endif
}

static void destroy_device_objects(d3d12_draw_engine_t *e)
{
	if (!e->draw)
		return;
	draw_set_invalidation_callback(e->draw, NULL, NULL);
	e->base.invalidationCallbackInstalled = false;
	tu_set_supported(false);
#ifndef HAVE_DEKO3D
	pd3d12_motion_destroy(e->device, e->motionPass);
#endif
	e->motionPass = NULL;
	if (e->layout)
		pd3d12_layout_release(e->device, e->layout);
	e->layout = NULL;
	e->lastPipeline = NULL;
	e->texture = NULL;
	e->boundSecondary = NULL;
	e->boundDepal = NULL;
}

static void device_lost(draw_engine_t *de)
{
	d3d12_draw_engine_t *e = (d3d12_draw_engine_t *)de;

	destroy_device_objects(e);
	d3d12_draw_engine_dirty(e);
	e->draw = NULL;
	e->device = NULL;
}

static void device_restore(draw_engine_t *de, DrawContext *draw)
{
	d3d12_draw_engine_t *e = (d3d12_draw_engine_t *)de;

	e->draw = draw;
	init_device_objects(e);
}

static void invalidate(void *user, int flags)
{
	if (flags & INVALIDATE_RENDER_PASS_STATE)
	{
		/* Another target: its viewport and scissor are on the list, and thin3d may have drawn. */
		gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		((d3d12_draw_engine_t *)user)->lastPipeline = NULL;
	}
}

void d3d12_draw_engine_begin_frame(d3d12_draw_engine_t *e)
{
	if (!e->base.invalidationCallbackInstalled)
	{
		draw_set_invalidation_callback(e->draw, invalidate, e);
		e->base.invalidationCallbackInstalled = true;
	}
	e->lastPipeline = NULL;
	/* Bound again when needed: nothing of an earlier frame lingers. */
	e->boundDepal = NULL;
	e->boundSecondary = NULL;
	d3d12_draw_engine_dirty(e);
}

void d3d12_draw_engine_dirty(d3d12_draw_engine_t *e)
{
	e->baseAddress = 0;
	e->lightAddress = 0;
	e->dirtyUniforms = DIRTY_BASE_UNIFORMS | DIRTY_LIGHT_UNIFORMS;
	e->texture = NULL;
	e->sampler = 0;
	gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
}

void d3d12_draw_engine_set_depal(d3d12_draw_engine_t *e, pd3d12_texture_t *depal, bool smooth)
{
	if (e->boundDepal == depal)
		return;
	e->boundDepal = depal;
	e->boundDepalSmoothed = smooth;
	gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
}

/* ---- State: GPU/Vulkan/StateMappingVulkan.cpp's part, in Direct3D 12's values ---- */

static const uint8_t blend_factors[BLENDFACTOR_COUNT] = {
	1, /* ZERO */
	2, /* ONE */
	3, /* SRC_COLOR */
	4, /* INV_SRC_COLOR */
	9, /* DEST_COLOR */
	10, /* INV_DEST_COLOR */
	5, /* SRC_ALPHA */
	6, /* INV_SRC_ALPHA */
	7, /* DEST_ALPHA */
	8, /* INV_DEST_ALPHA */
	14, /* BLEND_FACTOR */
	15, /* INV_BLEND_FACTOR */
	14, /* (constant alpha: the blend factor) */
	15,
	16, /* SRC1_COLOR */
	17, /* INV_SRC1_COLOR */
	18, /* SRC1_ALPHA */
	19, /* INV_SRC1_ALPHA */
	2
};

/* Direct3D takes no colour factor for the alpha channel: its alpha is the same factor. */
static uint8_t alpha_factor(uint8_t factor)
{
	switch (factor)
	{
	case 3:
		return 5;
	case 4:
		return 6;
	case 9:
		return 7;
	case 10:
		return 8;
	case 16:
		return 18;
	case 17:
		return 19;
	default:
		return factor;
	}
}

static const uint8_t blend_ops[BLENDEQ_COUNT] = { 1, 2, 3, 4, 5 };
/* GE order: never, always, equal, not equal, less, less or equal, greater, greater or equal. */
static const uint8_t compare_ops[] = { 1, 8, 3, 6, 2, 4, 5, 7 };
/* GE order: keep, zero, replace, invert, increment, decrement (both saturate). */
static const uint8_t stencil_ops[] = { 1, 2, 3, 6, 4, 5, 1, 1 };
enum
{
	D3D12_OP_REPLACE = 3,
	D3D12_CMP_ALWAYS = 8,
	D3D12_CMP_LESS = 2
};

static void convert_state(d3d12_draw_engine_t *e, int prim)
{
	draw_engine_t *de = &e->base;
	pd3d12_game_key_t *key = &e->key;
	const bool useBufferedRendering = e->framebuffers->useBufferedRendering;
	/* No fans and no points or lines here: lists, and strips as they come. */
	key->topology = prim == GE_PRIM_TRIANGLE_STRIP ? 5 : 4;

	if (gstate_c_is_dirty(DIRTY_BLEND_STATE))
	{
		if (gstate_is_mode_clear())
		{
			bool colorMask;
			bool alphaMask;

			key->blend_enable = false;
			key->blend_op = key->blend_op_alpha = 1;
			key->blend_src = key->blend_src_alpha = 2;
			key->blend_dst = key->blend_dst_alpha = 1;
			colorMask = gstate_is_clear_mode_color_mask();
			alphaMask = gstate_is_clear_mode_alpha_mask();
			key->write_mask = (colorMask ? 7 : 0) | (alphaMask ? 8 : 0);
		}
		else
		{
			const GenericMaskState *maskState;
			GenericBlendState *blendState;

			ConvertPipelineState(&de->pipelineState, e->draw->shaderLanguageDesc.bitwiseOps, gstate_c_use(GPU_USE_SHADER_BLENDING));
			maskState = &de->pipelineState.maskState;
			blendState = &de->pipelineState.blendState;

			if (PipelineStateReadsFramebuffer(&de->pipelineState) && useBufferedRendering)
			{
				e->fboTexBindState = draw_engine_read_framebuffer();
				/* The shader blends: what is left for the blend state is alpha. */
				ApplyStencilReplaceAndLogicOpIgnoreBlend(blendState->replaceAlphaWithStencil, blendState);
				de->dirtyRequiresRecheck |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
			}
			else if (de->fboTexBound)
			{
				e->boundSecondary = NULL;
				de->fboTexBound = false;
				de->dirtyRequiresRecheck |= DIRTY_FRAGMENTSHADER_STATE;
				gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
			}

			if (blendState->blendEnabled)
			{
				key->blend_enable = true;
				key->blend_op = blend_ops[(size_t)blendState->eqColor];
				key->blend_op_alpha = blend_ops[(size_t)blendState->eqAlpha];
				key->blend_src = blend_factors[(size_t)blendState->srcColor];
				key->blend_src_alpha = alpha_factor(blend_factors[(size_t)blendState->srcAlpha]);
				key->blend_dst = blend_factors[(size_t)blendState->dstColor];
				key->blend_dst_alpha = alpha_factor(blend_factors[(size_t)blendState->dstAlpha]);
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
				key->blend_enable = false;
				key->blend_op = key->blend_op_alpha = 1;
				key->blend_src = key->blend_src_alpha = 2;
				key->blend_dst = key->blend_dst_alpha = 1;
			}
			key->write_mask = maskState->channelMask; /* the bits match */
			/* (no logic operations on a normalized target in Direct3D 12: GPU_USE_LOGIC_OP is
			 * off, and the shaders and the blend state above stand in where they can) */
		}
	}

	if (gstate_c_is_dirty(DIRTY_RASTER_STATE))
	{
		bool wantCull = !gstate_is_mode_clear() && prim != GE_PRIM_RECTANGLES && prim > GE_PRIM_LINE_STRIP && gstate_is_cull_enabled();
		/* D3D12_CULL_MODE: none 1, front 2, back 3. */
		key->cull = wantCull ? (gstate_cull_mode() ? 2 : 3) : 1;
		if (gstate_is_mode_clear() || gstate_is_mode_through())
			key->depth_clamp = false;
		else if (gstate_depth_range_min() == 0 || gstate_depth_range_max() == 65535)
			key->depth_clamp = gstate_is_depth_clip_enabled() && gstate_c_use(GPU_USE_DEPTH_CLAMP);
		else
			key->depth_clamp = false;
	}

	if (gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE))
	{
		GenericStencilFuncState stencilState;

		ConvertStencilFuncState(&stencilState);
		key->stencil_read_mask = 0xff;
		key->stencil_write_mask = 0xff;

		if (gstate_is_mode_clear())
		{
			key->depth_test = true;
			key->depth_func = D3D12_CMP_ALWAYS;
			key->depth_write = gstate_is_clear_mode_depth_mask();
			key->stencil_func = D3D12_CMP_ALWAYS;
			key->stencil_pass = key->stencil_fail = key->stencil_depth_fail = D3D12_OP_REPLACE;
			if (gstate_is_clear_mode_alpha_mask())
			{
				key->stencil_enable = true;
				e->useStencil = true;
				/* The vertex's alpha, set with the draw; the write mask applies all the same. */
				e->stencilRef = 0xFF;
				key->stencil_write_mask = stencilState.writeMask;
			}
			else
			{
				key->stencil_enable = false;
				e->useStencil = false;
			}
		}
		else
		{
			if (!IsDepthTestEffectivelyDisabled())
			{
				key->depth_test = true;
				key->depth_func = compare_ops[gstate_depth_test_function()];
				key->depth_write = gstate_is_depth_write_enabled();
				draw_engine_note_depth_test(de, gstate_depth_test_function());
			}
			else
			{
				key->depth_test = false;
				key->depth_write = false;
				key->depth_func = D3D12_CMP_ALWAYS;
			}

			if (stencilState.enabled)
			{
				key->stencil_enable = true;
				key->stencil_func = compare_ops[stencilState.testFunc];
				key->stencil_pass = stencil_ops[stencilState.zPass];
				key->stencil_fail = stencil_ops[stencilState.sFail];
				key->stencil_depth_fail = stencil_ops[stencilState.zFail];
				/* The masks are the pipeline state's in Direct3D 12; the reference is the list's. */
				key->stencil_read_mask = stencilState.testMask;
				key->stencil_write_mask = stencilState.writeMask;
				e->useStencil = true;
				e->stencilRef = stencilState.testRef;

				/* Zeros to alpha and stencil where depth fails: the inverse test, as on Vulkan. */
				if (SpongebobDepthInverseConditions(&stencilState))
				{
					key->blend_enable = true;
					key->blend_op = key->blend_op_alpha = 1;
					key->blend_src = key->blend_dst = 1;
					key->blend_src_alpha = key->blend_dst_alpha = 1;
					key->write_mask = 8;
					key->depth_func = D3D12_CMP_LESS;
					key->stencil_func = D3D12_CMP_ALWAYS;
					key->stencil_pass = 2;
					key->stencil_fail = 2;
					key->stencil_depth_fail = 1;
					de->dirtyRequiresRecheck |= DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE;
					gstate_c_dirty(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE);
				}
			}
			else
			{
				key->stencil_enable = false;
				key->stencil_func = D3D12_CMP_ALWAYS;
				key->stencil_pass = key->stencil_fail = key->stencil_depth_fail = D3D12_OP_REPLACE;
				e->useStencil = false;
			}
		}
	}

	if (gstate_c_is_dirty(DIRTY_VIEWPORTSCISSOR_STATE))
	{
		ViewportAndScissor vpAndScissor;

		ConvertViewportAndScissor(
			useBufferedRendering,
			fbm_render_width(e->framebuffers), fbm_render_height(e->framebuffers),
			fbm_buffer_width(e->framebuffers), fbm_buffer_height(e->framebuffers),
			&vpAndScissor);
		e->viewport[0] = vpAndScissor.viewportX;
		e->viewport[1] = vpAndScissor.viewportY;
		e->viewport[2] = vpAndScissor.viewportW;
		e->viewport[3] = vpAndScissor.viewportH;
		e->scissor[0] = vpAndScissor.scissorX;
		e->scissor[1] = vpAndScissor.scissorY;
		e->scissor[2] = vpAndScissor.scissorW > 0 ? vpAndScissor.scissorW : 0;
		e->scissor[3] = vpAndScissor.scissorH > 0 ? vpAndScissor.scissorH : 0;
	}
}

static void bind_blend_texture(d3d12_draw_engine_t *e)
{
	if (gstate_is_mode_clear() || e->fboTexBindState != FBO_TEX_COPY_BIND_TEX)
	{
		e->boundSecondary = NULL;
		return;
	}
	fbm_bind_as_texture(e->framebuffers, 1, e->framebuffers->currentRenderVfb, BINDFBCOLOR_MAY_COPY | BINDFBCOLOR_UNCACHED, DRAW_ALL_LAYERS);
	e->boundSecondary = (pd3d12_texture_t *)draw_native(e->draw, DRAW_NATIVE_BOUND_TEXTURE1_IMAGEVIEW);
	e->base.fboTexBound = true;
	e->fboTexBindState = FBO_TEX_NONE;
	/* Dirty, so that the copy is made again next time. */
	e->base.dirtyRequiresRecheck |= DIRTY_BLEND_STATE;
}

static bool uses_blend_constant(const pd3d12_game_key_t *key)
{
	/* D3D12_BLEND_BLEND_FACTOR is 14, and D3D12_BLEND_INV_BLEND_FACTOR 15. */
	return key->blend_enable && ((key->blend_src & ~1) == 14 || (key->blend_dst & ~1) == 14 || (key->blend_src_alpha & ~1) == 14 || (key->blend_dst_alpha & ~1) == 14);
}

static void apply_late_state(d3d12_draw_engine_t *e, bool setStencil, uint8_t stencilValue)
{
	if (gstate_c_is_dirty(DIRTY_VIEWPORTSCISSOR_STATE))
	{
		pd3d12_set_scissor(e->device, e->scissor[0], e->scissor[1], e->scissor[2], e->scissor[3]);
		pd3d12_set_viewport(e->device, e->viewport[0], e->viewport[1], e->viewport[2], e->viewport[3], 0.0f, 1.0f);
	}
	if ((gstate_c_is_dirty(DIRTY_DEPTHSTENCIL_STATE) && e->useStencil) || setStencil)
		pd3d12_set_stencil_ref(e->device, setStencil ? stencilValue : e->stencilRef);
	if (gstate_c_is_dirty(DIRTY_BLEND_STATE) && e->lastUsesBlendConstant)
	{
		float color[4];

		Uint8x4ToFloat4(color, e->blendColor);
		pd3d12_set_blend_factor(e->device, color);
	}
}

/* ---- Drawing ---- */

/* The pipeline of the state and the shaders; false when the draw has to be skipped. */
static bool apply_pipeline(d3d12_draw_engine_t *e, GEPrimitiveType prim, bool hardware, bool setStencil, uint8_t stencilValue)
{
	draw_engine_t *de = &e->base;
	const bool state = prim != e->lastPrim || gstate_c_is_dirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE);

	if (!e->lastPipeline || state || gstate_c_is_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE))
	{
		pd3d12_pipeline_t *pipeline;
		VShaderID vsid;
		FShaderID fsid;
		bool blendConstant;

		const d3d12_shader_t *vs, *fs;
		if (state)
			convert_state(e, prim);
		d3d12_shaders_ids(e->shaders, de->decoder->fmt_, &de->pipelineState, hardware, de->clipFlags, &vsid, &fsid);
		vs = d3d12_vertex_shader(e->shaders, vsid);
		fs = d3d12_fragment_shader(e->shaders, fsid);
		pipeline = d3d12_pipeline(e->pipelines, e->layout, &e->key, hardware ? &de->decoder->decFmt : NULL, vs, fs, shader_id_bit(vsid, VS_BIT_LMODE));
		if (!pipeline)
			return false;
		bind_blend_texture(e); /* (may copy: before anything of the draw is bound) */

		blendConstant = uses_blend_constant(&e->key);
		if (pipeline != e->lastPipeline && e->lastPipeline && !(e->lastUsesBlendConstant && blendConstant))
			gstate_c_dirty(DIRTY_BLEND_STATE);
		e->lastPipeline = pipeline;
		e->lastUsesBlendConstant = blendConstant;
		e->vsSpec = vs->specAddress;
		e->fsSpec = fs->specAddress;
		apply_late_state(e, setStencil, stencilValue);
		gstate_c_clean(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
		gstate_c_dirty(de->dirtyRequiresRecheck);
		de->dirtyRequiresRecheck = 0;
	}
	e->lastPrim = prim;
	return true;
}

static uint64_t push_block(d3d12_draw_engine_t *e, const void *data, size_t size)
{
	uint64_t address = 0;
	void *memory = pd3d12_push(e->device, UBO_SIZE, UBO_ALIGN, &address);

	if (memory)
		memcpy(memory, data, size);
	return address;
}

/* Uniform blocks that changed, and everything a draw reads, onto the list. */
static void bind_draw(d3d12_draw_engine_t *e, bool pixelMapped)
{
	pd3d12_t *device = e->device;
	const d3d12_uniforms_t *uniforms = e->shaders->uniforms;
	unsigned serial;

	e->dirtyUniforms |= d3d12_update_uniforms(e->shaders, pixelMapped);
	serial = pd3d12_serial(device);
	if (serial != e->uboSerial)
	{
		/* Another list: what was pushed for the last one is not this one's. */
		e->uboSerial = serial;
		e->baseAddress = 0;
		e->lightAddress = 0;
	}
	if ((e->dirtyUniforms & DIRTY_BASE_UNIFORMS) || !e->baseAddress)
		e->baseAddress = push_block(e, &uniforms->base, sizeof(uniforms->base));
	if ((e->dirtyUniforms & DIRTY_LIGHT_UNIFORMS) || !e->lightAddress)
		e->lightAddress = push_block(e, &uniforms->lights, sizeof(uniforms->lights));
	e->dirtyUniforms &= ~(DIRTY_BASE_UNIFORMS | DIRTY_LIGHT_UNIFORMS);
	/* What is bound stays bound: the device core sends only what differs. */
	pd3d12_bind_pipeline(device, e->lastPipeline);
	pd3d12_bind_constants(device, PD3D12_GAME_BASE, e->baseAddress);
	pd3d12_bind_constants(device, PD3D12_GAME_LIGHTS, e->lightAddress);
	pd3d12_bind_constants(device, PD3D12_GAME_SPEC_VERTEX, e->vsSpec);
	pd3d12_bind_constants(device, PD3D12_GAME_SPEC_PIXEL, e->fsSpec);
	pd3d12_bind_texture(device, PD3D12_GAME_TEXTURE, e->texture);
	pd3d12_bind_sampler(device, PD3D12_GAME_SAMPLER, e->sampler);
	pd3d12_bind_texture(device, PD3D12_GAME_FRAMEBUFFER, e->boundSecondary);
	pd3d12_bind_sampler(device, PD3D12_GAME_SAMPLER + 1, e->samplerNearest);
	pd3d12_bind_texture(device, PD3D12_GAME_PALETTE, e->boundDepal);
	pd3d12_bind_sampler(device, PD3D12_GAME_SAMPLER + 2, e->boundDepal && e->boundDepalSmoothed ? e->samplerLinear : e->samplerNearest);
}

static void take_texture(d3d12_draw_engine_t *e)
{
	e->texture = e->textures->texture;
	e->sampler = e->textures->sampler;
}

static void drop_draw(draw_engine_t *de)
{
	index_gen_setup(&de->indexGen, de->indexGen.base);
	de->numDecodedVerts = 0;
	de->numDrawVerts = 0;
	de->numDrawInds = 0;
	de->vertexCountInDrawCalls = 0;
	de->expandedVertsInDrawCalls = 0;
	de->numVertsToDecode = 0;
	de->decodeIndsCounter = 0;
	de->decodeVertsCounter = 0;
	gstate_c.vertexFullAlpha = true;
}

/* What the motion vector pass draws this draw with: GPU/Vulkan/DrawEngineVulkan.cpp's
 * part, from Direct3D 12's values. */
static void record_motion(const d3d12_draw_engine_t *e, bool hardware, const void *positions, u32 stride, u32 vertexCount, const u16 *inds, u32 indexCount)
{
	const pd3d12_game_key_t *key = &e->key;
	tu_draw_desc_t desc;
	uint64_t signature;
	int i;
	/* A draw that writes depth is a surface, blended or not (games leave blending on).
	 * Without depth, blended over what is behind it or leaving nothing, it has none. */
	if (!key->depth_write && (key->blend_enable || key->write_mask == 0))
		return;
	memset(&desc, 0, sizeof(desc));
	desc.topology = key->topology == 5 ? TU_TRIANGLE_STRIP : TU_TRIANGLE_LIST;
	if (!key->depth_test)
	{
		desc.depth = TU_DEPTH_ALWAYS;
	}
	else
	{
		/* D3D12_COMPARISON_FUNC */
		switch (key->depth_func)
		{
		case 8:
			desc.depth = TU_DEPTH_ALWAYS;
			break;
		case 2:
		case 4:
			desc.depth = TU_DEPTH_LEQUAL;
			break;
		case 5:
		case 7:
			desc.depth = TU_DEPTH_GEQUAL;
			break;
		/* A second pass over what is there, or nothing at all. */
		default:
			return;
		}
	}
	desc.cull = key->cull == 2 ? TU_CULL_FRONT : key->cull == 3 ? TU_CULL_BACK :
																  TU_CULL_NONE;
	desc.clamp = key->depth_clamp;
	desc.positions = positions;
	desc.stride = stride;
	desc.vertex_count = vertexCount;
	desc.has_w = !hardware;
	desc.indices = inds;
	desc.index_count = indexCount;
	if (hardware)
	{
		screen_matrix(desc.to_screen);
	}
	else
	{
		desc.to_screen[0] = desc.to_screen[5] = desc.to_screen[10] = desc.to_screen[15] = 1.0f;
		if (!gstate_is_mode_through())
		{
			desc.to_screen[12] = -(float)gstate_offset_x();
			desc.to_screen[13] = -(float)gstate_offset_y();
		}
	}
	desc.offset_x = (float)gstate_c.curRTOffsetX;
	desc.offset_y = (float)gstate_c.curRTOffsetY;
	desc.scale_x = (float)(2.0 / gstate_c.curRTWidth);
	desc.scale_y = (float)(2.0 / gstate_c.curRTHeight);
	for (i = 0; i < 4; i++)
	{
		desc.viewport[i] = e->viewport[i];
		desc.scissor[i] = e->scissor[i];
	}
	signature = tu_hash_init();
	signature = tu_hash(signature, e->base.decoder->fmt_);
	signature = tu_hash(signature, (u32)desc.topology | (hardware ? 0x100 : 0) | (gstate_is_mode_through() ? 0x200 : 0));
	signature = tu_hash(signature, vertexCount);
	signature = tu_hash(signature, indexCount);
	signature = tu_hash(signature, gstate_is_texture_map_enabled() ? gstate_texture_address(0) : 0);
	desc.signature = signature;
	tu_record(&desc);
}

/* All of these return false if the draw has to be skipped. */
static bool flush_hardware(d3d12_draw_engine_t *e, GEPrimitiveType prim, bool recordMotion, bool flatShaded)
{
	draw_engine_t *de = &e->base;
	const VertexDecoder *decoder = de->decoder;
	pd3d12_t *device = e->device;
	TextureApplyResult texture;
	uint64_t vbAddress = 0, ibAddress = 0;
	size_t vbSize;
	unsigned vbSerial;
	u8 *dest;
	u16 *indices = NULL;
	bool useElements;
	int vertexCount, maxIndex;

	/* Decoded into the list's upload memory, unless they are read again here. */
	if ((de->lastVType & GE_VTYPE_WEIGHT_MASK) || recordMotion)
	{
		draw_engine_decode_verts(de, decoder, de->decoded);
		vbSize = (size_t)de->numDecodedVerts * decoder->decFmt.stride;
		dest = (u8 *)pd3d12_push(device, vbSize, 16, &vbAddress);
		if (dest)
			memcpy(dest, de->decoded, vbSize);
	}
	else
	{
		vbSize = (size_t)draw_engine_verts_to_decode(de) * decoder->decFmt.stride;
		dest = (u8 *)pd3d12_push(device, vbSize, 16, &vbAddress);
		if (dest)
			draw_engine_decode_verts(de, decoder, dest);
	}
	vbSerial = pd3d12_serial(device);
	if (!dest)
		return false;

	/* The indices are generated into the list's memory too, unless they are read again
	 * here (the motion vectors, the depth raster). */
	if (!recordMotion && !de->depthRaster && !flatShaded && !draw_engine_pure(de))
		indices = (u16 *)pd3d12_push(device, sizeof(u16) * draw_engine_index_bound(de), 16, &ibAddress);
	if (indices)
		draw_engine_indices_to(de, indices, &prim, &vertexCount, &maxIndex, &useElements);
	else
	{
		draw_engine_indices(de, &prim, &vertexCount, &maxIndex, &useElements, flatShaded);
		if (flatShaded)
			index_provoking_last_to_first(prim, de->decIndex, vertexCount);
	}
	gpuStats.perFrame.numVertsDrawn += vertexCount;
	draw_engine_note_alpha(de);

	if (texture_cache_apply_dirty(&e->textures->base, false, &texture))
	{
		texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, false);
		take_texture(e);
	}
	if (!apply_pipeline(e, prim, true, false, 0))
		return false;
	bind_draw(e, false);

	if (pd3d12_serial(device) != vbSerial)
	{
		/* A readback on the way sent the list the vertices were pushed for. Its
		 * memory can still be read: over to this list's. */
		u8 *again = (u8 *)pd3d12_push(device, vbSize, 16, &vbAddress);

		if (!again)
			return false;
		memcpy(again, dest, vbSize);
		/* (and the indices, from where they were generated) */
		if (indices)
		{
			const u16 *first = indices;

			indices = (u16 *)pd3d12_push(device, sizeof(u16) * vertexCount, 16, &ibAddress);
			if (!indices)
				return false;
			memcpy(indices, first, sizeof(u16) * vertexCount);
		}
	}
	pd3d12_bind_vertices(device, vbAddress, vbSize);
	if (useElements)
	{
		if (!indices)
		{
			indices = (u16 *)pd3d12_push(device, sizeof(u16) * vertexCount, 16, &ibAddress);
			if (indices)
				memcpy(indices, de->decIndex, sizeof(u16) * vertexCount);
		}
		if (indices)
		{
			pd3d12_bind_indices(device, ibAddress, sizeof(u16) * vertexCount);
			pd3d12_draw_indexed(device, vertexCount, 0, 0);
		}
	}
	else
		pd3d12_draw(device, vertexCount, 0);
	if (recordMotion)
		record_motion(e, true, de->decoded + decoder->decFmt.posoff, decoder->decFmt.stride, useElements ? de->numDecodedVerts : vertexCount, useElements ? de->decIndex : NULL, useElements ? vertexCount : 0);
	if (de->depthRaster)
		draw_engine_depth_raw(de, prim, vertexCount);
	return true;
}

static void clear_target(d3d12_draw_engine_t *e, const SoftwareTransformResult *result)
{
	const bool clearColor = gstate_is_clear_mode_color_mask();
	const bool clearAlpha = gstate_is_clear_mode_alpha_mask(); /* and stencil */
	int mask = 0;

	if (clearColor || clearAlpha)
		mask |= DRAW_ASPECT_COLOR;
	if (gstate_is_clear_mode_depth_mask())
		mask |= DRAW_ASPECT_DEPTH;
	if (clearAlpha)
		mask |= DRAW_ASPECT_STENCIL;
	/* Alpha and stencil are one on the PSP: cleared to the same value. */
	draw_clear(e->draw, mask, result->color, result->depth, result->color >> 24);
	if (gstate_c_use(GPU_USE_CLEAR_RAM_HACK) && clearColor && (clearAlpha || gstate_frame_buf_format() == GE_FORMAT_565))
		fbm_clear_memory(e->framebuffers, gstate_scissor_x1(), gstate_scissor_y1(), gstate_scissor_x2() + 1, gstate_scissor_y2() + 1, result->color);
}

static bool flush_software(d3d12_draw_engine_t *e, bool recordMotion, bool flatShaded)
{
	draw_engine_t *de = &e->base;
	pd3d12_t *device = e->device;
	TextureApplyResult texture;
	SoftwareTransformResult result;
	SoftwareTransformAction action;
	GEPrimitiveType prim;
	u16 *inds = de->decIndex;
	bool applySampler;
	int vertexCount;

	gpuStats.perFrame.numSoftTransformedDraws++;
	draw_engine_decode_verts(de, de->decoder, de->decoded);
	vertexCount = draw_engine_decode_inds(de);
	draw_engine_note_alpha(de);
	gpuStats.perFrame.numVertsDrawn += vertexCount;
	/* From here on an indexed list of triangles, lines or points: no strips, no fans. */
	prim = index_gen_prim(de->drawInds[0].prim);

	if (de->depthRaster)
		draw_engine_depth_decoded(de, prim, vertexCount);
	/* The provoking vertex is the first here: the indices are turned round, before lines are expanded. */
	if (flatShaded)
		index_provoking_last_to_first(prim, inds, vertexCount);

	applySampler = texture_cache_apply_dirty(&e->textures->base, true, &texture);
	/* (a clear takes no scissor: only with buffered rendering, as on Vulkan) */
	action = draw_engine_transform(de, prim, vertexCount, &inds, e->framebuffers->useBufferedRendering, false, &result);
	if (action == SW_DRAW_INDEXED)
	{
		uint64_t vbAddress = 0, ibAddress = 0;
		const size_t vbSize = (size_t)result.drawVertexCount * sizeof(TransformedVertex);
		const size_t ibSize = sizeof(u16) * result.drawIndexCount;

		void *vertices, *indices;
		if (applySampler)
		{
			texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, result.pixelMapped);
			take_texture(e);
			if (gstate_c.dstSquared)
				gstate_c_dirty(DIRTY_BLEND_STATE);
		}
		if (!apply_pipeline(e, prim, false, result.setStencil, result.stencilValue))
			return false;
		bind_draw(e, result.pixelMapped);

		vertices = pd3d12_push(device, vbSize, 16, &vbAddress);
		indices = pd3d12_push(device, ibSize, 16, &ibAddress);
		if (vertices && indices)
		{
			memcpy(vertices, result.drawBuffer, vbSize);
			memcpy(indices, inds, ibSize);
			pd3d12_bind_vertices(device, vbAddress, vbSize);
			pd3d12_bind_indices(device, ibAddress, ibSize);
			pd3d12_draw_indexed(device, result.drawIndexCount, 0, 0);
		}
		if (recordMotion)
			record_motion(e, false, result.drawBuffer, sizeof(TransformedVertex), result.drawVertexCount, inds, result.drawIndexCount);
	}
	else if (action == SW_CLEAR)
		clear_target(e, &result);
	return true;
}

static void flush(draw_engine_t *de)
{
	d3d12_draw_engine_t *e = (d3d12_draw_engine_t *)de;

	bool recordMotion, flatShaded, drawn;
	if (!de->numDrawVerts)
		return;

	if (e->motionPass)
	{
		const VirtualFramebuffer *vfb = e->framebuffers->currentRenderVfb;

		if (tu_begin_draw(vfb ? vfb->fb_address : 0, vfb && (vfb->usageFlags & FB_USAGE_DISPLAYED_FRAMEBUFFER) != 0, vfb ? vfb->renderScaleFactor : 0))
			gstate_c_dirty(DIRTY_FRAMEBUFFER_DIM);
	}
	/* Kept for the temporal upscaler's motion vectors: read back from memory of our own. */
	recordMotion = e->motionPass && tu_recording() && !gstate_is_mode_clear();
	/* Direct3D's flat color is the first vertex's and the PSP's the last: a flat
	 * shaded draw is always indexed, and its indices are turned round. */
	flatShaded = !PD3D12_PROVOKING_LAST && gstate_shade_mode() == GE_SHADE_FLAT;

	if (draw_engine_choose_transform(de, de->prevPrim, false))
		drawn = flush_hardware(e, de->prevPrim, recordMotion, flatShaded);
	else
		drawn = flush_software(e, recordMotion, flatShaded);
	if (!drawn)
	{
		drop_draw(de);
		return;
	}
	draw_engine_drawn(de);
	fbm_color_updated(e->framebuffers, gstate_c.skipDrawReason);
}

static void motion_vectors(draw_engine_t *de, DrawFramebuffer *fbo, const struct tu_frame *frame)
{
	d3d12_draw_engine_t *e = (d3d12_draw_engine_t *)de;

	if (!e->motionPass || !fbo)
		return;
#ifndef HAVE_DEKO3D
	pd3d12_motion_draw(e->device, e->motionPass, (pd3d12_texture_t *)(uintptr_t)draw_native_of(e->draw, DRAW_NATIVE_BACKBUFFER_DEPTH_TEX, fbo), frame);
#endif
	/* The pass leaves what was bound as it found it; what this keeps of the list is looked at again. */
	gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
	e->lastPipeline = NULL;
}

static const draw_engine_ops_t ops = { flush, NULL, NULL, NULL, device_lost, device_restore, motion_vectors };

void d3d12_draw_engine_init(d3d12_draw_engine_t *e, DrawContext *draw)
{
	e->base.ops = &ops;
	draw_engine_init(&e->base);
	e->base.decoderOptions.expand8BitNormalsToFloat = false;
	e->draw = draw;
	e->lastPrim = GE_PRIM_INVALID;
	init_device_objects(e);
}

void d3d12_draw_engine_free(d3d12_draw_engine_t *e)
{
	destroy_device_objects(e);
	draw_engine_free(&e->base);
}
