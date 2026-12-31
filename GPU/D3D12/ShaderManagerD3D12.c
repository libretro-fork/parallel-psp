/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The shader manager of GPU/Vulkan/ShaderManagerVulkan.cpp, for the Direct3D 12
 * shader bank: the same generators write the same Vulkan GLSL, and the source
 * names the bank's module and the values of its specialization constants. */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "Common/LogC.h"
#include "Common/MemoryUtil.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "GPU/D3D12/GPU_D3D12.h"

enum
{
	CODE_BUFFER_SIZE = 32768
};

bool d3d12_shaders_init(d3d12_shaders_t *s, DrawContext *draw)
{
	key_map_init(&s->vertex, sizeof(VShaderID));
	key_map_init(&s->fragment, sizeof(FShaderID));
	shader_language_init(&s->compat, GLSL_VULKAN);
	s->code = (char *)malloc(CODE_BUFFER_SIZE);
	s->uniforms = (d3d12_uniforms_t *)AllocateAlignedMemory(sizeof(*s->uniforms), 16);
	d3d12_shaders_device_restore(s, draw);
	if (!s->code || !s->uniforms)
		return false;
	memset(s->uniforms, 0, sizeof(*s->uniforms));
	return true;
}

static void clear(d3d12_shaders_t *s)
{
	void *shader;
	u32 i = 0;

	while ((shader = key_map_next(&s->fragment, &i)))
		free(shader);
	i = 0;
	while ((shader = key_map_next(&s->vertex, &i)))
		free(shader);
	key_map_clear(&s->fragment);
	key_map_clear(&s->vertex);
	s->lastFSID = SHADER_ID_INVALID;
	s->lastVSID = SHADER_ID_INVALID;
	gstate_c_dirty(DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

void d3d12_shaders_free(d3d12_shaders_t *s)
{
	clear(s);
	key_map_free(&s->fragment);
	key_map_free(&s->vertex);
	FreeAlignedMemory(s->uniforms);
	free(s->code);
}

void d3d12_shaders_device_lost(d3d12_shaders_t *s)
{
	clear(s);
	s->draw = NULL;
	s->device = NULL;
}

void d3d12_shaders_device_restore(d3d12_shaders_t *s, DrawContext *draw)
{
	s->draw = draw;
	s->device = (pd3d12_t *)draw_native(draw, DRAW_NATIVE_DEVICE_EX);
}

void d3d12_shaders_clear(d3d12_shaders_t *s)
{
	clear(s);
	gstate_c_dirty(DIRTY_ALL_UNIFORMS | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

uint64_t d3d12_update_uniforms(d3d12_shaders_t *s, bool pixelMapped)
{
	const uint64_t dirty = gstate_c_dirty_uniforms();

	if (dirty & DIRTY_BASE_UNIFORMS)
		BaseUpdateUniforms(&s->uniforms->base, dirty, pixelMapped);
	if (dirty & DIRTY_LIGHT_UNIFORMS)
		LightUpdateUniforms(&s->uniforms->lights, dirty);
	gstate_c_clean_uniforms();
	return dirty;
}

/* Where the bank reads a specialization constant: see D3D12ShaderBank.h. */
static int specialization_word(uint32_t id)
{
	if (id >= 100 && id < 108)
		return D3D12_BANK_SPEC_UTILITY + (int)(id - 100);
	if (id >= 200 && id < 204)
		return D3D12_BANK_SPEC_VERTEX + (int)(id - 200);
	if (id >= 210 && id < 214)
		return D3D12_BANK_SPEC_VERTEX + (int)(id - 210);
	if (id >= 220 && id < 224)
		return D3D12_BANK_SPEC_PIXEL + (int)(id - 220);
	return -1;
}

/* The source is in s->code. One the bank has not stays not valid, so that it is looked for (and reported) once. */
static void look_up(d3d12_shaders_t *s, d3d12_shader_t *shader, uint32_t stage, const char *what, uint64_t id)
{
	builtin_shader_match_t match;
	const d3d12_bank_entry_t *entry = NULL;
	uint32_t words[D3D12_BANK_SPEC_WORDS];
	int i;

	if (builtin_shader_find(stage, s->code, &match))
		entry = d3d12_bank_entry(match.index);
	if (!entry || entry->count == 0)
	{
		if (!s->warned)
			ERROR_LOG(LOG_G3D, PD3D12_NAME ": %s shader %016llx is not in the shader bank", what, (unsigned long long)id);
		s->warned = true;
		return;
	}
	memset(words, 0, sizeof(words));
	for (i = 0; i < match.spec_count; i++)
	{
		const int word = specialization_word(match.specs[i].id);

		if (word >= 0)
			words[word] = match.specs[i].value;
	}
	shader->specAddress = pd3d12_spec_block(s->device, words);
	if (stage == D3D12_BANK_STAGE_VERTEX)
		shader->bankId = D3D12_BANK_VS_ID(match.index, 0);
	else
	{
		shader->bankId = D3D12_BANK_PS_ID(match.index);
		shader->linkMask = entry->mask[0];
	}
	shader->valid = true;
}

static const d3d12_shader_t *get(d3d12_shaders_t *s, key_map_t *map, bool vertex, uint64_t id)
{
	const char *what;
	const char *error;
	uint64_t uniformMask;
	uint32_t attributeMask;
	uint32_t flags;
	d3d12_shader_t *shader;
	static const d3d12_shader_t none;
	void **found = key_map_find(map, &id);
	what = vertex ? "vertex" : "fragment";
	uniformMask = 0;
	attributeMask = 0;
	flags = 0;
	if (found)
		return (const d3d12_shader_t *)*found;
	shader = (d3d12_shader_t *)calloc(1, sizeof(*shader));
	if (!shader || !key_map_add(map, &id, shader))
	{
		free(shader);
		return &none;
	}
	if (vertex)
		error = GenerateVertexShader(id, s->code, &s->compat, s->draw->bugs, &attributeMask, &uniformMask, &flags, true);
	else
		error = GenerateFragmentShader(id, s->code, &s->compat, s->draw->bugs, &uniformMask, &flags, true);
	if (!error)
		look_up(s, shader, vertex ? D3D12_BANK_STAGE_VERTEX : D3D12_BANK_STAGE_PIXEL, what, id);
	else
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": %s shader generation failed: %s", what, error);
	return shader;
}

const d3d12_shader_t *d3d12_vertex_shader(d3d12_shaders_t *s, VShaderID id)
{
	return get(s, &s->vertex, true, id);
}

const d3d12_shader_t *d3d12_fragment_shader(d3d12_shaders_t *s, FShaderID id)
{
	return get(s, &s->fragment, false, id);
}

void d3d12_shaders_ids(d3d12_shaders_t *s, u32 vertexType, const ComputedPipelineState *pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags, VShaderID *vsid, FShaderID *fsid)
{
	if (gstate_c_is_dirty(DIRTY_VERTEXSHADER_STATE))
	{
		gstate_c_clean(DIRTY_VERTEXSHADER_STATE);
		s->lastVSID = ComputeVertexShaderID(vertexType, useHWTransform, clipInfoFlags);
	}
	if (gstate_c_is_dirty(DIRTY_FRAGMENTSHADER_STATE))
	{
		gstate_c_clean(DIRTY_FRAGMENTSHADER_STATE);
		s->lastFSID = ComputeFragmentShaderID(pipelineState, s->draw->bugs, clipInfoFlags);
	}
	*vsid = s->lastVSID;
	*fsid = s->lastFSID;
}
