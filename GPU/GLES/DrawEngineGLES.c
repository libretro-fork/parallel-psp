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

#include <stddef.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "GPU/GLES/GPU_GLES.h"

#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/LogOnce.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/GPUState.h"

static const u16 primitives[8] = {
	GL_TRIANGLES, /* Points, which are expanded to triangles. */
	GL_TRIANGLES, /* Lines and line strips, which are also expanded to triangles. */
	GL_TRIANGLES,
	GL_TRIANGLES,
	GL_TRIANGLE_STRIP,
	GL_TRIANGLE_FAN,
	GL_TRIANGLES /* Rectangles, which are expanded to triangles. */
};

/* ---- The device ---- */

/* A new render step means we need to flush any dynamic state. Really, any state that is reset in GLQueueRunner.c. */
static void invalidate(void *user, int flags)
{
	if (flags & INVALIDATE_RENDER_PASS_STATE)
		gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_DEPTHSTENCIL_STATE | DIRTY_BLEND_STATE | DIRTY_RASTER_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
}

static void init_device_objects(gl_draw_engine_t *e, DrawContext *draw)
{
	static const glr_attribute_t attributes[] = {
		{ ATTR_POSITION, 4, GL_FALSE, GL_FLOAT, offsetof(TransformedVertex, x) },
		{ ATTR_TEXCOORD, 3, GL_FALSE, GL_FLOAT, offsetof(TransformedVertex, u) },
		{ ATTR_COLOR0, 4, GL_TRUE, GL_UNSIGNED_BYTE, offsetof(TransformedVertex, color0_32) },
		{ ATTR_COLOR1, 3, GL_TRUE, GL_UNSIGNED_BYTE, offsetof(TransformedVertex, color1_32) },
		{ ATTR_NORMAL, 1, GL_FALSE, GL_FLOAT, offsetof(TransformedVertex, fog) }
	};
	int i;

	e->draw = draw;
	e->render = (gl_render_manager_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
	for (i = 0; i < GLR_FRAMES; i++)
	{
		e->vertices[i] = glr_create_push_buffer(e->render, i, GL_ARRAY_BUFFER, 2 * 1024 * 1024, 256);
		e->indices[i] = glr_create_push_buffer(e->render, i, GL_ELEMENT_ARRAY_BUFFER, 256 * 1024, 64);
	}
	e->transformed = glr_create_input_layout(attributes, ARRAY_SIZE(attributes), sizeof(TransformedVertex));
}

static void device_lost(draw_engine_t *de)
{
	gl_draw_engine_t *e = (gl_draw_engine_t *)de;
	void *layout;
	u32 at = 0;
	int i;

	if (!e->draw)
		return;
	draw_set_invalidation_callback(e->draw, NULL, NULL);
	de->invalidationCallbackInstalled = false;
	for (i = 0; i < GLR_FRAMES; i++)
	{
		glr_delete(e->render, e->vertices[i]);
		glr_delete(e->render, e->indices[i]);
		e->vertices[i] = NULL;
		e->indices[i] = NULL;
	}
	glr_delete(e->render, e->transformed);
	e->transformed = NULL;
	while ((layout = key_map_next(&e->layouts, &at)))
		glr_delete(e->render, layout);
	key_map_clear(&e->layouts);
	e->draw = NULL;
	e->render = NULL;
}

static void device_restore(draw_engine_t *de, DrawContext *draw)
{
	init_device_objects((gl_draw_engine_t *)de, draw);
}

void gl_draw_engine_begin_frame(gl_draw_engine_t *e)
{
	if (!e->base.invalidationCallbackInstalled)
	{
		draw_set_invalidation_callback(e->draw, invalidate, e);
		e->base.invalidationCallbackInstalled = true;
	}
	glr_push_begin(e->render, e->vertices[e->render->frame]);
	glr_push_begin(e->render, e->indices[e->render->frame]);
}

/* ---- Vertex formats ---- */

static const struct
{
	u16 type;
	u8 count;
	u8 normalized;
} components[] = {
	{ 0, 0, 0 }, /* DEC_NONE */
	{ GL_FLOAT, 1, GL_FALSE }, /* DEC_FLOAT_1 */
	{ GL_FLOAT, 2, GL_FALSE }, /* DEC_FLOAT_2 */
	{ GL_FLOAT, 3, GL_FALSE }, /* DEC_FLOAT_3 */
	{ GL_FLOAT, 4, GL_FALSE }, /* DEC_FLOAT_4 */
	{ GL_BYTE, 4, GL_TRUE }, /* DEC_S8_3 */
	{ GL_SHORT, 4, GL_TRUE }, /* DEC_S16_3 */
	{ GL_UNSIGNED_BYTE, 1, GL_TRUE }, /* DEC_U8_1 */
	{ GL_UNSIGNED_BYTE, 2, GL_TRUE }, /* DEC_U8_2 */
	{ GL_UNSIGNED_BYTE, 3, GL_TRUE }, /* DEC_U8_3 */
	{ GL_UNSIGNED_BYTE, 4, GL_TRUE }, /* DEC_U8_4 */
	{ GL_UNSIGNED_SHORT, 1, GL_TRUE }, /* DEC_U16_1 */
	{ GL_UNSIGNED_SHORT, 2, GL_TRUE }, /* DEC_U16_2 */
	{ GL_UNSIGNED_SHORT, 3, GL_TRUE }, /* DEC_U16_3 */
	{ GL_UNSIGNED_SHORT, 4, GL_TRUE } /* DEC_U16_4 */
};

static void add_attribute(glr_attribute_t *attributes, int *count, int location, int format, int offset)
{
	glr_attribute_t *a = &attributes[*count];

	if (format == DEC_NONE)
		return;
	a->location = (u8)location;
	a->count = components[format].count;
	a->normalized = components[format].normalized;
	a->type = components[format].type;
	a->offset = offset;
	(*count)++;
}

/* NULL if there is no memory */
static const glr_input_layout_t *input_layout(gl_draw_engine_t *e, const DecVtxFormat *fmt)
{
	const u32 key = fmt->id;
	glr_attribute_t attributes[GLR_ATTRIBUTES];
	glr_input_layout_t *layout;
	int count = 0;

	void **found = key_map_find(&e->layouts, &key);

	if (found)
		return (const glr_input_layout_t *)*found;
	add_attribute(attributes, &count, ATTR_W1, fmt->w0fmt, fmt->w0off);
	add_attribute(attributes, &count, ATTR_W2, fmt->w1fmt, fmt->w1off);
	add_attribute(attributes, &count, ATTR_TEXCOORD, fmt->uvfmt, fmt->uvoff);
	add_attribute(attributes, &count, ATTR_COLOR0, fmt->c0fmt, fmt->c0off);
	add_attribute(attributes, &count, ATTR_COLOR1, fmt->c1fmt, fmt->c1off);
	add_attribute(attributes, &count, ATTR_NORMAL, fmt->nrmfmt, fmt->nrmoff);
	add_attribute(attributes, &count, ATTR_POSITION, DEC_FLOAT_3, fmt->posoff);
	layout = glr_create_input_layout(attributes, count, fmt->stride);
	if (layout && !key_map_add(&e->layouts, &key, layout))
	{
		glr_delete(e->render, layout);
		return NULL;
	}
	return layout;
}

/* ---- Drawing ---- */

typedef struct pushed
{
	u32 offset;
	const glr_buffer_t *buffer;
} pushed_t;

static bool push(glr_push_buffer_t *p, const void *data, size_t size, u32 alignment, pushed_t *at)
{
	u8 *dest = glr_push(p, (u32)size, alignment, &at->buffer, &at->offset);

	if (dest)
		memcpy(dest, data, size);
	return dest != NULL;
}

static void flush_hardware(gl_draw_engine_t *e, const gl_stage_t *vs)
{
	draw_engine_t *de = &e->base;
	const VertexDecoder *decoder = de->decoder;
	const u32 stride = decoder->decFmt.stride;
	const glr_input_layout_t *layout = input_layout(e, &decoder->decFmt);
	glr_push_buffer_t *vertices = e->vertices[e->render->frame];
	glr_push_buffer_t *indices = e->indices[e->render->frame];
	GEPrimitiveType prim = de->prevPrim;
	TextureApplyResult texture;
	bool useElements;

	pushed_t v, i;
	int vertexCount, maxIndex;

	if (!layout)
		return;
	/* Decoded and generated right into the memory they are uploaded from, unless they were decoded before for skinning, or
	 * the depth raster reads the indices again. */
	if (de->lastVType & GE_VTYPE_WEIGHT_MASK)
	{
		draw_engine_decode_verts(de, decoder, de->decoded);
		if (!push(vertices, de->decoded, (size_t)de->numDecodedVerts * stride, 4, &v))
			return;
	}
	else
	{
		u8 *dest = glr_push(vertices, draw_engine_verts_to_decode(de) * stride, 4, &v.buffer, &v.offset);

		if (!dest)
			return;
		draw_engine_decode_verts(de, decoder, dest);
	}
	if (!de->depthRaster && !draw_engine_pure(de))
	{
		u16 *dest = (u16 *)glr_push(indices, sizeof(u16) * draw_engine_index_bound(de), 2, &i.buffer, &i.offset);

		if (!dest)
			return;
		draw_engine_indices_to(de, dest, &prim, &vertexCount, &maxIndex, &useElements);
		glr_push_rewind(indices, i.offset + sizeof(u16) * vertexCount);
	}
	else
	{
		draw_engine_indices(de, &prim, &vertexCount, &maxIndex, &useElements, false);
		if (useElements && !push(indices, de->decIndex, sizeof(u16) * vertexCount, 2, &i))
			return;
	}
	gpuStats.perFrame.numVertsDrawn += vertexCount;
	draw_engine_note_alpha(de);

	if (texture_cache_apply_dirty(&e->textures->base, false, &texture))
	{
		texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, false);
		/* That may have started a render pass, which made them dirty before it was bound. */
		gstate_c_clean(DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
	}
	/* After the texture because depal can launch a render pass and that wrecks the state. */
	gl_apply_state(e, prim);
	gl_apply_state_late(e, false, 0);

	/* Without a program, drawing would use whatever was bound before. */
	if (!gl_shaders_apply_fragment(e->shaders, vs, &de->pipelineState, de->clipFlags, false))
		return;
	if (useElements)
		glr_draw_indexed(e->render, layout, v.buffer, v.offset, i.buffer, i.offset, primitives[prim], vertexCount, maxIndex - 1);
	else
		glr_draw(e->render, layout, v.buffer, v.offset, primitives[prim], vertexCount);
	if (de->depthRaster)
		draw_engine_depth_raw(de, prim, vertexCount);
}

static void draw_transformed(gl_draw_engine_t *e, GEPrimitiveType prim, const SoftwareTransformResult *result, const u16 *inds)
{
	pushed_t v, i;

	if (!e->transformed || !push(e->vertices[e->render->frame], result->drawBuffer, result->drawVertexCount * sizeof(TransformedVertex), 4, &v))
		return;
	if (!push(e->indices[e->render->frame], inds, sizeof(u16) * result->drawIndexCount, 2, &i))
		return;
	glr_draw_indexed(e->render, e->transformed, v.buffer, v.offset, i.buffer, i.offset, primitives[prim], result->drawIndexCount, result->drawVertexCount - 1);
	gpuStats.perFrame.numVertsDrawn += result->drawIndexCount;
}

static void clear_target(gl_draw_engine_t *e, const SoftwareTransformResult *result)
{
	const bool color = gstate_is_clear_mode_color_mask();
	const bool alpha = gstate_is_clear_mode_alpha_mask();
	glr_rect_t scissor;
	int target = 0;

	if (color || alpha)
		target |= GL_COLOR_BUFFER_BIT;
	if (alpha)
		target |= GL_STENCIL_BUFFER_BIT;
	if (gstate_is_clear_mode_depth_mask())
		target |= GL_DEPTH_BUFFER_BIT;
	scissor.x = e->viewport.scissorX;
	scissor.y = e->viewport.scissorY;
	scissor.w = e->viewport.scissorW;
	scissor.h = e->viewport.scissorH;
	/* Without the color mask, we will clear RGB when clearing stencil, which breaks games. */
	glr_clear(e->render, result->color, result->depth, (u8)(result->color >> 24), target, (color ? 7 : 0) | (alpha ? 8 : 0), &scissor);

	if (gstate_c_use(GPU_USE_CLEAR_RAM_HACK) && color && (alpha || gstate_c.framebufFormat == GE_FORMAT_565))
		fbm_clear_memory(e->framebuffers, gstate_scissor_x1(), gstate_scissor_y1(), gstate_scissor_x2() + 1, gstate_scissor_y2() + 1, result->color);
	gstate_c_dirty(DIRTY_BLEND_STATE); /* Make sure the color mask gets re-applied. */
}

static void flush_software(gl_draw_engine_t *e, const gl_stage_t *vs)
{
	draw_engine_t *de = &e->base;
	const GEPrimitiveType prim = index_gen_prim(de->drawInds[0].prim);
	TextureApplyResult texture;
	SoftwareTransformResult result;
	SoftwareTransformAction action;
	u16 *inds = de->decIndex;
	int vertexCount;
	bool applySampler;

	draw_engine_decode_verts(de, de->decoder, de->decoded);
	vertexCount = draw_engine_decode_inds(de);
	draw_engine_note_alpha(de);

	/* TODO: Split up into multiple draw calls for GLES 2.0 where you can't guarantee support for more than 0x10000 verts. */
	if (gl_extensions.IsGLES && !gl_extensions.GLES3 && vertexCount > 0x10000 / 3)
	{
		WARN_LOG_ONCE(manyVerts, LOG_G3D, "Truncating vertex count from %d to %d", vertexCount, 0x10000 / 3);
		vertexCount = 0x10000 / 3;
	}
	/* At this point, rect and line primitives are still preserved as such. So, it's the best time to do software depth raster. */
	if (de->depthRaster)
		draw_engine_depth_decoded(de, prim, vertexCount);

	applySampler = texture_cache_apply_dirty(&e->textures->base, true, &texture);
	/* Clear in OpenGL respects scissor rects, so we'll use it. */
	action = draw_engine_transform(de, prim, vertexCount, &inds, gl_extensions.gpuVendor != GPU_VENDOR_IMGTEC, true, &result);
	if (applySampler)
	{
		texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, result.pixelMapped);
		if (gstate_c.dstSquared)
			gstate_c_dirty(DIRTY_BLEND_STATE);
	}

	/* After the texture because depal can launch a render pass and that wrecks the state. */
	gl_apply_state(e, prim);
	gl_apply_state_late(e, result.setStencil, result.stencilValue);
	if (!gl_shaders_apply_fragment(e->shaders, vs, &de->pipelineState, de->clipFlags, result.pixelMapped))
		return;
	if (action == SW_DRAW_INDEXED)
		draw_transformed(e, prim, &result, inds);
	else if (action == SW_CLEAR)
		clear_target(e, &result);
}

static void flush(draw_engine_t *de)
{
	gl_draw_engine_t *e = (gl_draw_engine_t *)de;

	if (!de->numDrawVerts)
		return;
	/* Something went badly wrong if there is none. Try to survive by simply skipping the draw, though. */
	if (glr_in_render_pass(e->render))
	{
		const bool hardware = draw_engine_choose_transform(de, de->prevPrim, false);
		const gl_stage_t *vs = gl_shaders_apply_vertex(e->shaders, hardware, de->decoder->fmt_, de->clipFlags);

		if (!vs)
			WARN_LOG_N_TIMES(novshader, 5, LOG_G3D, "Skipping draw, no vertex shader");
		else if (vs->hardware) /* It may have fallen back. */
			flush_hardware(e, vs);
		else
			flush_software(e, vs);
	}
	draw_engine_drawn(de);
	fbm_color_updated(e->framebuffers, gstate_c.skipDrawReason);
}

static const draw_engine_ops_t ops = { flush, NULL, NULL, NULL, device_lost, device_restore, NULL };

void gl_draw_engine_init(gl_draw_engine_t *e, DrawContext *draw)
{
	e->base.ops = &ops;
	draw_engine_init(&e->base);
	e->base.decoderOptions.expand8BitNormalsToFloat = false;
	key_map_init(&e->layouts, sizeof(u32));
	init_device_objects(e, draw);
}

void gl_draw_engine_free(gl_draw_engine_t *e)
{
	device_lost(&e->base);
	key_map_free(&e->layouts);
	draw_engine_free(&e->base);
}
