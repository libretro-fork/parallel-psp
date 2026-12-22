/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The temporal upscaler's motion vector pass on Direct3D 12: see
 * psp_d3d12_motion.h. C89. */

#include <stdlib.h>
#include <string.h>

#include "GPU/D3D12/psp_d3d12_motion.h"
#include "GPU/D3D12/psp_d3d12_motion_shaders.h"

#define MOTION_SETS            32
#define MOTION_FORMAT_VECTORS  34   /* DXGI_FORMAT_R16G16_FLOAT */
#define MOTION_FORMAT_DEPTH    45   /* DXGI_FORMAT_D24_UNORM_S8_UINT */
#define MOTION_FORMAT_POSITION 2    /* DXGI_FORMAT_R32G32B32A32_FLOAT */
/* D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE */
#define MOTION_STATE_READ      0xc0
#define MOTION_CONSTANTS       256  /* a constant buffer is read in blocks of this */
#define MOTION_VERTEX          (8 * sizeof(float))

/* The root parameters, where thin3d's layout has the same kinds. */
#define MOTION_PARAM_MATRICES  0    /* motion.vert's push constants: register 0 of space 30 */
#define MOTION_PARAM_DEPTH     1    /* depth_copy.frag's texture */

struct pd3d12_motion
{
	pd3d12_layout_t *layout;
	/* clamped or clipped, the depth test, the culling, list or strip */
	pd3d12_pipeline_t *pipelines[2][TU_DEPTH_COUNT][TU_CULL_COUNT][2];
	pd3d12_pipeline_t *depth_copy;
	pd3d12_texture_t *vectors[MOTION_SETS];
	pd3d12_texture_t *depth[MOTION_SETS];
	unsigned width, height;
};

static bool motion_pipelines(pd3d12_t *d, pd3d12_motion_t *m)
{
	/* D3D12_COMPARISON_FUNC: always, less or equal, greater or equal */
	static const uint8_t compares[TU_DEPTH_COUNT] = { 8, 4, 7 };
	/* D3D12_CULL_MODE */
	static const uint8_t culls[TU_CULL_COUNT] = { 1, 2, 3 };
	/* D3D_PRIMITIVE_TOPOLOGY: there are no fans */
	static const uint8_t topologies[2] = { 4, 5 };
	pd3d12_attribute_t attributes[2];
	pd3d12_pipeline_desc_t desc;
	unsigned clamp, depth, cull, topology;
	memset(attributes, 0, sizeof(attributes));
	/* where each vertex is, and where it was */
	attributes[0].location = 0;
	attributes[0].offset = 0;
	attributes[0].format = MOTION_FORMAT_POSITION;
	attributes[1].location = 1;
	attributes[1].offset = 4 * sizeof(float);
	attributes[1].format = MOTION_FORMAT_POSITION;
	memset(&desc, 0, sizeof(desc));
	desc.layout = m->layout;
	desc.vs = pd3d12_motion_vs;
	desc.vs_size = sizeof(pd3d12_motion_vs);
	desc.ps = pd3d12_motion_ps;
	desc.ps_size = sizeof(pd3d12_motion_ps);
	desc.attributes = attributes;
	desc.attribute_count = 2;
	desc.stride = MOTION_VERTEX;
	desc.color_format = MOTION_FORMAT_VECTORS;
	desc.targets = PD3D12_TARGET_COLOR_DEPTH;
	desc.spec_param = PD3D12_PARAMS_MAX;
	desc.write_mask = 3;
	/* as the game's pipeline states have it */
	desc.front_ccw = 1;
	for (clamp = 0; clamp < 2; clamp++)
		for (depth = 0; depth < TU_DEPTH_COUNT; depth++)
			for (cull = 0; cull < TU_CULL_COUNT; cull++)
				for (topology = 0; topology < 2; topology++)
				{
					desc.topology = topologies[topology];
					desc.depth_test = depth != TU_DEPTH_ALWAYS;
					desc.depth_func = compares[depth];
					desc.cull = culls[cull];
					desc.depth_clip = !clamp;
					m->pipelines[clamp][depth][cull][topology] = pd3d12_pipeline_create(d, &desc);
					if (m->pipelines[clamp][depth][cull][topology] == NULL)
						return false;
				}
	/* the depth of every pixel, written as it is read */
	desc.vs = pd3d12_depth_copy_vs;
	desc.vs_size = sizeof(pd3d12_depth_copy_vs);
	desc.ps = pd3d12_depth_copy_ps;
	desc.ps_size = sizeof(pd3d12_depth_copy_ps);
	desc.attribute_count = 1;
	desc.stride = 4 * sizeof(float);
	desc.topology = 4;
	desc.write_mask = 0;
	desc.depth_test = 1;
	desc.depth_write = 1;
	desc.depth_func = 8;
	desc.cull = 1;
	desc.depth_clip = 1;
	m->depth_copy = pd3d12_pipeline_create(d, &desc);
	return m->depth_copy != NULL;
}

pd3d12_motion_t *pd3d12_motion_create(pd3d12_t *d)
{
	static const pd3d12_binding_t bindings[2] = {
		{ PD3D12_BIND_CONSTANTS, 0, 30, PD3D12_STAGE_VERTEX },
		{ PD3D12_BIND_TEXTURE, 1, 0, PD3D12_STAGE_PIXEL }
	};
	pd3d12_motion_t *m;
	if (d == NULL || !(pd3d12_format_support(d, MOTION_FORMAT_VECTORS) & PD3D12_FMT_RENDER_TARGET))
		return NULL;
	m = (pd3d12_motion_t *)calloc(1, sizeof(*m));
	if (m == NULL)
		return NULL;
	m->layout = pd3d12_layout_create(d, bindings, 2);
	if (m->layout == NULL || !motion_pipelines(d, m))
	{
		pd3d12_motion_destroy(d, m);
		return NULL;
	}
	return m;
}

/* What was handed over goes once the frames that may still read it have gone by. */
static void motion_sets_retire(pd3d12_t *d, pd3d12_motion_t *m)
{
	unsigned i;
	for (i = 0; i < MOTION_SETS; i++)
	{
		pd3d12_texture_retire(d, m->vectors[i]);
		pd3d12_texture_retire(d, m->depth[i]);
		m->vectors[i] = NULL;
		m->depth[i] = NULL;
	}
	m->width = m->height = 0;
}

void pd3d12_motion_destroy(pd3d12_t *d, pd3d12_motion_t *m)
{
	unsigned clamp, depth, cull, topology;
	if (m == NULL)
		return;
	motion_sets_retire(d, m);
	for (clamp = 0; clamp < 2; clamp++)
		for (depth = 0; depth < TU_DEPTH_COUNT; depth++)
			for (cull = 0; cull < TU_CULL_COUNT; cull++)
				for (topology = 0; topology < 2; topology++)
					pd3d12_pipeline_release(d, m->pipelines[clamp][depth][cull][topology]);
	pd3d12_pipeline_release(d, m->depth_copy);
	pd3d12_layout_release(d, m->layout);
	free(m);
}

/* The pair of this frame's sync index, as large as the picture: a pair for
 * every index the frontend may ask for is made when the size is new. */
static bool motion_set(pd3d12_t *d, pd3d12_motion_t *m, unsigned width, unsigned height, unsigned *index)
{
	pd3d12_texture_desc_t desc;
	unsigned mask, i;
	if (width != m->width || height != m->height)
	{
		motion_sets_retire(d, m);
		m->width = width;
		m->height = height;
	}
	*index = pd3d12_frame_index(d, &mask);
	if (*index >= MOTION_SETS)
		return false;
	for (i = 0; i < MOTION_SETS; i++)
	{
		if (!(mask & (1u << i)) || m->vectors[i] != NULL)
			continue;
		memset(&desc, 0, sizeof(desc));
		desc.width = width;
		desc.height = height;
		desc.format = MOTION_FORMAT_VECTORS;
		desc.flags = PD3D12_TEX_RENDER_TARGET;
		m->vectors[i] = pd3d12_texture_create(d, &desc);
		desc.format = MOTION_FORMAT_DEPTH;
		desc.flags = PD3D12_TEX_DEPTH;
		m->depth[i] = m->vectors[i] != NULL ? pd3d12_texture_create(d, &desc) : NULL;
		if (m->depth[i] == NULL)
		{
			pd3d12_texture_release(d, m->vectors[i]);
			m->vectors[i] = NULL;
		}
	}
	return m->vectors[*index] != NULL;
}

/* One triangle over the target, each pixel the depth of its place in the source. */
static void motion_depth_draw(pd3d12_t *d, pd3d12_motion_t *m, pd3d12_texture_t *source, const tu_frame_t *frame)
{
	uint64_t address = 0;
	float *v = (float *)pd3d12_push(d, 12 * sizeof(float), 16, &address);
	if (v == NULL)
		return;
	v[0] = -1.0f; v[1] = -1.0f;
	v[4] = 3.0f;  v[5] = -1.0f;
	v[8] = -1.0f; v[9] = 3.0f;
	v[2] = v[6] = v[10] = (float)frame->src_x;
	v[3] = v[7] = v[11] = (float)frame->src_y;
	pd3d12_bind_pipeline(d, m->depth_copy);
	pd3d12_bind_texture(d, MOTION_PARAM_DEPTH, source);
	pd3d12_bind_vertices(d, address, 12 * sizeof(float));
	pd3d12_draw(d, 3, 0);
	pd3d12_bind_texture(d, MOTION_PARAM_DEPTH, NULL);
}

static void motion_draws(pd3d12_t *d, pd3d12_motion_t *m, const tu_frame_t *frame)
{
	const size_t vertex_bytes = (size_t)frame->num_vertices * MOTION_VERTEX;
	const size_t index_bytes = (size_t)frame->num_indices * sizeof(uint16_t);
	uint64_t vertices_at = 0, indices_at = 0, constants_at = 0;
	float *vertices = (float *)pd3d12_push(d, vertex_bytes, 16, &vertices_at);
	uint8_t *constants = (uint8_t *)pd3d12_push(d, (size_t)frame->num_draws * MOTION_CONSTANTS, MOTION_CONSTANTS, &constants_at);
	uint32_t i;
	if (vertices == NULL || constants == NULL)
		return;
	/* one stream: where a vertex is, then where it was */
	for (i = 0; i < frame->num_vertices; i++)
	{
		memcpy(&vertices[(size_t)i * 8], &frame->positions[(size_t)i * 4], 4 * sizeof(float));
		memcpy(&vertices[(size_t)i * 8 + 4], &frame->prev_positions[(size_t)i * 4], 4 * sizeof(float));
	}
	pd3d12_bind_vertices(d, vertices_at, vertex_bytes);
	if (index_bytes != 0)
	{
		void *indices = pd3d12_push(d, index_bytes, 16, &indices_at);
		if (indices == NULL)
			return;
		memcpy(indices, frame->indices, index_bytes);
		pd3d12_bind_indices(d, indices_at, index_bytes);
	}
	for (i = 0; i < frame->num_draws; i++)
	{
		const tu_draw_t *draw = &frame->draws[i];
		if (draw->depth >= TU_DEPTH_COUNT || draw->cull >= TU_CULL_COUNT || draw->topology > TU_TRIANGLE_STRIP)
			continue;
		/* both matrices, as they lie in the draw */
		memcpy(constants + (size_t)i * MOTION_CONSTANTS, draw->cur, 32 * sizeof(float));
		pd3d12_bind_pipeline(d, m->pipelines[draw->clamp ? 1 : 0][draw->depth][draw->cull][draw->topology]);
		pd3d12_bind_constants(d, MOTION_PARAM_MATRICES, constants_at + (uint64_t)i * MOTION_CONSTANTS);
		pd3d12_set_viewport(d, draw->viewport[0], draw->viewport[1], draw->viewport[2], draw->viewport[3], 0.0f, 1.0f);
		pd3d12_set_scissor(d, draw->scissor[0], draw->scissor[1], draw->scissor[2], draw->scissor[3]);
		if (draw->index_count != 0)
			pd3d12_draw_indexed(d, draw->index_count, draw->first_index, (int)draw->first_vertex);
		else
			pd3d12_draw(d, draw->vertex_count, draw->first_vertex);
	}
}

bool pd3d12_motion_draw(pd3d12_t *d, pd3d12_motion_t *m, pd3d12_texture_t *source_depth, const tu_frame_t *frame)
{
	static const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	struct retro_hw_upscaler_image vectors, depth;
	pd3d12_bound_t bound;
	unsigned source_width, source_height, index;
	bool copied;
	if (m == NULL || source_depth == NULL || frame->width <= 0 || frame->height <= 0 || frame->src_x < 0 || frame->src_y < 0)
		return false;
	pd3d12_texture_size(source_depth, &source_width, &source_height);
	if ((unsigned)(frame->src_x + frame->width) > source_width || (unsigned)(frame->src_y + frame->height) > source_height)
		return false;
	if (!motion_set(d, m, (unsigned)frame->width, (unsigned)frame->height, &index))
		return false;

	pd3d12_bound_save(d, &bound);
	/* The depth the frame left. Direct3D 12 copies a depth texture whole or not at all. */
	copied = frame->src_x == 0 && frame->src_y == 0 && (unsigned)frame->width == source_width
			&& (unsigned)frame->height == source_height
			&& pd3d12_texture_copy(d, m->depth[index], 0, 0, source_depth, 0, 0, source_width, source_height);
	pd3d12_bind_target(d, m->vectors[index], m->depth[index],
			PD3D12_CLEAR_COLOR | (copied ? 0 : PD3D12_CLEAR_DEPTH | PD3D12_CLEAR_STENCIL), zero, 0.0f, 0);
	if (!copied)
		motion_depth_draw(d, m, source_depth, frame);
	if (frame->num_draws != 0 && frame->num_vertices != 0)
		motion_draws(d, m, frame);

	memset(&vectors, 0, sizeof(vectors));
	memset(&depth, 0, sizeof(depth));
	vectors.image = (uint64_t)(size_t)pd3d12_texture_resource(d, m->vectors[index], MOTION_STATE_READ);
	vectors.format = MOTION_FORMAT_VECTORS;
	vectors.state = MOTION_STATE_READ;
	vectors.width = (unsigned)frame->width;
	vectors.height = (unsigned)frame->height;
	depth.image = (uint64_t)(size_t)pd3d12_texture_resource(d, m->depth[index], MOTION_STATE_READ);
	depth.format = MOTION_FORMAT_DEPTH;
	depth.state = MOTION_STATE_READ;
	depth.width = (unsigned)frame->width;
	depth.height = (unsigned)frame->height;
	pd3d12_bound_restore(d, &bound);
	tu_submit(&vectors, &depth, frame);
	return true;
}
