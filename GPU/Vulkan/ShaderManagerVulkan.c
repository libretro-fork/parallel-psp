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

#include <stdlib.h>
#include <string.h>

#include "GPU/Vulkan/GPU_Vulkan.h"

#include "Common/MemoryUtil.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "GPU/GPUState.h"

enum
{
	CODE_BUFFER_SIZE = 32768
};

/* The smallest range that every device has to be able to read at once is larger. */
typedef char base_block_fits[sizeof(UB_VS_FS_Base) <= 512 ? 1 : -1];
typedef char light_block_fits[sizeof(UB_VS_Lights) <= 512 ? 1 : -1];

void vk_shaders_device_restore(vk_shaders_t *s, DrawContext *draw)
{
	s->draw = draw;
	s->vulkan = (VulkanContext *)(uintptr_t)draw_native(draw, DRAW_NATIVE_CONTEXT);
}

bool vk_shaders_init(vk_shaders_t *s, DrawContext *draw)
{
	key_map_init(&s->vertex, sizeof(VShaderID));
	key_map_init(&s->fragment, sizeof(FShaderID));
	shader_language_init(&s->language, GLSL_VULKAN);
	s->code = (char *)malloc(CODE_BUFFER_SIZE);
	s->uniforms = (vk_uniforms_t *)AllocateAlignedMemory(sizeof(*s->uniforms), 16);
	vk_shaders_device_restore(s, draw);
	if (!s->code || !s->uniforms)
		return false;
	memset(s->uniforms, 0, sizeof(*s->uniforms));
	return true;
}

static void clear_stages(key_map_t *map)
{
	vk_stage_t *stage;
	u32 at = 0;

	while ((stage = (vk_stage_t *)key_map_next(map, &at)))
	{
		vkr_delete_shader(stage->shader);
		free(stage);
	}
	key_map_clear(map);
}

void vk_shaders_clear(vk_shaders_t *s)
{
	clear_stages(&s->fragment);
	clear_stages(&s->vertex);
	s->last_fs = SHADER_ID_INVALID;
	s->last_vs = SHADER_ID_INVALID;
	gstate_c_dirty(DIRTY_ALL_UNIFORMS | DIRTY_VERTEXSHADER_STATE | DIRTY_FRAGMENTSHADER_STATE);
}

void vk_shaders_device_lost(vk_shaders_t *s)
{
	vk_shaders_clear(s);
	s->draw = NULL;
	s->vulkan = NULL;
}

void vk_shaders_free(vk_shaders_t *s)
{
	vk_shaders_clear(s);
	key_map_free(&s->vertex);
	key_map_free(&s->fragment);
	free(s->code);
	FreeAlignedMemory(s->uniforms);
}

u64 vk_update_uniforms(vk_shaders_t *s, bool pixelMapped)
{
	const u64 dirty = gstate_c_dirty_uniforms();

	if (dirty & DIRTY_BASE_UNIFORMS)
		BaseUpdateUniforms(&s->uniforms->base, dirty, pixelMapped);
	if (dirty & DIRTY_LIGHT_UNIFORMS)
		LightUpdateUniforms(&s->uniforms->lights, dirty);
	gstate_c_clean_uniforms();
	return dirty;
}

/* With what was generated. One that can't be is there as well, so that it isn't tried for every draw. */
static const vk_stage_t *add_stage(vk_shaders_t *s, key_map_t *map, VkShaderStageFlagBits type, u64 id, u32 flags, const char *error)
{
	vk_stage_t *stage = (vk_stage_t *)calloc(1, sizeof(*stage));

	if (!stage)
		return NULL;
	if (error)
		ERROR_LOG(LOG_G3D, "No source for shader %08x%08x: %s", (u32)(id >> 32), (u32)id, error);
	stage->id = id;
	stage->flags = flags;
	stage->shader = error ? NULL : vkr_create_shader(s->vulkan, type, s->code);
	if (!key_map_add(map, &id, stage))
	{
		vkr_delete_shader(stage->shader);
		free(stage);
		return NULL;
	}
	return stage;
}

const vk_stage_t *vk_vertex_stage(vk_shaders_t *s, VShaderID id)
{
	uint64_t uniforms;
	uint32_t attributes;
	uint32_t flags;
	const char *error;

	void **found = key_map_find(&s->vertex, &id);
	uniforms = 0;
	attributes = 0;
	flags = 0;

	if (found)
		return (const vk_stage_t *)*found;
	error = GenerateVertexShader(id, s->code, &s->language, s->draw->bugs, &attributes, &uniforms, &flags, true);
	return add_stage(s, &s->vertex, VK_SHADER_STAGE_VERTEX_BIT, id, flags, error);
}

const vk_stage_t *vk_fragment_stage(vk_shaders_t *s, FShaderID id)
{
	uint64_t uniforms;
	uint32_t flags;
	const char *error;

	void **found = key_map_find(&s->fragment, &id);
	uniforms = 0;
	flags = 0;

	if (found)
		return (const vk_stage_t *)*found;
	error = GenerateFragmentShader(id, s->code, &s->language, s->draw->bugs, &uniforms, &flags, true);
	return add_stage(s, &s->fragment, VK_SHADER_STAGE_FRAGMENT_BIT, id, flags, error);
}

void vk_shaders_ids(vk_shaders_t *s, u32 vertexType, const ComputedPipelineState *state, bool hardware, ClipInfoFlags clip, VShaderID *vs, FShaderID *fs)
{
	if (gstate_c_is_dirty(DIRTY_VERTEXSHADER_STATE))
	{
		gstate_c_clean(DIRTY_VERTEXSHADER_STATE);
		s->last_vs = ComputeVertexShaderID(vertexType, hardware, clip);
	}
	if (gstate_c_is_dirty(DIRTY_FRAGMENTSHADER_STATE))
	{
		gstate_c_clean(DIRTY_FRAGMENTSHADER_STATE);
		s->last_fs = ComputeFragmentShaderID(state, s->draw->bugs, clip);
	}
	*vs = s->last_vs;
	*fs = s->last_fs;
}
