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

#include "GPU/Directx9/GPU_DX9.h"

#include "Common/GPU/D3D9/D3D9StateCache.h"
#include "Common/LogC.h"
#include "GPU/Common/SoftwareTransformCommon.h"
#include "GPU/GPUState.h"

enum
{
	VERTEX_BUFFER_SIZE = 4 * 1024 * 1024,
	INDEX_BUFFER_SIZE = 512 * 1024,
	/* The wide stores of a decoder may go past the last vertex. */
	VERTEX_SLACK = 16
};

static const D3DPRIMITIVETYPE primitives[8] = {
	D3DPT_TRIANGLELIST, /* Points, which are expanded to triangles. */
	D3DPT_TRIANGLELIST, /* Lines and line strips, which are also expanded to triangles. */
	D3DPT_TRIANGLELIST,
	D3DPT_TRIANGLELIST,
	D3DPT_TRIANGLESTRIP,
	D3DPT_TRIANGLEFAN,
	D3DPT_TRIANGLELIST, /* Rectangles, which are expanded to triangles. */
	D3DPT_TRIANGLELIST
};

static const D3DVERTEXELEMENT9 transformed_elements[] = {
	{ 0, offsetof(TransformedVertex, pos), D3DDECLTYPE_FLOAT4, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_POSITION, 0 },
	{ 0, offsetof(TransformedVertex, uv), D3DDECLTYPE_FLOAT3, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_TEXCOORD, 0 },
	{ 0, offsetof(TransformedVertex, color0_32), D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 0 },
	{ 0, offsetof(TransformedVertex, color1_32), D3DDECLTYPE_UBYTE4N, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_COLOR, 1 },
	{ 0, offsetof(TransformedVertex, fog), D3DDECLTYPE_FLOAT1, D3DDECLMETHOD_DEFAULT, D3DDECLUSAGE_NORMAL, 0 },
	D3DDECL_END()
};

static const BYTE component_types[] = {
	0, /* DEC_NONE */
	D3DDECLTYPE_FLOAT1, /* DEC_FLOAT_1 */
	D3DDECLTYPE_FLOAT2, /* DEC_FLOAT_2 */
	D3DDECLTYPE_FLOAT3, /* DEC_FLOAT_3 */
	D3DDECLTYPE_FLOAT4, /* DEC_FLOAT_4 */
	0, /* DEC_S8_3 */
	D3DDECLTYPE_SHORT4N, /* DEC_S16_3 */
	D3DDECLTYPE_UBYTE4N, /* DEC_U8_1 */
	D3DDECLTYPE_UBYTE4N, /* DEC_U8_2 */
	D3DDECLTYPE_UBYTE4N, /* DEC_U8_3 */
	D3DDECLTYPE_UBYTE4N, /* DEC_U8_4 */
	0, /* DEC_U16_1 */
	0, /* DEC_U16_2 */
	D3DDECLTYPE_USHORT4N, /* DEC_U16_3 */
	D3DDECLTYPE_USHORT4N /* DEC_U16_4 */
};

static int primitive_count(D3DPRIMITIVETYPE prim, int vertices)
{
	return prim == D3DPT_TRIANGLELIST ? vertices / 3 : vertices - 2;
}

/* ---- The device ---- */

/* The types a device of shader model 2 may lack, as ones every device has: blue and red change places
 * in the first, and the second isn't normalized. The vertex shader makes up for either. */
static BYTE supported_type(const d3d9_draw_engine_t *e, BYTE type)
{
	if (type == D3DDECLTYPE_UBYTE4N && !(e->declTypes & D3DDTCAPS_UBYTE4N))
		return D3DDECLTYPE_D3DCOLOR;
	if (type == D3DDECLTYPE_SHORT4N && !(e->declTypes & D3DDTCAPS_SHORT4N))
		return D3DDECLTYPE_SHORT4;
	return type;
}

/* In D3D, we're synchronous and state carries over so all we reset here on a new step is the viewport/scissor. */
static void invalidate(void *user, int flags)
{
	d3d9_draw_engine_t *e = (d3d9_draw_engine_t *)user;

	if (flags & INVALIDATE_COMMAND_BUFFER_STATE)
	{
		/* D3D9 constant registers and render state are shared with thin3d draws. */
		gstate_c_dirty(DIRTY_ALL_UNIFORMS | DIRTY_ALL_RENDER_STATE | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
		if (e->textures)
			d3d9_textures_forget_last(e->textures);
	}
	if (flags & INVALIDATE_RENDER_PASS_STATE)
		gstate_c_dirty(DIRTY_VIEWPORTSCISSOR_STATE | DIRTY_TEXTURE_IMAGE | DIRTY_TEXTURE_PARAMS);
}

static void init_device_objects(d3d9_draw_engine_t *e, DrawContext *draw)
{
	D3DVERTEXELEMENT9 elements[ARRAY_SIZE(transformed_elements)];
	D3DCAPS9 caps;
	size_t i;

	memset(&caps, 0, sizeof(caps));
	e->draw = draw;
	e->device = (IDirect3DDevice9 *)draw_native(draw, DRAW_NATIVE_DEVICE);
	IDirect3DDevice9_GetDeviceCaps(e->device, &caps);
	e->declTypes = caps.DeclTypes;

	memcpy(elements, transformed_elements, sizeof(elements));
	for (i = 0; i < ARRAY_SIZE(elements); i++)
		elements[i].Type = supported_type(e, elements[i].Type);
	IDirect3DDevice9_CreateVertexDeclaration(e->device, elements, &e->transformedDeclaration);
	draw_set_invalidation_callback(draw, invalidate, e);
}

static void destroy_device_objects(d3d9_draw_engine_t *e)
{
	void *declaration;
	u32 i = 0;

	if (e->vertices)
		IDirect3DVertexBuffer9_Release(e->vertices);
	if (e->indices)
		IDirect3DIndexBuffer9_Release(e->indices);
	if (e->transformedDeclaration)
		IDirect3DVertexDeclaration9_Release(e->transformedDeclaration);
	e->vertices = NULL;
	e->indices = NULL;
	e->transformedDeclaration = NULL;
	e->vertexOffset = e->indexOffset = e->vertexCapacity = e->indexCapacity = 0;
	while ((declaration = key_map_next(&e->declarations, &i)))
		IDirect3DVertexDeclaration9_Release((IDirect3DVertexDeclaration9 *)declaration);
	key_map_clear(&e->declarations);
	if (e->draw)
		draw_set_invalidation_callback(e->draw, NULL, NULL);
}

static void device_lost(draw_engine_t *de)
{
	d3d9_draw_engine_t *e = (d3d9_draw_engine_t *)de;

	destroy_device_objects(e);
	e->draw = NULL;
	e->device = NULL;
}

static void device_restore(draw_engine_t *de, DrawContext *draw)
{
	init_device_objects((d3d9_draw_engine_t *)de, draw);
}

/* ---- Vertex formats ---- */

static void add_element(const d3d9_draw_engine_t *e, D3DVERTEXELEMENT9 *elements, int *count, u8 fmt, u8 offset, BYTE usage, BYTE index)
{
	D3DVERTEXELEMENT9 *element = &elements[*count];

	if (fmt == DEC_NONE)
		return;
	memset(element, 0, sizeof(*element));
	element->Offset = offset;
	element->Type = supported_type(e, component_types[fmt]);
	element->Usage = usage;
	element->UsageIndex = index;
	(*count)++;
}

static const D3DVERTEXELEMENT9 end_element = D3DDECL_END();

static IDirect3DVertexDeclaration9 *vertex_declaration(d3d9_draw_engine_t *e, const VertexDecoder *decoder)
{
	const DecVtxFormat *fmt = &decoder->decFmt;
	IDirect3DVertexDeclaration9 *declaration;
	D3DVERTEXELEMENT9 elements[8];
	int count;

	void **found = key_map_find(&e->declarations, &decoder->fmt_);
	declaration = NULL;
	count = 0;
	if (found)
		return (IDirect3DVertexDeclaration9 *)*found;
	add_element(e, elements, &count, fmt->w0fmt, fmt->w0off, D3DDECLUSAGE_TEXCOORD, 1);
	add_element(e, elements, &count, fmt->w1fmt, fmt->w1off, D3DDECLUSAGE_TEXCOORD, 2);
	add_element(e, elements, &count, fmt->uvfmt, fmt->uvoff, D3DDECLUSAGE_TEXCOORD, 0);
	add_element(e, elements, &count, fmt->c0fmt, fmt->c0off, D3DDECLUSAGE_COLOR, 0);
	add_element(e, elements, &count, fmt->c1fmt, fmt->c1off, D3DDECLUSAGE_COLOR, 1);
	add_element(e, elements, &count, fmt->nrmfmt, fmt->nrmoff, D3DDECLUSAGE_NORMAL, 0);
	add_element(e, elements, &count, DEC_FLOAT_3, fmt->posoff, D3DDECLUSAGE_POSITION, 0);
	elements[count] = end_element;
	if (FAILED(IDirect3DDevice9_CreateVertexDeclaration(e->device, elements, &declaration)))
	{
		ERROR_LOG(LOG_G3D, "Failed to create vertex declaration!");
		declaration = NULL;
	}
	if (!key_map_add(&e->declarations, &decoder->fmt_, declaration) && declaration)
	{
		IDirect3DVertexDeclaration9_Release(declaration);
		return NULL;
	}
	return declaration;
}

/* ---- Buffers that are filled from start to end, again and again ---- */

/* Each of these returns NULL if there is none: skip the draw then. What was pushed before may be gone
 * after it, so each draw comes before the next. first is what to draw from. */
static void *lock_vertices(d3d9_draw_engine_t *e, unsigned size, unsigned stride, unsigned *first)
{
	void *dest = NULL;

	if (size > e->vertexCapacity)
	{
		if (e->vertices)
			IDirect3DVertexBuffer9_Release(e->vertices);
		e->vertices = NULL;
		e->vertexOffset = 0;
		e->vertexCapacity = MAX(size, VERTEX_BUFFER_SIZE);
		if (FAILED(IDirect3DDevice9_CreateVertexBuffer(e->device, e->vertexCapacity, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, 0, D3DPOOL_DEFAULT, &e->vertices, NULL)))
		{
			e->vertexCapacity = 0;
			return NULL;
		}
	}
	/* At a whole vertex, to be drawn from there: not every device takes a stream with an offset. */
	*first = (e->vertexOffset + stride - 1) / stride;
	e->vertexOffset = *first * stride;
	if (e->vertexOffset + size > e->vertexCapacity)
	{
		e->vertexOffset = 0;
		*first = 0;
	}
	if (!e->vertices || FAILED(IDirect3DVertexBuffer9_Lock(e->vertices, e->vertexOffset, size, &dest, e->vertexOffset ? D3DLOCK_NOOVERWRITE : D3DLOCK_DISCARD)))
		return NULL;
	return dest;
}

static void unlock_vertices(d3d9_draw_engine_t *e, unsigned used)
{
	IDirect3DVertexBuffer9_Unlock(e->vertices);
	e->vertexOffset += used;
}

static u16 *lock_indices(d3d9_draw_engine_t *e, unsigned count, unsigned *first)
{
	const unsigned size = count * sizeof(u16);
	void *dest = NULL;

	if (size > e->indexCapacity)
	{
		if (e->indices)
			IDirect3DIndexBuffer9_Release(e->indices);
		e->indices = NULL;
		e->indexOffset = 0;
		e->indexCapacity = MAX(size, INDEX_BUFFER_SIZE);
		if (FAILED(IDirect3DDevice9_CreateIndexBuffer(e->device, e->indexCapacity, D3DUSAGE_DYNAMIC | D3DUSAGE_WRITEONLY, D3DFMT_INDEX16, D3DPOOL_DEFAULT, &e->indices, NULL)))
		{
			e->indexCapacity = 0;
			return NULL;
		}
	}
	if (e->indexOffset + size > e->indexCapacity)
		e->indexOffset = 0;
	*first = e->indexOffset / sizeof(u16);
	if (!e->indices || FAILED(IDirect3DIndexBuffer9_Lock(e->indices, e->indexOffset, size, &dest, e->indexOffset ? D3DLOCK_NOOVERWRITE : D3DLOCK_DISCARD)))
		return NULL;
	return (u16 *)dest;
}

static void unlock_indices(d3d9_draw_engine_t *e, unsigned used)
{
	IDirect3DIndexBuffer9_Unlock(e->indices);
	e->indexOffset += used * sizeof(u16);
}

static bool push_vertices(d3d9_draw_engine_t *e, const void *data, unsigned count, unsigned stride, unsigned *first)
{
	void *dest = lock_vertices(e, count * stride, stride, first);

	if (!dest)
		return false;
	memcpy(dest, data, count * stride);
	unlock_vertices(e, count * stride);
	return true;
}

static bool push_indices(d3d9_draw_engine_t *e, const u16 *data, unsigned count, unsigned *first)
{
	u16 *dest = lock_indices(e, count, first);

	if (!dest)
		return false;
	memcpy(dest, data, count * sizeof(u16));
	unlock_indices(e, count);
	return true;
}

/* ---- Drawing ---- */

static void draw_buffers(d3d9_draw_engine_t *e, IDirect3DVertexDeclaration9 *declaration, D3DPRIMITIVETYPE prim, unsigned stride, unsigned firstVertex, int vertices, bool indexed, unsigned firstIndex, int count)
{
	const int primitives = primitive_count(prim, count);

	if (primitives <= 0)
		return;
	IDirect3DDevice9_SetVertexDeclaration(e->device, declaration);
	IDirect3DDevice9_SetStreamSource(e->device, 0, e->vertices, 0, stride);
	if (indexed)
	{
		IDirect3DDevice9_SetIndices(e->device, e->indices);
		IDirect3DDevice9_DrawIndexedPrimitive(e->device, prim, firstVertex, 0, vertices, firstIndex, primitives);
	}
	else
		IDirect3DDevice9_DrawPrimitive(e->device, prim, firstVertex, primitives);
}

static void flush_hardware(d3d9_draw_engine_t *e, GEPrimitiveType prim)
{
	draw_engine_t *de = &e->base;
	const VertexDecoder *decoder = de->decoder;
	const unsigned stride = decoder->decFmt.stride;
	IDirect3DVertexDeclaration9 *declaration;
	TextureApplyResult texture;
	unsigned firstVertex = 0, firstIndex = 0;
	bool useElements;
	bool pushed;
	int vertexCount, maxIndex;

	/* Decoded and generated right into the buffers, unless it is all read again here or was decoded before. */
	if (de->lastVType & GE_VTYPE_WEIGHT_MASK)
	{
		draw_engine_decode_verts(de, decoder, de->decoded);
		pushed = push_vertices(e, de->decoded, de->numDecodedVerts, stride, &firstVertex);
	}
	else
	{
		const unsigned size = draw_engine_verts_to_decode(de) * stride;
		u8 *dest = (u8 *)lock_vertices(e, size + VERTEX_SLACK, stride, &firstVertex);

		pushed = dest != NULL;
		if (dest)
		{
			draw_engine_decode_verts(de, decoder, dest);
			unlock_vertices(e, size);
		}
	}
	if (!pushed)
		return;
	if (!de->depthRaster && !draw_engine_pure(de))
	{
		u16 *dest = lock_indices(e, draw_engine_index_bound(de), &firstIndex);

		if (!dest)
			return;
		draw_engine_indices_to(de, dest, &prim, &vertexCount, &maxIndex, &useElements);
		unlock_indices(e, vertexCount);
	}
	else
	{
		draw_engine_indices(de, &prim, &vertexCount, &maxIndex, &useElements, false);
		if (useElements && !push_indices(e, de->decIndex, vertexCount, &firstIndex))
			return;
	}
	gpuStats.perFrame.numVertsDrawn += vertexCount;
	draw_engine_note_alpha(de);

	if (texture_cache_apply_dirty(&e->textures->base, false, &texture))
		texture_cache_apply_sampler(&e->textures->base, &texture, (de->clipFlags & CLIP_INFO_FLAT_Z) != 0, false);
	/* After the texture because depal can launch a render pass and that wrecks the state. */
	d3d9_apply_state(e, prim);
	if (!d3d9_shaders_apply(e->shaders, decoder->fmt_, &de->pipelineState, true, de->clipFlags, false))
		return;
	declaration = vertex_declaration(e, decoder);
	if (!declaration)
		return;
	draw_buffers(e, declaration, primitives[prim], stride, firstVertex, useElements ? maxIndex + 1 : vertexCount, useElements, firstIndex, vertexCount);
	if (de->depthRaster)
		draw_engine_depth_raw(de, prim, vertexCount);
}

static void clear_target(d3d9_draw_engine_t *e, const SoftwareTransformResult *result)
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

static void draw_transformed(d3d9_draw_engine_t *e, GEPrimitiveType prim, const SoftwareTransformResult *result, const u16 *inds)
{
	const unsigned stride = sizeof(TransformedVertex);
	unsigned firstVertex = 0, firstIndex = 0;

	if (!d3d9_shaders_apply(e->shaders, e->base.decoder->fmt_, &e->base.pipelineState, false, e->base.clipFlags, result->pixelMapped))
		return;
	gpuStats.perFrame.numVertsDrawn += result->drawIndexCount;
	if (!result->drawVertexCount || !result->drawIndexCount)
		return;
	if (push_vertices(e, result->drawBuffer, result->drawVertexCount, stride, &firstVertex) && push_indices(e, inds, result->drawIndexCount, &firstIndex))
		draw_buffers(e, e->transformedDeclaration, primitives[prim], stride, firstVertex, result->drawVertexCount, true, firstIndex, result->drawIndexCount);
}

static void flush_software(d3d9_draw_engine_t *e)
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
	d3d9_apply_state(e, prim);
	if (result.setStencil)
		dxstate_render(D3DRS_STENCILREF, result.stencilValue);
	if (action == SW_DRAW_INDEXED)
		draw_transformed(e, prim, &result, inds);
	else if (action == SW_CLEAR)
		clear_target(e, &result);
}

/* This is not done on every draw: vertices are collected until critical state changes. */
static void flush(draw_engine_t *de)
{
	d3d9_draw_engine_t *e = (d3d9_draw_engine_t *)de;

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

static const draw_engine_ops_t ops = { flush, NULL, NULL, NULL, device_lost, device_restore, NULL };

void d3d9_draw_engine_init(d3d9_draw_engine_t *e, DrawContext *draw)
{
	e->base.ops = &ops;
	draw_engine_init(&e->base);
	e->base.decoderOptions.expand8BitNormalsToFloat = true;
	key_map_init(&e->declarations, sizeof(u32));
	init_device_objects(e, draw);
}

void d3d9_draw_engine_free(d3d9_draw_engine_t *e)
{
	destroy_device_objects(e);
	key_map_free(&e->declarations);
	draw_engine_free(&e->base);
}
