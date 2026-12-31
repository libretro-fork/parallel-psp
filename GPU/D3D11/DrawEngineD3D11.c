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

#include "GPU/D3D11/GPU_D3D11.h"

#include "Common/LogOnce.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/GPUState.h"

static const D3D11_PRIMITIVE_TOPOLOGY topologies[8] = {
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, /* Points are expanded to triangles. */
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, /* Lines are expanded to triangles too. */
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, /* Lines are expanded to triangles too. */
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, /* Fans not supported */
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST, /* Rectangles are expanded to triangles. */
	D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED
};

enum
{
	VERTEX_PUSH_SIZE = 1024 * 1024 * 16,
	INDEX_PUSH_SIZE = 1024 * 1024 * 4,
	/* The wide stores of a decoder may go past the last vertex. */
	VERTEX_SLACK = 16
};

/* In place of the format of decoded vertices */
#define TRANSFORMED_FORMAT 0xFFFFFFFFu

typedef struct layout_key
{
	u64 shader;
	u32 format;
	u32 unused;
} layout_key_t;

static const D3D11_INPUT_ELEMENT_DESC transformed_elements[] = {
	{ "POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(TransformedVertex, pos), D3D11_INPUT_PER_VERTEX_DATA, 0 },
	{ "TEXCOORD", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(TransformedVertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0 },
	{ "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(TransformedVertex, color0_32), D3D11_INPUT_PER_VERTEX_DATA, 0 },
	{ "COLOR", 1, DXGI_FORMAT_R8G8B8A8_UNORM, 0, offsetof(TransformedVertex, color1_32), D3D11_INPUT_PER_VERTEX_DATA, 0 },
	{ "NORMAL", 0, DXGI_FORMAT_R32_FLOAT, 0, offsetof(TransformedVertex, fog), D3D11_INPUT_PER_VERTEX_DATA, 0 }
};

static const DXGI_FORMAT component_formats[] = {
	DXGI_FORMAT_UNKNOWN, /* DEC_NONE */
	DXGI_FORMAT_R32_FLOAT, /* DEC_FLOAT_1 */
	DXGI_FORMAT_R32G32_FLOAT, /* DEC_FLOAT_2 */
	DXGI_FORMAT_R32G32B32_FLOAT, /* DEC_FLOAT_3 */
	DXGI_FORMAT_R32G32B32A32_FLOAT, /* DEC_FLOAT_4 */
	DXGI_FORMAT_R8G8B8A8_SNORM, /* DEC_S8_3 */
	DXGI_FORMAT_R16G16B16A16_SNORM, /* DEC_S16_3 */
	DXGI_FORMAT_R8G8B8A8_UNORM, /* DEC_U8_1 */
	DXGI_FORMAT_R8G8B8A8_UNORM, /* DEC_U8_2 */
	DXGI_FORMAT_R8G8B8A8_UNORM, /* DEC_U8_3 */
	DXGI_FORMAT_R8G8B8A8_UNORM, /* DEC_U8_4 */
	DXGI_FORMAT_UNKNOWN, /* DEC_U16_1 */
	DXGI_FORMAT_UNKNOWN, /* DEC_U16_2 */
	DXGI_FORMAT_R16G16B16A16_UNORM, /* DEC_U16_3 */
	DXGI_FORMAT_R16G16B16A16_UNORM /* DEC_U16_4 */
};

/* ---- Buffers that are filled from start to end, again and again ---- */

static void push_create(d3d11_push_t *p, ID3D11Device *device, size_t size, UINT bind)
{
	D3D11_BUFFER_DESC desc;

	memset(&desc, 0, sizeof(desc));
	desc.BindFlags = bind;
	desc.ByteWidth = (UINT)size;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	desc.Usage = D3D11_USAGE_DYNAMIC;
	p->size = size;
	p->position = 0;
	p->discard = true;
	D3D11_CHECK(ID3D11Device_CreateBuffer(device, &desc, NULL, &p->buffer));
}

static void push_destroy(d3d11_push_t *p)
{
	if (p->buffer)
		ID3D11Buffer_Release(p->buffer);
	p->buffer = NULL;
}

/* NULL if the buffer can't be mapped (after device removal, for example): skip the draw then. What was
 * pushed before may be gone after this, so each draw comes before the next push. */
static u8 *push_begin(d3d11_push_t *p, ID3D11DeviceContext *context, size_t size, UINT *offset)
{
	D3D11_MAPPED_SUBRESOURCE map;

	p->position = (p->position + 15) & ~(size_t)15;
	if (p->position + size > p->size)
	{
		p->position = 0;
		p->discard = true;
	}
	if (!p->buffer || size > p->size || FAILED(ID3D11DeviceContext_Map(context, (ID3D11Resource *)p->buffer, 0, p->discard ? D3D11_MAP_WRITE_DISCARD : D3D11_MAP_WRITE_NO_OVERWRITE, 0, &map)))
		return NULL;
	p->discard = false;
	*offset = (UINT)p->position;
	return (u8 *)map.pData + p->position;
}

/* used: of the size that was asked for */
static void push_end(d3d11_push_t *p, ID3D11DeviceContext *context, size_t used)
{
	ID3D11DeviceContext_Unmap(context, (ID3D11Resource *)p->buffer, 0);
	p->position += used;
}

static bool push(d3d11_push_t *p, ID3D11DeviceContext *context, const void *data, size_t size, UINT *offset)
{
	u8 *dest = push_begin(p, context, size, offset);

	if (!dest)
		return false;
	memcpy(dest, data, size);
	push_end(p, context, size);
	return true;
}

/* ---- The device ---- */

static void invalidate(void *user, int flags)
{
	/* In D3D, we're synchronous and state carries over so all we reset here on a new step is the viewport/scissor. */
	if (flags & INVALIDATE_RENDER_PASS_STATE)
		gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
}

static void init_device_objects(d3d11_draw_engine_t *e, DrawContext *draw)
{
	/* The restored context can be a new device, so don't keep the old pointers. */
	e->draw = draw;
	e->device = (ID3D11Device *)draw_native(draw, DRAW_NATIVE_DEVICE);
	e->context = (ID3D11DeviceContext *)draw_native(draw, DRAW_NATIVE_CONTEXT);
	e->device1 = (ID3D11Device1 *)draw_native(draw, DRAW_NATIVE_DEVICE_EX);
	push_create(&e->vertices, e->device, VERTEX_PUSH_SIZE, D3D11_BIND_VERTEX_BUFFER);
	push_create(&e->indices, e->device, INDEX_PUSH_SIZE, D3D11_BIND_INDEX_BUFFER);
}

static void release_all(key_map_t *map)
{
	void *object;
	u32 i = 0;

	while ((object = key_map_next(map, &i)))
		IUnknown_Release((IUnknown *)object);
	key_map_clear(map);
}

static void destroy_device_objects(d3d11_draw_engine_t *e)
{
	if (e->draw)
	{
		draw_set_invalidation_callback(e->draw, NULL, NULL);
		e->base.invalidationCallbackInstalled = false;
	}
	push_destroy(&e->vertices);
	push_destroy(&e->indices);
	release_all(&e->layouts);
	release_all(&e->blends);
	release_all(&e->depths);
	release_all(&e->rasters);
	e->blendState = NULL;
	e->depthState = NULL;
	e->rasterState = NULL;
}

static void device_lost(draw_engine_t *de)
{
	d3d11_draw_engine_t *e = (d3d11_draw_engine_t *)de;

	destroy_device_objects(e);
	e->draw = NULL;
	e->device = NULL;
	e->context = NULL;
	e->device1 = NULL;
}

static void device_restore(draw_engine_t *de, DrawContext *draw)
{
	init_device_objects((d3d11_draw_engine_t *)de, draw);
}

void d3d11_draw_engine_clear_layouts(d3d11_draw_engine_t *e)
{
	release_all(&e->layouts);
}

static void config_changed(draw_engine_t *de)
{
	d3d11_draw_engine_clear_layouts((d3d11_draw_engine_t *)de);
}

void d3d11_draw_engine_begin_frame(d3d11_draw_engine_t *e)
{
	if (!e->base.invalidationCallbackInstalled)
	{
		draw_set_invalidation_callback(e->draw, invalidate, e);
		e->base.invalidationCallbackInstalled = true;
	}
	e->vertices.position = 0;
	e->vertices.discard = true;
	e->indices.position = 0;
	e->indices.discard = true;
}

/* ---- Vertex formats ---- */

static void add_element(D3D11_INPUT_ELEMENT_DESC *elements, UINT *count, u8 fmt, u8 offset, const char *semantic, UINT index)
{
	D3D11_INPUT_ELEMENT_DESC *element = &elements[*count];

	if (fmt == DEC_NONE)
		return;
	memset(element, 0, sizeof(*element));
	element->AlignedByteOffset = offset;
	element->Format = component_formats[fmt];
	element->SemanticName = semantic;
	element->SemanticIndex = index;
	(*count)++;
}

/* fmt is NULL for transformed vertices. NULL if it fails: there is no drawing without one.
 * TODO: Instead of one for each vertex shader, we can reduce it to one for each type of shader
 * that reads TEXCOORD or not, etc. Not sure if worth it. */
static ID3D11InputLayout *input_layout(d3d11_draw_engine_t *e, const d3d11_vertex_shader_t *vs, const DecVtxFormat *fmt)
{
	D3D11_INPUT_ELEMENT_DESC decoded[8];
	const D3D11_INPUT_ELEMENT_DESC *elements = decoded;
	ID3D11InputLayout *layout = NULL;
	layout_key_t key;
	UINT count = 0;

	void **found;
	memset(&key, 0, sizeof(key));
	key.shader = (u64)(uintptr_t)vs;
	key.format = fmt ? fmt->id : TRANSFORMED_FORMAT;
	found = key_map_find(&e->layouts, &key);
	if (found)
		return (ID3D11InputLayout *)*found;
	if (fmt)
	{
		add_element(decoded, &count, fmt->w0fmt, fmt->w0off, "TEXCOORD", 1);
		add_element(decoded, &count, fmt->w1fmt, fmt->w1off, "TEXCOORD", 2);
		add_element(decoded, &count, fmt->uvfmt, fmt->uvoff, "TEXCOORD", 0);
		add_element(decoded, &count, fmt->c0fmt, fmt->c0off, "COLOR", 0);
		add_element(decoded, &count, fmt->c1fmt, fmt->c1off, "COLOR", 1);
		add_element(decoded, &count, fmt->nrmfmt, fmt->nrmoff, "NORMAL", 0);
		add_element(decoded, &count, DEC_FLOAT_3, fmt->posoff, "POSITION", 0);
	}
	else
	{
		elements = transformed_elements;
		count = ARRAY_SIZE(transformed_elements);
	}
	if (FAILED(ID3D11Device_CreateInputLayout(e->device, elements, count, ID3D10Blob_GetBufferPointer(vs->bytecode), ID3D10Blob_GetBufferSize(vs->bytecode), &layout)))
	{
		ERROR_LOG(LOG_G3D, "Failed to create input layout!");
		return NULL;
	}
	if (!key_map_add(&e->layouts, &key, layout))
	{
		ID3D11InputLayout_Release(layout);
		return NULL;
	}
	return layout;
}

/* ---- Drawing ---- */

static const d3d11_vertex_shader_t *apply_shaders(d3d11_draw_engine_t *e, bool hardware, bool pixelMapped)
{
	const d3d11_vertex_shader_t *vs = d3d11_shaders_apply(e->shaders, e->base.decoder->fmt_, &e->base.pipelineState, hardware, e->base.clipFlags, pixelMapped);

	if (!vs)
		WARN_LOG_N_TIMES(d3d11shaderfail, 5, LOG_G3D, "Skipping draw, shader compilation failed");
	return vs;
}

static void flush_hardware(d3d11_draw_engine_t *e, GEPrimitiveType prim)
{
	draw_engine_t *de = &e->base;
	const VertexDecoder *decoder = de->decoder;
	ID3D11DeviceContext *context = e->context;
	const d3d11_vertex_shader_t *vs;
	ID3D11InputLayout *layout;
	TextureApplyResult texture;
	const UINT stride = decoder->decFmt.stride;
	UINT vOffset = 0, iOffset = 0;
	bool useElements;
	bool pushed;
	int vertexCount, maxIndex;

	/* Decoded and generated right into the buffers, unless it is all read again here or was decoded before. */
	if (de->lastVType & GE_VTYPE_WEIGHT_MASK)
	{
		draw_engine_decode_verts(de, decoder, de->decoded);
		pushed = push(&e->vertices, context, de->decoded, (size_t)de->numDecodedVerts * stride, &vOffset);
	}
	else
	{
		const size_t size = (size_t)draw_engine_verts_to_decode(de) * stride;
		u8 *dest = push_begin(&e->vertices, context, size + VERTEX_SLACK, &vOffset);

		pushed = dest != NULL;
		if (dest)
		{
			draw_engine_decode_verts(de, decoder, dest);
			push_end(&e->vertices, context, size);
		}
	}
	if (!pushed)
		return;
	if (!de->depthRaster && !draw_engine_pure(de))
	{
		u16 *dest = (u16 *)push_begin(&e->indices, context, sizeof(u16) * draw_engine_index_bound(de), &iOffset);

		if (!dest)
			return;
		draw_engine_indices_to(de, dest, &prim, &vertexCount, &maxIndex, &useElements);
		push_end(&e->indices, context, sizeof(u16) * vertexCount);
	}
	else
	{
		draw_engine_indices(de, &prim, &vertexCount, &maxIndex, &useElements, false);
		if (useElements && !push(&e->indices, context, de->decIndex, sizeof(u16) * vertexCount, &iOffset))
			return;
	}
	gpuStats.perFrame.numVertsDrawn += vertexCount;
	draw_engine_note_alpha(de);

	if (texture_cache_apply_dirty(&e->textures->base, false, &texture))
		texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, false);
	/* After the texture because depal can launch a render pass and that wrecks the state. */
	d3d11_convert_state(e, prim);
	d3d11_set_state(e, true, e->stencilRef);

	vs = apply_shaders(e, true, false);
	layout = vs ? input_layout(e, vs, &decoder->decFmt) : NULL;
	if (!layout)
		return;
	ID3D11DeviceContext_IASetInputLayout(context, layout);
	ID3D11DeviceContext_IASetPrimitiveTopology(context, topologies[prim]);
	ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &e->vertices.buffer, &stride, &vOffset);
	if (useElements)
	{
		ID3D11DeviceContext_IASetIndexBuffer(context, e->indices.buffer, DXGI_FORMAT_R16_UINT, iOffset);
		ID3D11DeviceContext_DrawIndexed(context, vertexCount, 0, 0);
	}
	else
		ID3D11DeviceContext_Draw(context, vertexCount, 0);
	if (de->depthRaster)
		draw_engine_depth_raw(de, prim, vertexCount);
}

static void clear_target(d3d11_draw_engine_t *e, const SoftwareTransformResult *result)
{
	int mask = 0;

	if (gstate_is_clear_mode_color_mask())
		mask |= DRAW_ASPECT_COLOR;
	if (gstate_is_clear_mode_alpha_mask())
		mask |= DRAW_ASPECT_STENCIL;
	if (gstate_is_clear_mode_depth_mask())
		mask |= DRAW_ASPECT_DEPTH;
	draw_clear(e->draw, mask, result->color, result->depth, result->color >> 24);
	if (gstate_c_use(GPU_USE_CLEAR_RAM_HACK) && gstate_is_clear_mode_color_mask() && (gstate_is_clear_mode_alpha_mask() || gstate_c.framebufFormat == GE_FORMAT_565))
		fbm_clear_memory(e->framebuffers, gstate_scissor_x1(), gstate_scissor_y1(), gstate_scissor_x2() + 1, gstate_scissor_y2() + 1, result->color);
}

static void draw_transformed(d3d11_draw_engine_t *e, GEPrimitiveType prim, const SoftwareTransformResult *result, const u16 *inds)
{
	ID3D11DeviceContext *context = e->context;
	const d3d11_vertex_shader_t *vs = apply_shaders(e, false, result->pixelMapped);
	/* We really do need a vertex layout for each vertex shader (or at least check its ID bits for what inputs it uses)!
	 * Some vertex shaders ignore one of the inputs, and then the layout created from it will lack it, which will be a problem for others. */
	ID3D11InputLayout *layout = vs ? input_layout(e, vs, NULL) : NULL;
	const UINT stride = sizeof(TransformedVertex);
	UINT vOffset = 0, iOffset = 0;

	if (!layout)
		return;
	if (!push(&e->vertices, context, result->drawBuffer, (size_t)result->drawVertexCount * stride, &vOffset) || !push(&e->indices, context, inds, sizeof(u16) * result->drawIndexCount, &iOffset))
		return;
	ID3D11DeviceContext_IASetInputLayout(context, layout);
	ID3D11DeviceContext_IASetPrimitiveTopology(context, topologies[prim]);
	ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &e->vertices.buffer, &stride, &vOffset);
	ID3D11DeviceContext_IASetIndexBuffer(context, e->indices.buffer, DXGI_FORMAT_R16_UINT, iOffset);
	ID3D11DeviceContext_DrawIndexed(context, result->drawIndexCount, 0, 0);
	gpuStats.perFrame.numVertsDrawn += result->drawIndexCount;
}

static void flush_software(d3d11_draw_engine_t *e)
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

	/* We need to rotate the index buffer to simulate a different provoking vertex.
	 * We do this before line expansion etc. */
	if (gstate_shade_mode() == GE_SHADE_FLAT)
		index_provoking_last_to_first(prim, inds, vertexCount);
	/* At this point, rect and line primitives are still preserved as such. So, it's the best time to do software depth raster. */
	if (de->depthRaster)
		draw_engine_depth_decoded(de, prim, vertexCount);

	applySampler = texture_cache_apply_dirty(&e->textures->base, true, &texture);
	action = draw_engine_transform(de, prim, vertexCount, &inds, true, false, &result);
	if (applySampler)
		texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, result.pixelMapped);

	/* After the texture because depal can launch a render pass and that wrecks the state. */
	d3d11_convert_state(e, prim);
	d3d11_set_state(e, result.setStencil, result.stencilValue);
	if (action == SW_DRAW_INDEXED)
		draw_transformed(e, prim, &result, inds);
	else if (action == SW_CLEAR)
		clear_target(e, &result);
}

/* This is not done on every draw: vertices are collected until critical state changes. */
static void flush(draw_engine_t *de)
{
	d3d11_draw_engine_t *e = (d3d11_draw_engine_t *)de;

	if (!de->numDrawVerts)
		return;
	/* Always use software for flat shading to fix the provoking index. */
	if (draw_engine_choose_transform(de, de->prevPrim, gstate_shade_mode() == GE_SHADE_FLAT))
		flush_hardware(e, de->prevPrim);
	else
		flush_software(e);
	draw_engine_drawn(de);
	fbm_color_updated(e->framebuffers, gstate_c.skipDrawReason);
}

static const draw_engine_ops_t ops = { flush, NULL, NULL, config_changed, device_lost, device_restore, NULL };

void d3d11_draw_engine_init(d3d11_draw_engine_t *e, DrawContext *draw)
{
	e->base.ops = &ops;
	draw_engine_init(&e->base);
	e->base.decoderOptions.expand8BitNormalsToFloat = true;
	key_map_init(&e->layouts, sizeof(layout_key_t));
	key_map_init(&e->blends, sizeof(e->blendKey.value));
	key_map_init(&e->depths, sizeof(e->depthKey.value));
	key_map_init(&e->rasters, sizeof(e->rasterKey.value));
	init_device_objects(e, draw);
}

void d3d11_draw_engine_free(d3d11_draw_engine_t *e)
{
	destroy_device_objects(e);
	key_map_free(&e->layouts);
	key_map_free(&e->blends);
	key_map_free(&e->depths);
	key_map_free(&e->rasters);
	draw_engine_free(&e->base);
}
