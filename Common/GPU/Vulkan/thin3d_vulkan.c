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

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Common/GPU/Vulkan/VulkanVideoSurface.h"
#include "Common/GPU/thin3d.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/LogC.h"

/* All of thin3d's pipelines use the same descriptor set: the uniforms are at binding 0, and the textures with their
 * samplers follow. Vertex data has a separate namespace (location = 0, 1, etc). */

static const VkCompareOp compares[] = {
	VK_COMPARE_OP_NEVER,
	VK_COMPARE_OP_LESS,
	VK_COMPARE_OP_EQUAL,
	VK_COMPARE_OP_LESS_OR_EQUAL,
	VK_COMPARE_OP_GREATER,
	VK_COMPARE_OP_NOT_EQUAL,
	VK_COMPARE_OP_GREATER_OR_EQUAL,
	VK_COMPARE_OP_ALWAYS
};

static const VkBlendOp blend_ops[] = {
	VK_BLEND_OP_ADD,
	VK_BLEND_OP_SUBTRACT,
	VK_BLEND_OP_REVERSE_SUBTRACT,
	VK_BLEND_OP_MIN,
	VK_BLEND_OP_MAX
};

static const VkBlendFactor blend_factors[] = {
	VK_BLEND_FACTOR_ZERO,
	VK_BLEND_FACTOR_ONE,
	VK_BLEND_FACTOR_SRC_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
	VK_BLEND_FACTOR_DST_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
	VK_BLEND_FACTOR_SRC_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
	VK_BLEND_FACTOR_DST_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA,
	VK_BLEND_FACTOR_CONSTANT_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_COLOR,
	VK_BLEND_FACTOR_CONSTANT_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA,
	VK_BLEND_FACTOR_SRC1_COLOR,
	VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR,
	VK_BLEND_FACTOR_SRC1_ALPHA,
	VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA
};

static const VkLogicOp logic_ops[] = {
	VK_LOGIC_OP_CLEAR,
	VK_LOGIC_OP_SET,
	VK_LOGIC_OP_COPY,
	VK_LOGIC_OP_COPY_INVERTED,
	VK_LOGIC_OP_NO_OP,
	VK_LOGIC_OP_INVERT,
	VK_LOGIC_OP_AND,
	VK_LOGIC_OP_NAND,
	VK_LOGIC_OP_OR,
	VK_LOGIC_OP_NOR,
	VK_LOGIC_OP_XOR,
	VK_LOGIC_OP_EQUIVALENT,
	VK_LOGIC_OP_AND_REVERSE,
	VK_LOGIC_OP_AND_INVERTED,
	VK_LOGIC_OP_OR_REVERSE,
	VK_LOGIC_OP_OR_INVERTED
};

static const VkPrimitiveTopology primitives[] = {
	VK_PRIMITIVE_TOPOLOGY_POINT_LIST,
	VK_PRIMITIVE_TOPOLOGY_LINE_LIST,
	VK_PRIMITIVE_TOPOLOGY_LINE_STRIP,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
	VK_PRIMITIVE_TOPOLOGY_TRIANGLE_FAN
};

static const VkStencilOp stencil_ops[8] = {
	VK_STENCIL_OP_KEEP,
	VK_STENCIL_OP_ZERO,
	VK_STENCIL_OP_REPLACE,
	VK_STENCIL_OP_INCREMENT_AND_CLAMP,
	VK_STENCIL_OP_DECREMENT_AND_CLAMP,
	VK_STENCIL_OP_INVERT,
	VK_STENCIL_OP_INCREMENT_AND_WRAP,
	VK_STENCIL_OP_DECREMENT_AND_WRAP
};

static VkFormat to_vulkan(DataFormat format)
{
	switch (format)
	{
	case DATA_FORMAT_D16:
		return VK_FORMAT_D16_UNORM;
	case DATA_FORMAT_D16_S8:
		return VK_FORMAT_D16_UNORM_S8_UINT;
	case DATA_FORMAT_D24_S8:
		return VK_FORMAT_D24_UNORM_S8_UINT;
	case DATA_FORMAT_D32F:
		return VK_FORMAT_D32_SFLOAT;
	case DATA_FORMAT_D32F_S8:
		return VK_FORMAT_D32_SFLOAT_S8_UINT;
	case DATA_FORMAT_S8:
		return VK_FORMAT_S8_UINT;
	case DATA_FORMAT_R16_UNORM:
		return VK_FORMAT_R16_UNORM;
	case DATA_FORMAT_R16_FLOAT:
		return VK_FORMAT_R16_SFLOAT;
	case DATA_FORMAT_R16G16_FLOAT:
		return VK_FORMAT_R16G16_SFLOAT;
	case DATA_FORMAT_R16G16B16A16_FLOAT:
		return VK_FORMAT_R16G16B16A16_SFLOAT;
	case DATA_FORMAT_R8_UNORM:
		return VK_FORMAT_R8_UNORM;
	case DATA_FORMAT_R8G8_UNORM:
		return VK_FORMAT_R8G8_UNORM;
	case DATA_FORMAT_R8G8B8_UNORM:
		return VK_FORMAT_R8G8B8_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM:
		return VK_FORMAT_R8G8B8A8_UNORM;
	case DATA_FORMAT_R4G4_UNORM_PACK8:
		return VK_FORMAT_R4G4_UNORM_PACK8;
	/* Note: A4R4G4B4_UNORM_PACK16 is not supported. */
	case DATA_FORMAT_R4G4B4A4_UNORM_PACK16:
		return VK_FORMAT_R4G4B4A4_UNORM_PACK16;
	case DATA_FORMAT_B4G4R4A4_UNORM_PACK16:
		return VK_FORMAT_B4G4R4A4_UNORM_PACK16;
	case DATA_FORMAT_R5G5B5A1_UNORM_PACK16:
		return VK_FORMAT_R5G5B5A1_UNORM_PACK16;
	case DATA_FORMAT_B5G5R5A1_UNORM_PACK16:
		return VK_FORMAT_B5G5R5A1_UNORM_PACK16;
	case DATA_FORMAT_R5G6B5_UNORM_PACK16:
		return VK_FORMAT_R5G6B5_UNORM_PACK16;
	case DATA_FORMAT_B5G6R5_UNORM_PACK16:
		return VK_FORMAT_B5G6R5_UNORM_PACK16;
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16:
		return VK_FORMAT_A1R5G5B5_UNORM_PACK16;
	case DATA_FORMAT_R32_FLOAT:
		return VK_FORMAT_R32_SFLOAT;
	case DATA_FORMAT_R32G32_FLOAT:
		return VK_FORMAT_R32G32_SFLOAT;
	case DATA_FORMAT_R32G32B32_FLOAT:
		return VK_FORMAT_R32G32B32_SFLOAT;
	case DATA_FORMAT_R32G32B32A32_FLOAT:
		return VK_FORMAT_R32G32B32A32_SFLOAT;
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
		return VK_FORMAT_BC1_RGBA_UNORM_BLOCK;
	case DATA_FORMAT_BC2_UNORM_BLOCK:
		return VK_FORMAT_BC2_UNORM_BLOCK;
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		return VK_FORMAT_BC3_UNORM_BLOCK;
	case DATA_FORMAT_BC4_UNORM_BLOCK:
		return VK_FORMAT_BC4_UNORM_BLOCK;
	case DATA_FORMAT_BC5_UNORM_BLOCK:
		return VK_FORMAT_BC5_UNORM_BLOCK;
	case DATA_FORMAT_BC7_UNORM_BLOCK:
		return VK_FORMAT_BC7_UNORM_BLOCK;
	case DATA_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
		return VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK;
	case DATA_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
		return VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK;
	case DATA_FORMAT_ETC2_R8G8B8_UNORM_BLOCK:
		return VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK;
	case DATA_FORMAT_ASTC_4x4_UNORM_BLOCK:
		return VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
	default:
		return VK_FORMAT_UNDEFINED;
	}
}

static VkImageAspectFlags to_aspects(int aspects)
{
	VkImageAspectFlags flags = 0;

	if (aspects & DRAW_ASPECT_COLOR)
		flags |= VK_IMAGE_ASPECT_COLOR_BIT;
	if (aspects & DRAW_ASPECT_DEPTH)
		flags |= VK_IMAGE_ASPECT_DEPTH_BIT;
	if (aspects & DRAW_ASPECT_STENCIL)
		flags |= VK_IMAGE_ASPECT_STENCIL_BIT;
	return flags;
}

/* ---- What it makes ---- */

typedef struct vk_context vk_context_t;

typedef struct vk_sampler
{
	DrawSampler base;
	VulkanContext *vulkan;
	VkSampler sampler;
} vk_sampler_t;

typedef struct vk_shader
{
	DrawShader base;
	vkr_shader_t *shader;
} vk_shader_t;

typedef struct vk_pipeline
{
	DrawPipeline base;
	vk_shader_t *vs;
	vk_shader_t *fs;
	vkr_pipeline_t *pipeline;
	int stride;
	bool stencil;
	u32 uniform_size;
	u8 *uniforms; /* right behind this */
} vk_pipeline_t;

typedef struct vk_texture
{
	DrawTexture base;
	VulkanTexture texture;
	VulkanTexture planes; /* of a video picture, or nothing */
} vk_texture_t;

typedef struct vk_framebuffer
{
	DrawFramebuffer base;
	vkr_framebuffer_t *framebuffer;
} vk_framebuffer_t;

struct vk_context
{
	DrawContext base; /* first */
	VulkanContext *vulkan;
	vk_render_manager_t render;
	vk_push_pool_t push;
	vk_video_t video;
	VulkanTexture null_texture;
	vkr_layout_t *layout;
	VkPipelineCache cache;
	u32 formats[DATA_FORMAT_D32F_S8 + 1]; /* what is known of them: FMT_x, and the highest bit */

	vk_pipeline_t *pipeline;
	vk_framebuffer_t *framebuffer;
	vk_texture_t *textures[MAX_TEXTURE_SLOTS];
	vk_sampler_t *samplers[MAX_TEXTURE_SLOTS];
	bool arrays[MAX_TEXTURE_SLOTS];
	VkImageView views[MAX_TEXTURE_SLOTS];
	u8 stencil_ref;
	u8 stencil_write_mask;
	u8 stencil_compare_mask;
};

#define SELF ((vk_context_t *)draw)

/* ---- Samplers ---- */

static VkSamplerAddressMode address_mode(DrawWrap wrap)
{
	switch (wrap)
	{
	case DRAW_WRAP_CLAMP_TO_BORDER:
		return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
	case DRAW_WRAP_CLAMP_TO_EDGE:
		return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
	case DRAW_WRAP_REPEAT_MIRROR:
		return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
	default:
		return VK_SAMPLER_ADDRESS_MODE_REPEAT;
	}
}

static void sampler_destroy(DrawObject *object)
{
	vk_sampler_t *s = (vk_sampler_t *)object;

	vulkan_delete_sampler(s->vulkan, &s->sampler);
	free(s);
}

static DrawSampler *create_sampler(DrawContext *draw, const SamplerStateDesc *desc)
{
	vk_sampler_t *s = (vk_sampler_t *)calloc(1, sizeof(*s));
	VkSamplerCreateInfo info;

	if (!s)
		return NULL;
	draw_object_init(&s->base.object, sampler_destroy);
	s->vulkan = SELF->vulkan;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
	info.addressModeU = address_mode(desc->wrapU);
	info.addressModeV = address_mode(desc->wrapV);
	info.addressModeW = address_mode(desc->wrapW);
	info.anisotropyEnable = desc->maxAniso > 1.0f;
	info.maxAnisotropy = desc->maxAniso;
	info.magFilter = desc->magFilter == DRAW_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	info.minFilter = desc->minFilter == DRAW_FILTER_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
	info.mipmapMode = desc->mipFilter == DRAW_FILTER_LINEAR ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
	info.maxLod = VK_LOD_CLAMP_NONE;
	if (vkCreateSampler(s->vulkan->device, &info, NULL, &s->sampler) != VK_SUCCESS)
	{
		free(s);
		return NULL;
	}
	return &s->base;
}

/* ---- Shaders and pipelines ---- */

static void shader_destroy(DrawObject *object)
{
	vk_shader_t *s = (vk_shader_t *)object;

	vkr_delete_shader(s->shader);
	free(s);
}

static DrawShader *create_shader(DrawContext *draw, ShaderStage stage, ShaderLanguage language, const char *code, const char *tag)
{
	vk_shader_t *s = (vk_shader_t *)calloc(1, sizeof(*s));

	(void)language;
	if (!s)
		return NULL;
	draw_object_init(&s->base.object, shader_destroy);
	s->base.stage = stage;
	s->shader = vkr_create_shader(SELF->vulkan, stage == SHADER_STAGE_VERTEX ? VK_SHADER_STAGE_VERTEX_BIT : stage == SHADER_STAGE_COMPUTE ? VK_SHADER_STAGE_COMPUTE_BIT :
																																			VK_SHADER_STAGE_FRAGMENT_BIT,
		code);
	/* These are few. Whoever asks for one wants to know whether it can be used. */
	if (!s->shader || !vkr_shader_module(s->shader))
	{
		ERROR_LOG(LOG_G3D, "Failed to make shader %s", tag ? tag : "");
		draw_release(&s->base);
		return NULL;
	}
	return &s->base;
}

static void pipeline_destroy(DrawObject *object)
{
	vk_pipeline_t *p = (vk_pipeline_t *)object;

	vkr_delete_pipeline(p->pipeline);
	if (p->vs)
		draw_release(&p->vs->base);
	if (p->fs)
		draw_release(&p->fs->base);
	free(p);
}

static void fill_blend(vkr_pipeline_desc_t *d, const BlendStateDesc *blend)
{
	d->blend.blendEnable = blend->enabled;
	d->blend.colorBlendOp = blend_ops[blend->eqCol];
	d->blend.alphaBlendOp = blend_ops[blend->eqAlpha];
	d->blend.srcColorBlendFactor = blend_factors[blend->srcCol];
	d->blend.srcAlphaBlendFactor = blend_factors[blend->srcAlpha];
	d->blend.dstColorBlendFactor = blend_factors[blend->dstCol];
	d->blend.dstAlphaBlendFactor = blend_factors[blend->dstAlpha];
	d->blend.colorWriteMask = blend->colorMask;
	d->logic_op = blend->logicEnabled;
	d->logic = logic_ops[blend->logicOp];
}

static DrawPipeline *create_pipeline(DrawContext *draw, const PipelineDesc *desc, const char *tag)
{
	/* For the backbuffer and for a framebuffer with or without depth: all three are made now, so that none is at the first
	 * step that draws with it. */
	const u32 types = 1 << VKR_PASS_BACKBUFFER | 1 << VKR_PASS_DEFAULT | 1 << VKR_PASS_DEPTH;
	const u32 size = desc->uniformDesc ? (u32)desc->uniformDesc->uniformBufferSize : 16 * sizeof(float);
	const InputLayoutDesc *input = desc->inputLayout;
	const DepthStencilStateDesc *depth = &desc->depthStencil;
	vkr_pipeline_desc_t d;
	vk_pipeline_t *p;
	int i;

	if (!desc->vs || !desc->fs)
	{
		ERROR_LOG(LOG_G3D, "Null shader in pipeline creation");
		return NULL;
	}
	p = (vk_pipeline_t *)calloc(1, sizeof(*p) + size);
	if (!p)
		return NULL;
	draw_object_init(&p->base.object, pipeline_destroy);
	p->vs = (vk_shader_t *)desc->vs;
	p->fs = (vk_shader_t *)desc->fs;
	draw_addref(&p->vs->base);
	draw_addref(&p->fs->base);
	p->stride = input->stride;
	p->stencil = depth->stencilEnabled;
	p->uniform_size = size;
	p->uniforms = (u8 *)(p + 1);

	memset(&d, 0, sizeof(d));
	d.cache = SELF->cache;
	d.layout = SELF->layout;
	d.vs = p->vs->shader;
	d.fs = p->fs->shader;
	/* TODO: VKR_USES_BLEND_COLOR, if that is ever used in thin3d code */
	d.uses = depth->depthTestEnabled || depth->stencilEnabled ? VKR_USES_DEPTH_STENCIL : 0;
	d.topology = primitives[desc->prim];
	d.cull = VK_CULL_MODE_NONE;
	d.depth_test = depth->depthTestEnabled;
	d.depth_write = depth->depthWriteEnabled;
	d.depth_op = compares[depth->depthCompare];
	d.stencil_test = depth->stencilEnabled;
	if (depth->stencilEnabled)
	{
		d.stencil.compareOp = compares[depth->stencil.compareOp];
		d.stencil.failOp = stencil_ops[depth->stencil.failOp];
		d.stencil.passOp = stencil_ops[depth->stencil.passOp];
		d.stencil.depthFailOp = stencil_ops[depth->stencil.depthFailOp];
	}
	fill_blend(&d, &desc->blend);
	d.stride = input->stride;
	d.attribute_count = input->numAttributes;
	for (i = 0; i < input->numAttributes; i++)
	{
		d.attributes[i].location = input->attributes[i].location;
		d.attributes[i].format = to_vulkan(input->attributes[i].format);
		d.attributes[i].offset = input->attributes[i].offset;
	}
	p->pipeline = vkr_create_pipeline(&SELF->render, &d, types, VK_SAMPLE_COUNT_1_BIT, false, tag ? tag : "thin3d");
	if (!p->pipeline)
	{
		draw_release(&p->base);
		return NULL;
	}
	return &p->base;
}

/* ---- Textures ---- */

static void texture_destroy(DrawObject *object)
{
	vk_texture_t *t = (vk_texture_t *)object;

	vulkan_texture_free(&t->texture);
	vulkan_texture_free(&t->planes);
	free(t);
}

/* Writes the levels to what the GPU copies from. */
static void upload(DrawContext *draw, const vk_texture_t *t, VkCommandBuffer cmd, const u8 *const *data, int levels, TextureCallback callback, void *user)
{
	const u32 pixel = (u32)DataFormatSizeInBytes(t->base.format);
	vk_copy_batch_t batch;
	int w = t->base.width;
	int h = t->base.height;
	int d = t->base.depth;
	int i;

	batch.count = 0;
	for (i = 0; i < levels; i++)
	{
		const u32 size = w * h * d * pixel;
		VkBuffer buffer;
		u32 offset;
		u8 *to = vk_push_alloc(&SELF->push, size, 16, &buffer, &offset);

		if (!to)
			break;
		if (!callback || !callback(user, to, data[i], w, h, d, w * pixel, h * w * pixel))
			memcpy(to, data[i], size);
		vk_copy_add(&batch, cmd, &t->texture, i, w, h, 0, buffer, offset, w);
		w = (w + 1) / 2;
		h = (h + 1) / 2;
		d = (d + 1) / 2;
	}
	vk_copy_finish(&batch, cmd, &t->texture);
}

static DrawTexture *create_texture(DrawContext *draw, const TextureDesc *desc)
{
	VkImageLayout layout;
	vk_texture_desc_t d;
	VkCommandBuffer cmd;
	vk_texture_t *t;
	static const VkComponentMapping as_alpha = { VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_ONE, VK_COMPONENT_SWIZZLE_R };
	static const VkComponentMapping as_color = { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_ONE };
	static const VkComponentMapping as_both = { VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_R };
	layout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;

	if (desc->width <= 0 || desc->height <= 0 || desc->depth <= 0)
	{
		ERROR_LOG(LOG_G3D, "Bad texture dimensions %dx%dx%d", desc->width, desc->height, desc->depth);
		return NULL;
	}
	cmd = vkr_init_cmd(&SELF->render);
	t = (vk_texture_t *)calloc(1, sizeof(*t));
	if (!cmd || !t)
	{
		free(t);
		return NULL;
	}
	draw_object_init(&t->base.object, texture_destroy);
	t->base.width = desc->width;
	t->base.height = desc->height;
	t->base.depth = desc->depth;
	t->base.format = desc->format;

	memset(&d, 0, sizeof(d));
	d.width = desc->width;
	d.height = desc->height;
	d.depth = 1;
	d.levels = desc->mipLevels;
	d.format = to_vulkan(desc->format);
	d.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	/* The rest of the levels is made from others. */
	if (desc->mipLevels > desc->numInitData)
		d.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	switch (desc->swizzle)
	{
	case DRAW_SWIZZLE_R8_AS_ALPHA:
		d.swizzle = &as_alpha;
		break;
	case DRAW_SWIZZLE_R8_AS_GRAYSCALE:
		d.swizzle = &as_color;
		break;
	case DRAW_SWIZZLE_R8_AS_PREMUL_ALPHA:
		d.swizzle = &as_both;
		break;
	default:
		break;
	}
	if (!vulkan_texture_create(&t->texture, SELF->vulkan, &d, layout, cmd, desc->tag ? desc->tag : ""))
	{
		draw_release(&t->base);
		return NULL;
	}
	if (desc->numInitData)
	{
		upload(draw, t, cmd, desc->initData, desc->numInitData, desc->initDataCallback, desc->initDataUser);
		if (desc->numInitData < desc->mipLevels)
		{
			vulkan_texture_generate_mips(&t->texture, cmd, desc->numInitData, false);
			layout = VK_IMAGE_LAYOUT_GENERAL;
		}
	}
	vulkan_texture_finish(&t->texture, cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, layout);
	return &t->base;
}

static void update_texture(DrawContext *draw, DrawTexture *texture, const u8 *const *data, int levels, TextureCallback callback, void *user)
{
	const vk_texture_t *t = (const vk_texture_t *)texture;
	VkCommandBuffer cmd = vkr_init_cmd(&SELF->render);

	if (!cmd)
		return;
	vulkan_texture_begin_update(&t->texture, cmd, levels);
	upload(draw, t, cmd, data, levels, callback, user);
	vulkan_texture_end_update(&t->texture, &SELF->render.barriers, levels);
}

/* A small black one, for slots that have none */
static const VulkanTexture *get_null_texture(DrawContext *draw)
{
	VulkanTexture *t = &SELF->null_texture;
	vk_texture_desc_t d;
	vk_copy_batch_t batch;
	VkCommandBuffer cmd;
	VkBuffer buffer;
	u32 offset;
	u8 *to;

	if (t->image)
		return t;
	memset(&d, 0, sizeof(d));
	d.width = 8;
	d.height = 8;
	d.depth = 1;
	d.levels = 1;
	d.format = VK_FORMAT_A8B8G8R8_UNORM_PACK32;
	d.usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
	cmd = vkr_init_cmd(&SELF->render);
	to = cmd ? vk_push_alloc(&SELF->push, 8 * 8 * 4, 4, &buffer, &offset) : NULL;
	if (!to || !vulkan_texture_create(t, SELF->vulkan, &d, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, cmd, "Null"))
		return t;
	memset(to, 0, 8 * 8 * 4);
	batch.count = 0;
	vk_copy_add(&batch, cmd, t, 0, 8, 8, 0, buffer, offset, 8);
	vk_copy_finish(&batch, cmd, t);
	vulkan_texture_finish(t, cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
	return t;
}

/* ---- Framebuffers ---- */

static void framebuffer_destroy(DrawObject *object)
{
	vk_framebuffer_t *fb = (vk_framebuffer_t *)object;

	vkr_delete_framebuffer(fb->framebuffer);
	free(fb);
}

static DrawFramebuffer *create_framebuffer(DrawContext *draw, const FramebufferDesc *desc)
{
	vk_framebuffer_t *fb = (vk_framebuffer_t *)calloc(1, sizeof(*fb));

	if (!fb)
		return NULL;
	draw_object_init(&fb->base.object, framebuffer_destroy);
	fb->base.width = desc->width;
	fb->base.height = desc->height;
	fb->base.layers = desc->numLayers;
	fb->base.multiSampleLevel = desc->multiSampleLevel;
	fb->framebuffer = vkr_create_framebuffer(&SELF->render, desc->width, desc->height, desc->numLayers, desc->multiSampleLevel, desc->z_stencil, desc->tag);
	if (!fb->framebuffer)
	{
		free(fb);
		return NULL;
	}
	return &fb->base;
}

static vkr_framebuffer_t *framebuffer_of(DrawFramebuffer *fb)
{
	return fb ? ((vk_framebuffer_t *)fb)->framebuffer : NULL;
}

static void set_rect(VkRect2D *rect, int x, int y, int width, int height)
{
	rect->offset.x = x;
	rect->offset.y = y;
	rect->extent.width = width;
	rect->extent.height = height;
}

static void copy_framebuffer(DrawContext *draw, DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height,
	int aspects, const char *tag)
{
	VkRect2D from;

	set_rect(&from, x, y, width, height);
	vkr_copy_framebuffer(&SELF->render, framebuffer_of(src), &from, framebuffer_of(dst), dstX, dstY, to_aspects(aspects), tag);
}

static bool blit_framebuffer(DrawContext *draw, DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1,
	int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag)
{
	VkRect2D from;
	VkRect2D to;

	set_rect(&from, srcX1, srcY1, srcX2 - srcX1, srcY2 - srcY1);
	set_rect(&to, dstX1, dstY1, dstX2 - dstX1, dstY2 - dstY1);
	vkr_blit_framebuffer(&SELF->render, framebuffer_of(src), &from, framebuffer_of(dst), &to, to_aspects(aspects),
		filter == FB_BLIT_LINEAR ? VK_FILTER_LINEAR : VK_FILTER_NEAREST, tag);
	return true;
}

static bool read_framebuffer(DrawContext *draw, DrawFramebuffer *src, int aspects, int x, int y, int w, int h, DataFormat format, void *pixels,
	int pixelStride, DrawReadback mode, const char *tag)
{
	VkRect2D rect;

	/* There is no backbuffer to read. */
	if (!src)
		return false;
	set_rect(&rect, x, y, w, h);
	return vkr_read_framebuffer(&SELF->render, framebuffer_of(src), to_aspects(aspects), &rect, format, (u8 *)pixels, pixelStride, mode, tag);
}

static int start_read(DrawContext *draw, DrawFramebuffer *src, int x, int y, int w, int h, const char *tag)
{
	VkRect2D rect;

	set_rect(&rect, x, y, w, h);
	return vkr_start_read(&SELF->render, framebuffer_of(src), &rect, tag);
}

static bool read_done(DrawContext *draw, int read)
{
	return vkr_read_done(&SELF->render, read);
}

static bool finish_read(DrawContext *draw, int read, DataFormat format, void *pixels, int pixelStride, bool *interrupted)
{
	return vkr_finish_read(&SELF->render, read, format, (u8 *)pixels, pixelStride, interrupted);
}

static void framebuffer_size(DrawContext *draw, DrawFramebuffer *fbo, int *w, int *h)
{
	*w = fbo ? fbo->width : (int)vulkan_backbuffer_width(SELF->vulkan);
	*h = fbo ? fbo->height : (int)vulkan_backbuffer_height(SELF->vulkan);
}

/* ---- Binding ---- */

/* p may be NULL, as may what was there. */
#define REBIND(slot, p) \
	do \
	{ \
		if (p) \
			draw_addref(&(p)->base); \
		if (slot) \
			draw_release(&(slot)->base); \
		(slot) = (p); \
	} while (0)

static void bind_target(DrawContext *draw, DrawFramebuffer *fbo, const RenderPassInfo *rp, const char *tag)
{
	vk_framebuffer_t *fb = (vk_framebuffer_t *)fbo;

	vkr_bind_target(&SELF->render, framebuffer_of(fbo), rp, tag);
	REBIND(SELF->framebuffer, fb);
}

static void bind_framebuffer_texture(DrawContext *draw, DrawFramebuffer *fbo, int binding, int aspect, int layer)
{
	vk_texture_t *none = NULL;

	REBIND(SELF->textures[binding], none);
	SELF->views[binding] = vkr_framebuffer_texture(&SELF->render, framebuffer_of(fbo),
		aspect == DRAW_ASPECT_DEPTH ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT, layer);
}

static void bind_texture(DrawContext *draw, int slot, DrawTexture *texture, bool array)
{
	vk_texture_t *t = (vk_texture_t *)texture;
	const VulkanTexture *view = t ? &t->texture : get_null_texture(draw);

	REBIND(SELF->textures[slot], t);
	SELF->views[slot] = array ? view->array_view : view->view;
}

static void bind_native_texture(DrawContext *draw, int slot, void *texture)
{
	vk_texture_t *none = NULL;

	REBIND(SELF->textures[slot], none);
	SELF->views[slot] = *(const VkImageView *)texture;
}

static void bind_sampler(DrawContext *draw, int slot, DrawSampler *sampler)
{
	vk_sampler_t *s = (vk_sampler_t *)sampler;

	REBIND(SELF->samplers[slot], s);
}

static void bind_pipeline(DrawContext *draw, DrawPipeline *pipeline)
{
	vk_pipeline_t *p = (vk_pipeline_t *)pipeline;

	REBIND(SELF->pipeline, p);
}

static void set_uniforms(DrawContext *draw, const void *ub, size_t size)
{
	vk_pipeline_t *p = SELF->pipeline;

	memcpy(p->uniforms, ub, MIN(size, p->uniform_size));
}

static void set_scissor(DrawContext *draw, int left, int top, int width, int height)
{
	vkr_set_scissor(&SELF->render, left, top, width, height);
}

static void set_viewport(DrawContext *draw, const DrawViewport *viewport)
{
	VkViewport v;

	v.x = viewport->TopLeftX;
	v.y = viewport->TopLeftY;
	v.width = viewport->Width;
	v.height = viewport->Height;
	v.minDepth = viewport->MinDepth;
	v.maxDepth = viewport->MaxDepth;
	vkr_set_viewport(&SELF->render, &v);
}

static void set_stencil(DrawContext *draw, u8 refValue, u8 writeMask, u8 compareMask)
{
	SELF->stencil_ref = refValue;
	SELF->stencil_write_mask = writeMask;
	SELF->stencil_compare_mask = compareMask;
}

/* ---- Drawing ---- */

static void draw_now(DrawContext *draw, const void *vertices, int count)
{
	vk_context_t *self = SELF;
	vk_pipeline_t *p = self->pipeline;
	vkr_descriptor_t *d;
	VkBuffer vertex_buffer;
	VkBuffer uniform_buffer;
	u32 vertex_offset;
	u32 uniform_offset;
	u32 set;
	int i;

	if (count <= 0)
		return;
	vertex_offset = vk_push(&self->push, vertices, count * p->stride, 4, &vertex_buffer);
	uniform_offset = vk_push(&self->push, p->uniforms, p->uniform_size, (u32)self->vulkan->props.limits.minUniformBufferOffsetAlignment, &uniform_buffer);
	if (!vertex_buffer || !uniform_buffer || !vkr_bind_pipeline(&self->render, p->pipeline))
		return;
	if (p->stencil)
		vkr_set_stencil(&self->render, self->stencil_write_mask, self->stencil_compare_mask, self->stencil_ref);

	d = vkr_push_descriptors(&self->render, &set);
	d[0].buffer.buffer = uniform_buffer;
	d[0].buffer.offset = 0;
	d[0].buffer.range = p->uniform_size;
	for (i = 0; i < MAX_TEXTURE_SLOTS; i++)
	{
		const bool both = self->views[i] && self->samplers[i];

		d[i + 1].image.view = both ? self->views[i] : VK_NULL_HANDLE;
		d[i + 1].image.sampler = both ? self->samplers[i]->sampler : VK_NULL_HANDLE;
	}
	vkr_draw(&self->render, set, 1, &uniform_offset, vertex_buffer, vertex_offset, VK_NULL_HANDLE, 0, count);
}

static void clear(DrawContext *draw, int aspects, u32 color, float depth, int stencil)
{
	vkr_clear(&SELF->render, color, depth, stencil, to_aspects(aspects));
}

static void invalidate_framebuffer(DrawContext *draw, FBInvalidationStage stage, int aspects)
{
	if (stage == FB_INVALIDATION_LOAD)
		vkr_drop_loads(&SELF->render, to_aspects(aspects));
	else
		vkr_drop_stores(&SELF->render, to_aspects(aspects));
}

/* ---- Frames ---- */

static void begin_frame(DrawContext *draw)
{
	vkr_begin_frame(&SELF->render);
	vk_push_begin_frame(&SELF->push);
}

/* Unbinds stuff, to avoid accidentally relying on it across frames, or on what is deleted */
static void invalidate(DrawContext *draw)
{
	vk_pipeline_t *no_pipeline = NULL;
	vk_texture_t *no_texture = NULL;
	vk_sampler_t *no_sampler = NULL;
	int i;

	REBIND(SELF->pipeline, no_pipeline);
	for (i = 0; i < MAX_TEXTURE_SLOTS; i++)
	{
		REBIND(SELF->textures[i], no_texture);
		REBIND(SELF->samplers[i], no_sampler);
		SELF->views[i] = VK_NULL_HANDLE;
	}
}

static void end_frame(DrawContext *draw)
{
	vkr_finish(&SELF->render);
	invalidate(draw);
}

static void present(DrawContext *draw)
{
	vkr_present(&SELF->render);
	draw->frameCount++;
}

static void set_invalidation_callback(DrawContext *draw, InvalidationCallback callback, void *user)
{
	SELF->render.invalidated = callback;
	SELF->render.invalidated_user = user;
}

static bool draws_held(DrawContext *draw)
{
	return vkr_compiling(&SELF->render);
}

static bool pipelines_pending(DrawContext *draw)
{
	return vkr_pipelines_pending(&SELF->render);
}

static void stop_threads(DrawContext *draw)
{
	vkr_stop_thread(&SELF->render);
}

static void start_threads(DrawContext *draw)
{
	vkr_start_thread(&SELF->render);
}

static void handle_event(DrawContext *draw, DrawEvent event, int width, int height, void *param1, void *param2)
{
	(void)width;
	(void)height;
	(void)param1;
	(void)param2;
	if (event == DRAW_EVENT_LOST_BACKBUFFER)
		vkr_destroy_backbuffers(&SELF->render);
	else if (event == DRAW_EVENT_GOT_BACKBUFFER)
		vkr_create_backbuffers(&SELF->render);
}

/* ---- Video ---- */

static bool video_import(DrawContext *draw)
{
	(void)draw;
	return true;
}

static bool video_begin_access(DrawContext *draw)
{
	if (SELF->render.inside_frame)
		return false;
	begin_frame(draw);
	return true;
}

static void video_end_access(DrawContext *draw, bool temporaryFrame)
{
	if (!temporaryFrame)
		return;
	end_frame(draw);
	present(draw);
}

static DrawTexture *video_import_frame(DrawContext *draw, const video_hw_frame_t *frame)
{
	vk_context_t *self = SELF;
	vk_texture_desc_t d;
	vkr_callback_t step;
	vk_texture_t *t;

	if (frame->api != VIDEO_HW_API_VULKAN || !frame->width || !frame->height || frame->width > 2048 || frame->height > 2048)
		return NULL;
	if (!vk_video_init(&self->video, self->vulkan))
		return NULL;
	t = (vk_texture_t *)calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	draw_object_init(&t->base.object, texture_destroy);
	t->base.width = frame->width;
	t->base.height = frame->height;
	t->base.depth = 1;
	t->base.format = DATA_FORMAT_R8G8B8A8_UNORM;
	memset(&d, 0, sizeof(d));
	d.width = frame->width;
	d.height = frame->height;
	d.depth = 1;
	d.levels = 1;
	d.format = VK_FORMAT_R8G8B8A8_UNORM;
	d.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
	if (!vulkan_texture_create(&t->texture, self->vulkan, &d, VK_IMAGE_LAYOUT_UNDEFINED, VK_NULL_HANDLE, "Video picture") || !vulkan_texture_create(&t->planes, self->vulkan, &d, VK_IMAGE_LAYOUT_UNDEFINED, VK_NULL_HANDLE, "Video planes") || !vk_video_convert(&self->video, frame, &t->texture, &t->planes, &step))
	{
		draw_release(&t->base);
		return NULL;
	}
	vkr_add_callback(&self->render, &step, "Video conversion");
	return &t->base;
}

static bool read_video(DrawContext *draw, const VulkanTexture *t, u8 *pixels, int stride)
{
	bool temporary;

	if (!t->image || !pixels || stride < t->width)
		return false;
	temporary = video_begin_access(draw);
	vkr_read_texture(&SELF->render, t, DATA_FORMAT_R8G8B8A8_UNORM, pixels, stride, "Video CPU access");
	video_end_access(draw, temporary);
	return true;
}

static bool video_read(DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride)
{
	return texture && read_video(draw, &((vk_texture_t *)texture)->texture, pixels, stride);
}

static bool video_read_planes(DrawContext *draw, DrawTexture *texture, u8 *pixels, int stride)
{
	return texture && read_video(draw, &((vk_texture_t *)texture)->planes, pixels, stride);
}

static bool video_defer_close(DrawContext *draw, void (*close)(void *decoder), void *decoder)
{
	if (!close || !decoder)
		return false;
	vulkan_delete_by(SELF->vulkan, close, decoder);
	return true;
}

/* ---- What the device can do ---- */

static u32 format_support(DrawContext *draw, DataFormat format)
{
	const u32 known = 0x80000000u;
	const VkFormatFeatureFlags blit = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT;
	VkFormatProperties props;
	u32 flags = known;

	if (SELF->formats[format])
		return SELF->formats[format] & ~known;
	vkGetPhysicalDeviceFormatProperties(SELF->vulkan->gpu, to_vulkan(format), &props);
	if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)
		flags |= FMT_RENDERTARGET;
	if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
		flags |= FMT_DEPTHSTENCIL;
	if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)
		flags |= FMT_TEXTURE;
	if (props.bufferFeatures & VK_FORMAT_FEATURE_VERTEX_BUFFER_BIT)
		flags |= FMT_INPUTLAYOUT;
	if ((props.optimalTilingFeatures & blit) == blit)
		flags |= FMT_BLIT;
	if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT)
		flags |= FMT_STORAGE_IMAGE;
	SELF->formats[format] = flags;
	return flags & ~known;
}

/* part is in lower case. */
static bool name_has(const char *name, const char *part)
{
	for (; *name; name++)
	{
		size_t i;

		for (i = 0; part[i] && tolower((unsigned char)name[i]) == part[i]; i++)
			;
		if (!part[i])
			return true;
	}
	return false;
}

static int find_vendor(const VkPhysicalDeviceProperties *props)
{
	switch (props->vendorID)
	{
	case VULKAN_VENDOR_AMD:
		return DRAW_VENDOR_AMD;
	case VULKAN_VENDOR_ARM:
		return DRAW_VENDOR_ARM;
	case VULKAN_VENDOR_IMGTEC:
		return DRAW_VENDOR_IMGTEC;
	case VULKAN_VENDOR_NVIDIA:
		return DRAW_VENDOR_NVIDIA;
	case VULKAN_VENDOR_QUALCOMM:
		return DRAW_VENDOR_QUALCOMM;
	case VULKAN_VENDOR_INTEL:
		return DRAW_VENDOR_INTEL;
	case VULKAN_VENDOR_APPLE:
		return DRAW_VENDOR_APPLE;
	case VULKAN_VENDOR_MESA:
		return DRAW_VENDOR_MESA;
	default:
		WARN_LOG(LOG_G3D, "Unknown vendor ID %08x", (unsigned)props->vendorID);
		return DRAW_VENDOR_UNKNOWN;
	}
}

static u32 find_bugs(const VkPhysicalDeviceProperties *props)
{
	u32 bugs = 0;

	switch (props->vendorID)
	{
	case VULKAN_VENDOR_QUALCOMM:
		/* Adreno 5xx devices, all known driver versions, fail to discard stencil when depth write is off.
			 * See: https://github.com/hrydgard/ppsspp/pull/11684 */
		if (props->deviceID >= 0x05000000 && props->deviceID < 0x06000000 && props->driverVersion < 0x80180000)
			bugs |= GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_ADRENO;
		/* Color write mask not masking write in certain scenarios with a depth test, see #10421. Known still present on
			 * driver 0x80180000 and Adreno 5xx (possibly more), and working on driver 0x801EA000 and Adreno 620. */
		if (!name_has(props->deviceName, "turnip") && (props->driverVersion < 0x801EA000 || props->deviceID < 0x06000000))
			bugs |= GPU_BUG_COLORWRITEMASK_BROKEN_WITH_DEPTHTEST;
		/* Even by all the rules of the specification for feedback loops, there are artifacts on triangle boundaries. */
		bugs |= GPU_BUG_SUBPASS_FEEDBACK_BROKEN;
		break;
	case VULKAN_VENDOR_AMD:
		/* See issue #10074, and also #10065 (AMD) and #10109 for the choice of the driver version to check for. */
		if (props->driverVersion < 0x00407000)
			bugs |= GPU_BUG_DUAL_SOURCE_BLENDING_BROKEN;
		break;
	case VULKAN_VENDOR_INTEL:
		/* TODO: Re-enable after some driver version */
		bugs |= GPU_BUG_DUAL_SOURCE_BLENDING_BROKEN;
		break;
	case VULKAN_VENDOR_ARM:
		/* These GPUs (up to some certain hardware version?) have a bug where draws where gl_Position.w == .z corrupt the depth
			 * buffer. This is easily worked around by simply scaling Z down a tiny bit when this case is detected.
			 * See: https://github.com/hrydgard/ppsspp/issues/11937 */
		bugs |= GPU_BUG_EQUAL_WZ_CORRUPTS_DEPTH;
		/* Nearly identical to the Adreno bug, see #13833 (Midnight Club map broken) and other issues. It has the additional
			 * caveat that combining depth writes with NEVER depth tests crashes the driver. Reported fixed in major version 40. */
		bugs |= GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_MALI;
		/* This started in driver 31 or 32, fixed in 40. See issue #15661. */
		if (VK_API_VERSION_MAJOR(props->driverVersion) >= 32)
			bugs |= GPU_BUG_MALI_CONSTANT_LOAD_BUG;
		if (props->driverVersion == 0xaa9c4b29)
			bugs |= GPU_BUG_EMPTY_RENDERPASS_BROKEN_MALI;
		/* See #17386. */
		if (vulkan_version_is_hash(props) && (!strcmp(props->deviceName, "Mali-T880") || !strcmp(props->deviceName, "Mali-T860") || !strcmp(props->deviceName, "Mali-T830")))
			bugs |= GPU_BUG_UNIFORM_INDEXING_BROKEN;
		break;
	case VULKAN_VENDOR_IMGTEC:
		/* Not sure about driver versions, so let's just ban, impact is tiny. */
		bugs |= GPU_BUG_PVR_BAD_16BIT_TEXFORMATS;
		break;
	default:
		break;
	}
	return bugs;
}

/* A mask of sample counts, of those that color, depth and stencil all have. Only for reasonably recent and known-good GPUs */
static int find_sample_counts(const VulkanContext *vulkan)
{
	const VkPhysicalDeviceLimits *limits = &vulkan->props.limits;

	if (vulkan->props.vendorID == VULKAN_VENDOR_QUALCOMM && vulkan->props.deviceID < 0x6000000)
	{
		INFO_LOG(LOG_G3D, "Multisampling was disabled due to old driver version (Adreno)");
		return 1;
	}
	/* A very rough heuristic for old ones */
	if (vulkan->props.vendorID == VULKAN_VENDOR_ARM && vulkan_version_is_hash(&vulkan->props))
		return 1;
	if (!vulkan->extensions.KHR_depth_stencil_resolve || !vulkan->extensions.KHR_create_renderpass2)
	{
		INFO_LOG(LOG_G3D, "KHR_depth_stencil_resolve or KHR_create_renderpass2 not supported, disabling multisampling");
		return 1;
	}
	/* Without that, depth textures won't work. There are potential workarounds, but devices without are nearly non-existent
	 * now. */
	if (!(vulkan->resolve.supportedDepthResolveModes & vulkan->resolve.supportedStencilResolveModes & VK_RESOLVE_MODE_SAMPLE_ZERO_BIT))
	{
		INFO_LOG(LOG_G3D, "Not enough depth/stencil resolve modes supported, disabling multisampling");
		return 1;
	}
	/* VkSampleCountFlagBits is arranged correctly for this. */
	return limits->framebufferColorSampleCounts & limits->framebufferDepthSampleCounts & limits->framebufferStencilSampleCounts;
}

static DataFormat depth_format(VkFormat format)
{
	switch (format)
	{
	case VK_FORMAT_D24_UNORM_S8_UINT:
		return DATA_FORMAT_D24_S8;
	case VK_FORMAT_D32_SFLOAT_S8_UINT:
		return DATA_FORMAT_D32F_S8;
	case VK_FORMAT_D16_UNORM_S8_UINT:
		return DATA_FORMAT_D16_S8;
	default:
		return DATA_FORMAT_UNDEFINED;
	}
}

static void find_caps(DeviceCaps *caps, const VulkanContext *vulkan)
{
	const VkPhysicalDeviceFeatures *features = &vulkan->features;
	const VkPhysicalDeviceLimits *limits = &vulkan->props.limits;

	caps->fragmentShaderFullPrecisionFloat = true;
	caps->anisoSupported = features->samplerAnisotropy != 0;
	caps->dualSourceBlend = features->dualSrcBlend != 0;
	caps->depthClampSupported = features->depthClamp != 0;
	caps->maxTextureSize = limits->maxImageDimension2D;
	if (features->shaderClipDistance)
		caps->maxClipDistances = limits->maxClipDistances;
	if (features->shaderCullDistance)
		caps->maxCullDistances = limits->maxCullDistances;
	caps->framebufferBlitSupported = true;
	caps->framebufferCopySupported = true;
	caps->framebufferDepthBlitSupported = vulkan->depth_blit;
	caps->framebufferStencilBlitSupported = vulkan->depth_blit;
	caps->framebufferSeparateDepthCopySupported = true;
	caps->preferredDepthBufferFormat = depth_format(vulkan->depth_format);
	caps->texture3DSupported = true;
	caps->textureDepthSupported = true;
	caps->fragmentShaderDepthWriteSupported = true;
	caps->fragmentShaderStencilWriteSupported = vulkan->extensions.EXT_shader_stencil_export;
	caps->blendMinMaxSupported = true;
	caps->logicOpSupported = features->logicOp != 0;
	caps->samplerLodControl = true;
	caps->provokingVertexLast = vulkan->provoking_last;
	caps->vendor = find_vendor(&vulkan->props);
	/* Enables some things that cut down pipeline counts but may have other costs. */
	caps->verySlowShaderCompiler = caps->vendor == DRAW_VENDOR_IMGTEC;
	caps->multiSampleLevelsMask = find_sample_counts(vulkan);
	INFO_LOG(LOG_G3D, "Multisample levels mask: %d", caps->multiSampleLevelsMask);
	/* Vulkan can do that through input attachments and various extensions, but that's not worth the trouble. */
	caps->framebufferFetchSupported = false;
}

/* ---- The context ---- */

static u64 native_object(DrawContext *draw, DrawNative what, void *object)
{
	vk_context_t *self = SELF;

	switch (what)
	{
	case DRAW_NATIVE_CONTEXT:
		return (u64)(uintptr_t)self->vulkan;
	case DRAW_NATIVE_INIT_COMMANDBUFFER:
		return (u64)(uintptr_t)vkr_init_cmd(&self->render);
	case DRAW_NATIVE_BOUND_TEXTURE0_IMAGEVIEW:
		return (u64)self->views[0];
	case DRAW_NATIVE_BOUND_TEXTURE1_IMAGEVIEW:
		return (u64)self->views[1];
	case DRAW_NATIVE_RENDER_MANAGER:
		return (u64)(uintptr_t)&self->render;
	case DRAW_NATIVE_NULL_IMAGEVIEW:
		return (u64)get_null_texture(draw)->view;
	case DRAW_NATIVE_NULL_IMAGEVIEW_ARRAY:
		return (u64)get_null_texture(draw)->array_view;
	case DRAW_NATIVE_TEXTURE_VIEW:
		return (u64)((const vk_texture_t *)object)->texture.view;
	case DRAW_NATIVE_BOUND_FRAMEBUFFER_COLOR_IMAGEVIEW_ALL_LAYERS:
		return (u64)self->framebuffer->framebuffer->color.array;
	case DRAW_NATIVE_BOUND_FRAMEBUFFER_COLOR_IMAGEVIEW_RT:
		return (u64)vkr_framebuffer_target_view(self->framebuffer->framebuffer);
	case DRAW_NATIVE_THIN3D_PIPELINE_LAYOUT:
		return (u64)(uintptr_t)self->layout;
	case DRAW_NATIVE_FRAMEBUFFER:
		return (u64)(uintptr_t)framebuffer_of((DrawFramebuffer *)object);
	case DRAW_NATIVE_PUSH_POOL:
		return (u64)(uintptr_t)&self->push;
	default:
		ERROR_LOG(LOG_G3D, "Vulkan has no native object %d", (int)what);
		return 0;
	}
}

static void destroy(DrawContext *draw)
{
	vk_context_t *self = SELF;
	vk_framebuffer_t *none = NULL;

	draw_destroy_presets(draw);
	invalidate(draw);
	REBIND(self->framebuffer, none);
	vulkan_texture_free(&self->null_texture);
	vk_video_free(&self->video);
	vk_push_free(&self->push);
	vkr_delete_layout(self->layout);
	vulkan_delete_pipeline_cache(self->vulkan, &self->cache);
	vkr_free(&self->render);
	free(self);
}

static const draw_ops_t ops = {
	destroy, create_sampler, create_shader, create_pipeline, create_texture, create_framebuffer, format_support,
	update_texture, copy_framebuffer, blit_framebuffer, read_framebuffer, framebuffer_size, bind_target,
	bind_framebuffer_texture, bind_texture, bind_native_texture, bind_sampler, bind_pipeline, set_uniforms, set_scissor,
	set_viewport, set_stencil, draw_now, clear, begin_frame, end_frame, present, invalidate,
	set_invalidation_callback, native_object, handle_event,
	invalidate_framebuffer, draws_held, pipelines_pending, NULL, stop_threads, start_threads,
	video_import, video_begin_access, video_end_access, video_import_frame, video_read, video_read_planes, video_defer_close,
	start_read, read_done, finish_read
};

DrawContext *T3DCreateVulkanContext(VulkanContext *vulkan, bool useRenderThread)
{
	const VkBufferUsageFlags usage = VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
	vk_context_t *self = (vk_context_t *)calloc(1, sizeof(*self));
	vk_binding_t bindings[1 + MAX_TEXTURE_SLOTS];
	VkPipelineCacheCreateInfo cache;
	DrawContext *draw;
	int i;

	if (!self)
		return NULL;
	draw = &self->base;
	draw->ops = &ops;
	self->vulkan = vulkan;
	self->stencil_write_mask = 0xff;
	self->stencil_compare_mask = 0xff;
	find_caps(&draw->caps, vulkan);
	draw->bugs = find_bugs(&vulkan->props);
	shader_language_init(&draw->shaderLanguageDesc, GLSL_VULKAN);

	memset(&cache, 0, sizeof(cache));
	cache.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
	if (vkCreatePipelineCache(vulkan->device, &cache, NULL, &self->cache) != VK_SUCCESS)
		self->cache = VK_NULL_HANDLE;
	vk_push_init(&self->push, vulkan, "pushBuffer", 4 * 1024 * 1024, 32, usage);
	bindings[0] = VK_BINDING_DYNAMIC_UNIFORMS_ALL;
	for (i = 0; i < MAX_TEXTURE_SLOTS; i++)
		bindings[1 + i] = VK_BINDING_IMAGE_SAMPLER;
	if (vkr_init(&self->render, vulkan, useRenderThread))
		self->layout = vkr_create_layout(&self->render, bindings, ARRAY_SIZE(bindings), "thin3d");
	if (!self->layout)
	{
		destroy(draw);
		return NULL;
	}
	return draw;
}
