/* Copyright (c) 2015- PPSSPP Project.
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

#include "GPU/Vulkan/GPU_Vulkan.h"

#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/GPUState.h"

/* ---- The device ---- */

static VkSampler create_sampler(const VulkanContext *vulkan, VkFilter filter)
{
	VkSamplerCreateInfo info;
	VkSampler sampler;

	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	info.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	info.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	info.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	info.magFilter = filter;
	info.minFilter = filter;
	info.maxLod = VK_LOD_CLAMP_NONE; /* recommended by best practices, has no effect since we don't use mipmaps. */
	return vkCreateSampler(vulkan->device, &info, NULL, &sampler) == VK_SUCCESS ? sampler : VK_NULL_HANDLE;
}

static void init_device_objects(vk_draw_engine_t *e, DrawContext *draw)
{
	static const vk_binding_t bindings[] = {
		VK_BINDING_IMAGE_SAMPLER,
		VK_BINDING_IMAGE_SAMPLER,
		VK_BINDING_IMAGE_SAMPLER,
		VK_BINDING_DYNAMIC_UNIFORMS_ALL,
		VK_BINDING_DYNAMIC_UNIFORMS_VERTEX
	};

	e->draw = draw;
	e->vulkan = (VulkanContext *)(uintptr_t)draw_native(draw, DRAW_NATIVE_CONTEXT);
	e->render = (vk_render_manager_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
	e->push = (vk_push_pool_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_PUSH_POOL);
	e->layout = vkr_create_layout(e->render, bindings, sizeof(bindings) / sizeof(bindings[0]), "drawengine_layout");
	vk_push_init(&e->vertices, e->vulkan, "pushVertex", 4 * 1024 * 1024, 256, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT);
	vk_push_init(&e->indices, e->vulkan, "pushIndex", 512 * 1024, 64, VK_BUFFER_USAGE_INDEX_BUFFER_BIT);
	e->linear = create_sampler(e->vulkan, VK_FILTER_LINEAR);
	e->nearest = create_sampler(e->vulkan, VK_FILTER_NEAREST);

	if (tu_has_interface())
	{
		e->motion = vk_motion_create(e->vulkan);
		if (!e->motion)
			WARN_LOG(LOG_G3D, "The temporal upscaler's motion vectors cannot be drawn on this device");
		tu_set_supported(e->motion != NULL);
	}
}

static void unbind_all(vk_draw_engine_t *e)
{
	e->uniforms.buffer = VK_NULL_HANDLE;
	e->lights.buffer = VK_NULL_HANDLE;
	e->dirty = DIRTY_BASE_UNIFORMS | DIRTY_LIGHT_UNIFORMS;
	e->view = VK_NULL_HANDLE;
	e->sampler = VK_NULL_HANDLE;
	e->palette = VK_NULL_HANDLE;
	e->secondary = VK_NULL_HANDLE;
	e->pipeline = NULL;
	gstate_c_dirty(DIRTY_TEXTURE_IMAGE);
}

static void device_lost(draw_engine_t *de)
{
	vk_draw_engine_t *e = (vk_draw_engine_t *)de;

	if (!e->draw)
		return;
	draw_set_invalidation_callback(e->draw, NULL, NULL);
	de->invalidationCallbackInstalled = false;
	tu_set_supported(false);
	vk_motion_destroy(e->motion);
	e->motion = NULL;
	vk_push_free(&e->vertices);
	vk_push_free(&e->indices);
	vulkan_delete_sampler(e->vulkan, &e->nearest);
	vulkan_delete_sampler(e->vulkan, &e->linear);
	if (e->layout)
		vkr_delete_layout(e->layout);
	e->layout = NULL;
	unbind_all(e);
	e->push = NULL;
	e->draw = NULL;
	e->render = NULL;
	e->vulkan = NULL;
}

static void device_restore(draw_engine_t *de, DrawContext *draw)
{
	init_device_objects((vk_draw_engine_t *)de, draw);
}

/* Everything that is set apart from the pipelines has to be recorded again in a new render pass. */
static void invalidate(void *user, int flags)
{
	if (flags & INVALIDATE_RENDER_PASS_STATE)
	{
		gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
		((vk_draw_engine_t *)user)->pipeline = NULL;
	}
}

void vk_draw_engine_begin_frame(vk_draw_engine_t *e)
{
	if (!e->base.invalidationCallbackInstalled)
	{
		draw_set_invalidation_callback(e->draw, invalidate, e);
		e->base.invalidationCallbackInstalled = true;
	}
	/* (thin3d has begun its own) */
	vk_push_begin_frame(&e->vertices);
	vk_push_begin_frame(&e->indices);
	/* These will be re-bound if needed, let's not let old bindings linger around too long. */
	unbind_all(e);
}

void vk_draw_engine_set_palette(vk_draw_engine_t *e, VkImageView palette, bool smooth)
{
	if (e->palette == palette)
		return;
	e->palette = palette;
	e->smooth_palette = smooth;
	gstate_c_dirty(DIRTY_FRAGMENTSHADER_STATE);
}

/* ---- Drawing ---- */

typedef struct pushed
{
	VkBuffer buffer;
	u32 offset;
} pushed_t;

static bool push(vk_push_pool_t *p, const void *data, size_t size, pushed_t *at)
{
	at->offset = vk_push(p, data, (u32)size, 4, &at->buffer);
	return at->buffer != VK_NULL_HANDLE;
}

static void take_texture(vk_draw_engine_t *e)
{
	e->view = e->textures->view;
	e->sampler = e->textures->sampler;
	if (!e->view)
		e->view = (VkImageView)draw_native(e->draw, gstate_c.textureIsArray ? DRAW_NATIVE_NULL_IMAGEVIEW_ARRAY : DRAW_NATIVE_NULL_IMAGEVIEW);
	if (!e->sampler)
		e->sampler = e->nearest;
}

/* The pipeline of the state and the shaders. False if the draw has to be skipped */
static bool apply_pipeline(vk_draw_engine_t *e, GEPrimitiveType prim, bool hardware, bool setStencil, u8 stencilValue)
{
	draw_engine_t *de = &e->base;
	const bool state = prim != e->prim || gstate_c_is_dirty(DIRTY_BLEND_STATE | DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_RASTER_STATE | DIRTY_DEPTHSTENCIL_STATE);

	if (!e->pipeline || state || gstate_c_is_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE))
	{
		const vkr_pipeline_t *last;
		vkr_pipeline_t *pipeline;
		VShaderID vs;
		FShaderID fs;

		if (state)
			vk_convert_state(e, prim);
		vk_shaders_ids(e->shaders, de->decoder->fmt_, &de->pipelineState, hardware, de->clipFlags, &vs, &fs);
		pipeline = vk_pipeline(e->pipelines, e->shaders, e->layout, &e->key, hardware ? &de->decoder->decFmt : NULL, vs, fs, e->framebuffers->msaaLevel);
		if (!pipeline)
			return false;
		vk_bind_blend_texture(e); /* This might cause copies, so it comes before the pipeline is bound. */
		if (!vkr_bind_pipeline(e->render, pipeline))
			return false;
		last = e->pipeline;
		if (last && last != pipeline && !(last->desc.uses & pipeline->desc.uses & VKR_USES_BLEND_COLOR))
			gstate_c_dirty(DIRTY_BLEND_STATE);
		e->pipeline = pipeline;
		vk_apply_state_late(e, setStencil, stencilValue);
		gstate_c_clean(DIRTY_BLEND_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_RASTER_STATE | DIRTY_VIEWPORTSCISSOR_STATE);
		gstate_c_dirty(de->dirtyRequiresRecheck);
		de->dirtyRequiresRecheck = 0;
	}
	e->prim = prim;
	return true;
}

static bool push_block(vk_draw_engine_t *e, vk_block_t *block, u64 flag, const void *data, u32 size)
{
	if (!(e->dirty & flag) && block->buffer)
		return true;
	block->offset = vk_push(e->push, data, size, (u32)e->vulkan->props.limits.minUniformBufferOffsetAlignment, &block->buffer);
	e->dirty &= ~flag;
	return block->buffer != VK_NULL_HANDLE;
}

static void set_image(vkr_descriptor_t *d, VkImageView view, VkSampler sampler)
{
	d->image.view = view;
	d->image.sampler = sampler;
}

static void set_block(vkr_descriptor_t *d, const vk_block_t *block, u32 size)
{
	d->buffer.buffer = block->buffer;
	d->buffer.range = size;
	d->buffer.offset = 0;
}

/* indices may be NULL. */
static void draw(vk_draw_engine_t *e, bool pixelMapped, const pushed_t *vertices, const pushed_t *indices, int count)
{
	const vk_uniforms_t *uniforms = e->shaders->uniforms;
	vkr_descriptor_t *d;
	u32 offsets[2];
	u32 set;

	e->dirty |= vk_update_uniforms(e->shaders, pixelMapped);
	if (!push_block(e, &e->uniforms, DIRTY_BASE_UNIFORMS, &uniforms->base, sizeof(uniforms->base)))
		return;
	if (!push_block(e, &e->lights, DIRTY_LIGHT_UNIFORMS, &uniforms->lights, sizeof(uniforms->lights)))
		return;

	d = vkr_push_descriptors(e->render, &set);
	set_image(&d[0], e->view, e->sampler);
	set_image(&d[1], e->secondary, e->nearest);
	set_image(&d[2], e->palette, e->palette && e->smooth_palette ? e->linear : e->nearest);
	set_block(&d[3], &e->uniforms, sizeof(uniforms->base));
	set_block(&d[4], &e->lights, sizeof(uniforms->lights));
	offsets[0] = e->uniforms.offset;
	offsets[1] = e->lights.offset;
	if (indices)
		vkr_draw(e->render, set, 2, offsets, vertices->buffer, vertices->offset, indices->buffer, indices->offset, count);
	else
		vkr_draw(e->render, set, 2, offsets, vertices->buffer, vertices->offset, VK_NULL_HANDLE, 0, count);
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

/* What the motion vector pass draws this draw with: its place among the frame's, the state that decides which of its pixels
 * are seen, and what takes it to the screen. */
static void record_motion(const vk_draw_engine_t *e, bool hardware, const void *positions, u32 stride, u32 vertexCount, const u16 *inds, u32 indexCount)
{
	const vk_raster_key_t *key = &e->key;
	tu_draw_desc_t desc;
	uint64_t signature;
	int i;

	/* A draw that writes depth is a surface, blended or not (games leave blending on). Without depth, blended over what is
	 * behind it or leaving nothing, it has none. */
	if (!key->depthWriteEnable && (key->blendEnable || key->colorWriteMask == 0))
		return;
	memset(&desc, 0, sizeof(desc));
	desc.topology = key->topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP ? TU_TRIANGLE_STRIP : key->topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN ? TU_TRIANGLE_FAN :
																																					  TU_TRIANGLE_LIST;
	if (!key->depthTestEnable)
		desc.depth = TU_DEPTH_ALWAYS;
	else
	{
		switch (key->depthCompareOp)
		{
		case VK_COMPARE_OP_ALWAYS:
			desc.depth = TU_DEPTH_ALWAYS;
			break;
		case VK_COMPARE_OP_LESS:
		case VK_COMPARE_OP_LESS_OR_EQUAL:
			desc.depth = TU_DEPTH_LEQUAL;
			break;
		case VK_COMPARE_OP_GREATER:
		case VK_COMPARE_OP_GREATER_OR_EQUAL:
			desc.depth = TU_DEPTH_GEQUAL;
			break;
		/* A second pass over what is there, or nothing at all. */
		default:
			return;
		}
	}
	desc.cull = key->cullMode == VK_CULL_MODE_FRONT_BIT ? TU_CULL_FRONT : key->cullMode == VK_CULL_MODE_BACK_BIT ? TU_CULL_BACK :
																												   TU_CULL_NONE;
	desc.clamp = key->depthClampEnable;
	desc.positions = positions;
	desc.stride = stride;
	desc.vertex_count = vertexCount;
	desc.has_w = !hardware;
	desc.indices = inds;
	desc.index_count = indexCount;
	if (hardware)
		screen_matrix(desc.to_screen);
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
	desc.viewport[0] = e->viewport.x;
	desc.viewport[1] = e->viewport.y;
	desc.viewport[2] = e->viewport.width;
	desc.viewport[3] = e->viewport.height;
	for (i = 0; i < 4; i++)
		desc.scissor[i] = e->scissor[i];

	signature = tu_hash_init();
	signature = tu_hash(signature, e->base.decoder->fmt_);
	signature = tu_hash(signature, (u32)key->topology | (hardware ? 0x100 : 0) | (gstate_is_mode_through() ? 0x200 : 0));
	signature = tu_hash(signature, vertexCount);
	signature = tu_hash(signature, indexCount);
	signature = tu_hash(signature, gstate_is_texture_map_enabled() ? gstate_texture_address(0) : 0);
	desc.signature = signature;
	tu_record(&desc);
}

/* Both of these return false if the draw has to be skipped. */
static bool flush_hardware(vk_draw_engine_t *e, GEPrimitiveType prim, bool recordMotion)
{
	draw_engine_t *de = &e->base;
	const VertexDecoder *decoder = de->decoder;
	const DecVtxFormat *format = &decoder->decFmt;
	/* The indices are generated into the memory they are drawn from, unless they are read again here (the motion vectors,
	 * the depth raster). */
	const bool inPlace = !recordMotion && !de->depthRaster && !draw_engine_pure(de);
	TextureApplyResult texture;
	bool useElements;

	pushed_t v, i;
	int vertexCount, maxIndex;

	/* Vertices are decoded into theirs too, unless they were before for skinning, or are read again. */
	if ((de->lastVType & GE_VTYPE_WEIGHT_MASK) || recordMotion)
	{
		draw_engine_decode_verts(de, decoder, de->decoded);
		if (!push(&e->vertices, de->decoded, (size_t)de->numDecodedVerts * format->stride, &v))
			return false;
	}
	else
	{
		u8 *dest = vk_push_alloc(&e->vertices, draw_engine_verts_to_decode(de) * format->stride, 4, &v.buffer, &v.offset);

		if (!dest)
			return false;
		draw_engine_decode_verts(de, decoder, dest);
	}

	if (inPlace)
	{
		u16 *dest = (u16 *)vk_push_alloc(&e->indices, sizeof(u16) * draw_engine_index_bound(de), 4, &i.buffer, &i.offset);

		if (!dest)
			return false;
		draw_engine_indices_to(de, dest, &prim, &vertexCount, &maxIndex, &useElements);
	}
	else
		draw_engine_indices(de, &prim, &vertexCount, &maxIndex, &useElements, false);
	gpuStats.perFrame.numVertsDrawn += vertexCount;
	draw_engine_note_alpha(de);

	if (texture_cache_apply_dirty(&e->textures->base, false, &texture))
	{
		texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, false);
		take_texture(e);
	}
	if (!apply_pipeline(e, prim, true, false, 0))
		return false;
	if (useElements && !inPlace && !push(&e->indices, de->decIndex, sizeof(u16) * vertexCount, &i))
		return false;
	draw(e, false, &v, useElements ? &i : NULL, vertexCount);

	if (recordMotion)
		record_motion(e, true, de->decoded + format->posoff, format->stride, useElements ? de->numDecodedVerts : vertexCount, useElements ? de->decIndex : NULL, useElements ? vertexCount : 0);
	if (de->depthRaster)
		draw_engine_depth_raw(de, prim, vertexCount);
	return true;
}

static void clear_target(vk_draw_engine_t *e, const SoftwareTransformResult *result)
{
	const bool color = gstate_is_clear_mode_color_mask();
	const bool alpha = gstate_is_clear_mode_alpha_mask(); /* and stencil */
	int mask = 0;

	/* If separate masking of color and alpha is needed, it is a draw instead. */
	if (color || alpha)
		mask |= DRAW_ASPECT_COLOR;
	if (gstate_is_clear_mode_depth_mask())
		mask |= DRAW_ASPECT_DEPTH;
	if (alpha)
		mask |= DRAW_ASPECT_STENCIL;
	/* Since the alpha channel and the stencil channel are shared on the PSP, both are cleared to the same value. */
	draw_clear(e->draw, mask, result->color, result->depth, result->color >> 24);
	if (gstate_c_use(GPU_USE_CLEAR_RAM_HACK) && color && (alpha || gstate_frame_buf_format() == GE_FORMAT_565))
		fbm_clear_memory(e->framebuffers, gstate_scissor_x1(), gstate_scissor_y1(), gstate_scissor_x2() + 1, gstate_scissor_y2() + 1, result->color);
}

static bool flush_software(vk_draw_engine_t *e, bool recordMotion)
{
	draw_engine_t *de = &e->base;
	const GEPrimitiveType prim = index_gen_prim(de->drawInds[0].prim);
	TextureApplyResult texture;
	SoftwareTransformResult result;
	SoftwareTransformAction action;
	u16 *inds = de->decIndex;
	bool applySampler;
	int vertexCount;

	pushed_t v, i;

	gpuStats.perFrame.numSoftTransformedDraws++;
	draw_engine_decode_verts(de, de->decoder, de->decoded);
	vertexCount = draw_engine_decode_inds(de);
	draw_engine_note_alpha(de);
	gpuStats.perFrame.numVertsDrawn += vertexCount;

	/* From here on, it is always an indexed triangle/line/point/rectangle list, no strips/fans. So, it's the best time to do
	 * software depth raster. */
	if (de->depthRaster)
		draw_engine_depth_decoded(de, prim, vertexCount);
	/* If we can't have the hardware do it, we need to rotate the index buffer to simulate a different provoking vertex. We do
	 * this before line expansion etc. */
	if (gstate_shade_mode() == GE_SHADE_FLAT && !e->vulkan->provoking_last)
		index_provoking_last_to_first(prim, inds, vertexCount);

	applySampler = texture_cache_apply_dirty(&e->textures->base, true, &texture);
	/* Vulkan clears do not respect scissor rects, so without buffered rendering it has to be a draw. */
	action = draw_engine_transform(de, prim, vertexCount, &inds, e->framebuffers->useBufferedRendering, false, &result);
	if (action == SW_CLEAR)
		clear_target(e, &result);
	if (action != SW_DRAW_INDEXED)
		return true;

	if (applySampler)
	{
		texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, result.pixelMapped);
		take_texture(e);
		if (gstate_c.dstSquared)
			gstate_c_dirty(DIRTY_BLEND_STATE);
	}
	if (!apply_pipeline(e, prim, false, result.setStencil, result.stencilValue))
		return false;
	if (!push(&e->vertices, result.drawBuffer, result.drawVertexCount * sizeof(TransformedVertex), &v) || !push(&e->indices, inds, sizeof(u16) * result.drawIndexCount, &i))
		return false;
	draw(e, result.pixelMapped, &v, &i, result.drawIndexCount);
	if (recordMotion)
		record_motion(e, false, result.drawBuffer, sizeof(TransformedVertex), result.drawVertexCount, inds, result.drawIndexCount);
	return true;
}

static void flush(draw_engine_t *de)
{
	vk_draw_engine_t *e = (vk_draw_engine_t *)de;

	bool recordMotion, software, drawn;

	if (!de->numDrawVerts)
		return;
	if (e->motion)
	{
		const VirtualFramebuffer *vfb = e->framebuffers->currentRenderVfb;

		if (tu_begin_draw(vfb ? vfb->fb_address : 0, vfb && (vfb->usageFlags & FB_USAGE_DISPLAYED_FRAMEBUFFER) != 0, vfb ? vfb->renderScaleFactor : 0))
			gstate_c_dirty(DIRTY_FRAMEBUFFER_DIM);
	}
	/* Kept for the temporal upscaler's motion vectors: read back from memory of our own. */
	recordMotion = e->motion && tu_recording() && !gstate_is_mode_clear();

	/* Always use software for flat shading to fix the provoking index, if the device can't have the last vertex for it. */
	software = gstate_shade_mode() == GE_SHADE_FLAT && !e->vulkan->provoking_last;
	if (draw_engine_choose_transform(de, de->prevPrim, software))
		drawn = flush_hardware(e, de->prevPrim, recordMotion);
	else
		drawn = flush_software(e, recordMotion);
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
	vk_draw_engine_t *e = (vk_draw_engine_t *)de;

	if (e->motion && fbo)
		vk_motion_add(e->motion, e->render, (vkr_framebuffer_t *)(uintptr_t)draw_native_of(e->draw, DRAW_NATIVE_FRAMEBUFFER, fbo), frame, &e->vertices, &e->indices);
}

static const draw_engine_ops_t ops = { flush, NULL, NULL, NULL, device_lost, device_restore, motion_vectors };

void vk_draw_engine_init(vk_draw_engine_t *e, DrawContext *draw)
{
	e->base.ops = &ops;
	draw_engine_init(&e->base);
	e->base.decoderOptions.expand8BitNormalsToFloat = false;
	e->prim = GE_PRIM_INVALID;
	init_device_objects(e, draw);
}

void vk_draw_engine_free(vk_draw_engine_t *e)
{
	device_lost(&e->base);
	draw_engine_free(&e->base);
}
