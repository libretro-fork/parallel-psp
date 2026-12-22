/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <stdlib.h>
#include <string.h>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "GPU/D3D12/psp_d3d12_game.h"

#define GAME_CACHE_MAGIC   0x43503231u /* "12PC" */
#define GAME_CACHE_VERSION 1u
#define GAME_CACHE_MAX     65536u
#define GAME_FORMAT_RGBA8  28          /* DXGI_FORMAT_R8G8B8A8_UNORM */

typedef struct game_cache_header
{
	uint32_t magic;
	uint32_t version;
	uint32_t bank_crc;
	uint32_t bank_count;
	uint32_t key_size;
	uint32_t count;
} game_cache_header_t;

pd3d12_layout_t *pd3d12_game_layout(pd3d12_t *d)
{
	/* Vulkan's set 0 (DrawEngineVulkan.h): combined image samplers at bindings 0
	 * to 2, the uniform blocks at 3 and 4. The bank's specialization words are
	 * register 0 of space 2: a block for each stage. */
	static const pd3d12_binding_t bindings[PD3D12_GAME_PARAMS] = {
		{ PD3D12_BIND_CONSTANTS, 3, 0, PD3D12_STAGE_VERTEX | PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE, 0, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE_ARRAY, 1, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE, 2, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 0, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 1, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 2, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_CONSTANTS, 0, 2, PD3D12_STAGE_VERTEX },
		{ PD3D12_BIND_CONSTANTS, 4, 0, PD3D12_STAGE_VERTEX },
		{ PD3D12_BIND_CONSTANTS, 0, 2, PD3D12_STAGE_PIXEL }
	};
	return pd3d12_layout_create(d, bindings, PD3D12_GAME_PARAMS);
}

pd3d12_pipeline_t *pd3d12_game_pipeline(pd3d12_t *d, pd3d12_layout_t *layout, const pd3d12_game_key_t *key,
		uint32_t vs_id, uint32_t ps_id, const pd3d12_attribute_t *attributes, unsigned attribute_count, unsigned stride)
{
	pd3d12_pipeline_desc_t desc;
	memset(&desc, 0, sizeof(desc));
	desc.layout = layout;
	desc.vs = d3d12_bank_container(D3D12_BANK_ID_INDEX(vs_id), D3D12_BANK_ID_MASK(vs_id), &desc.vs_size);
	desc.ps = d3d12_bank_container(D3D12_BANK_ID_INDEX(ps_id), 0, &desc.ps_size);
	if (desc.vs == NULL || desc.ps == NULL)
		return NULL;
	desc.vs_id = vs_id;
	desc.ps_id = ps_id;
	desc.layout_id = D3D12_LAYOUT_ID_GAME;
	desc.attributes = attributes;
	desc.attribute_count = attribute_count;
	desc.stride = stride;
	desc.topology = key->topology;
	desc.color_format = GAME_FORMAT_RGBA8;
	/* a game draws into framebuffers, and they have depth */
	desc.targets = PD3D12_TARGET_COLOR_DEPTH;
	/* (the words are bound with the draw: a block for each shader) */
	desc.spec_param = PD3D12_PARAMS_MAX;
	desc.blend_enable = key->blend_enable;
	desc.blend_src = key->blend_src;
	desc.blend_dst = key->blend_dst;
	desc.blend_op = key->blend_op;
	desc.blend_src_alpha = key->blend_src_alpha;
	desc.blend_dst_alpha = key->blend_dst_alpha;
	desc.blend_op_alpha = key->blend_op_alpha;
	desc.write_mask = key->write_mask;
	desc.depth_test = key->depth_test;
	desc.depth_write = key->depth_write;
	desc.depth_func = key->depth_func;
	desc.stencil_enable = key->stencil_enable;
	desc.stencil_fail = key->stencil_fail;
	desc.stencil_depth_fail = key->stencil_depth_fail;
	desc.stencil_pass = key->stencil_pass;
	desc.stencil_func = key->stencil_func;
	desc.stencil_read_mask = key->stencil_read_mask;
	desc.stencil_write_mask = key->stencil_write_mask;
	desc.cull = key->cull;
	/* as Vulkan's, whose picture the bank's vertex shaders keep */
	desc.front_ccw = 1;
	desc.depth_clip = !key->depth_clamp;
	return pd3d12_pipeline_create(d, &desc);
}

bool pd3d12_game_cache_save(pd3d12_t *d, FILE *f)
{
	game_cache_header_t header;
	pd3d12_pipeline_key_t *keys;
	unsigned count = pd3d12_pipeline_keys(d, NULL, 0);
	bool ok;
	keys = (pd3d12_pipeline_key_t *)malloc((count ? count : 1) * sizeof(*keys));
	if (keys == NULL)
		return false;
	count = pd3d12_pipeline_keys(d, keys, count);
	header.magic = GAME_CACHE_MAGIC;
	header.version = GAME_CACHE_VERSION;
	header.bank_crc = d3d12_bank_source_crc();
	header.bank_count = d3d12_bank_count();
	header.key_size = (uint32_t)sizeof(*keys);
	header.count = count;
	ok = fwrite(&header, sizeof(header), 1, f) == 1 && (count == 0 || fwrite(keys, sizeof(*keys), count, f) == count);
	free(keys);
	return ok;
}

int pd3d12_game_cache_load(pd3d12_t *d, FILE *f, pd3d12_layout_t *const *layouts, unsigned layout_count)
{
	game_cache_header_t header;
	pd3d12_pipeline_key_t key;
	unsigned i;
	int made = 0;
	if (fread(&header, sizeof(header), 1, f) != 1 || header.magic != GAME_CACHE_MAGIC || header.version != GAME_CACHE_VERSION
			|| header.bank_crc != d3d12_bank_source_crc() || header.bank_count != d3d12_bank_count()
			|| header.key_size != sizeof(key) || header.count > GAME_CACHE_MAX)
		return -1;
	for (i = 0; i < header.count; i++)
	{
		const void *vs, *ps;
		size_t vs_size = 0, ps_size = 0;
		if (fread(&key, sizeof(key), 1, f) != 1)
			return -1;
		if (key.layout_id == 0 || key.layout_id > layout_count || layouts[key.layout_id - 1] == NULL
				|| key.vs_id == 0 || key.ps_id == 0 || key.attribute_count > PD3D12_KEY_ATTRIBUTES)
			continue;
		vs = d3d12_bank_container(D3D12_BANK_ID_INDEX(key.vs_id), D3D12_BANK_ID_MASK(key.vs_id), &vs_size);
		ps = d3d12_bank_container(D3D12_BANK_ID_INDEX(key.ps_id), 0, &ps_size);
		if (vs != NULL && ps != NULL && pd3d12_pipeline_preload(d, &key, layouts[key.layout_id - 1], vs, vs_size, ps, ps_size))
			made++;
	}
	return made;
}
