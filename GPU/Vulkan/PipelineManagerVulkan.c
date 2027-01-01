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

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>
#include <file/file_path.h>
#include <streams/file_stream.h>

#include "GPU/Vulkan/GPU_Vulkan.h"

#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/GPUState.h"

typedef char raster_key_has_no_padding[sizeof(vk_raster_key_t) == 8 ? 1 : -1];
typedef char key_has_no_padding[sizeof(vk_pipeline_key_t) == 32 ? 1 : -1];

void vk_pipelines_init(vk_pipelines_t *p, DrawContext *draw)
{
	VkPipelineCacheCreateInfo info;

	if (!p->map.key_size)
		key_map_init(&p->map, sizeof(vk_pipeline_key_t));
	p->render = (vk_render_manager_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
	if (vkCreatePipelineCache(p->render->vulkan->device, &info, NULL, &p->cache) != VK_SUCCESS)
		p->cache = VK_NULL_HANDLE;
}

void vk_pipelines_clear(vk_pipelines_t *p)
{
	void *pipeline;
	u32 at = 0;

	while ((pipeline = key_map_next(&p->map, &at)))
		vkr_delete_pipeline((vkr_pipeline_t *)pipeline);
	key_map_clear(&p->map);
}

void vk_pipelines_device_lost(vk_pipelines_t *p)
{
	vk_pipelines_clear(p);
	if (p->render)
		vulkan_delete_pipeline_cache(p->render->vulkan, &p->cache);
	p->render = NULL;
}

void vk_pipelines_free(vk_pipelines_t *p)
{
	vk_pipelines_device_lost(p);
	key_map_free(&p->map);
}

void vk_pipelines_drop_multisampled(vk_pipelines_t *p)
{
	void *pipeline;
	u32 at = 0;

	while ((pipeline = key_map_next(&p->map, &at)))
		vkr_drop_multisampled((vkr_pipeline_t *)pipeline);
}

/* ---- Making them ---- */

static void add_attribute(vkr_pipeline_desc_t *d, int location, int format, int offset)
{
	static const u8 formats[] = {
		VK_FORMAT_UNDEFINED, /* DEC_NONE */
		VK_FORMAT_R32_SFLOAT, /* DEC_FLOAT_1 */
		VK_FORMAT_R32G32_SFLOAT, /* DEC_FLOAT_2 */
		VK_FORMAT_R32G32B32_SFLOAT, /* DEC_FLOAT_3 */
		VK_FORMAT_R32G32B32A32_SFLOAT, /* DEC_FLOAT_4 */
		VK_FORMAT_R8G8B8A8_SNORM, /* DEC_S8_3 */
		VK_FORMAT_R16G16B16A16_SNORM, /* DEC_S16_3 */
		VK_FORMAT_R8G8B8A8_UNORM, /* DEC_U8_1 */
		VK_FORMAT_R8G8B8A8_UNORM, /* DEC_U8_2 */
		VK_FORMAT_R8G8B8A8_UNORM, /* DEC_U8_3 */
		VK_FORMAT_R8G8B8A8_UNORM, /* DEC_U8_4 */
		VK_FORMAT_R16G16_UNORM, /* DEC_U16_1 */
		VK_FORMAT_R16G16_UNORM, /* DEC_U16_2 */
		VK_FORMAT_R16G16B16A16_UNORM, /* DEC_U16_3 */
		VK_FORMAT_R16G16B16A16_UNORM /* DEC_U16_4 */
	};
	VkVertexInputAttributeDescription *a = &d->attributes[d->attribute_count];

	if (format == DEC_NONE)
		return;
	a->location = location;
	a->binding = 0;
	a->format = (VkFormat)formats[format];
	a->offset = offset;
	d->attribute_count++;
}

static void decoded_attributes(vkr_pipeline_desc_t *d, const DecVtxFormat *f)
{
	size_t i;
	int n;
	/* The shaders declare these even if they have no use for them. */
	static const u8 always[] = { ATTR_TEXCOORD, ATTR_NORMAL, ATTR_COLOR0 };

	add_attribute(d, ATTR_W1, f->w0fmt, f->w0off);
	add_attribute(d, ATTR_W2, f->w1fmt, f->w1off);
	add_attribute(d, ATTR_TEXCOORD, f->uvfmt, f->uvoff);
	add_attribute(d, ATTR_COLOR0, f->c0fmt, f->c0off);
	add_attribute(d, ATTR_COLOR1, f->c1fmt, f->c1off);
	add_attribute(d, ATTR_NORMAL, f->nrmfmt, f->nrmoff);
	add_attribute(d, ATTR_POSITION, DEC_FLOAT_3, f->posoff);
	for (i = 0; i < ARRAY_SIZE(always); i++)
	{
		for (n = 0; n < d->attribute_count && d->attributes[n].location != always[i]; n++)
			;
		if (n == d->attribute_count)
			add_attribute(d, always[i], DEC_FLOAT_1, f->posoff);
	}
	d->stride = f->stride;
}

static void transformed_attributes(vkr_pipeline_desc_t *d, bool color1)
{
	add_attribute(d, ATTR_POSITION, DEC_FLOAT_4, offsetof(TransformedVertex, x));
	add_attribute(d, ATTR_TEXCOORD, DEC_FLOAT_3, offsetof(TransformedVertex, u));
	add_attribute(d, ATTR_COLOR0, DEC_U8_4, offsetof(TransformedVertex, color0_32));
	if (color1)
		add_attribute(d, ATTR_COLOR1, DEC_U8_4, offsetof(TransformedVertex, color1_32));
	add_attribute(d, ATTR_NORMAL, DEC_FLOAT_1, offsetof(TransformedVertex, fog));
	d->stride = sizeof(TransformedVertex);
}

static bool is_constant(u32 factor)
{
	return factor >= VK_BLEND_FACTOR_CONSTANT_COLOR && factor <= VK_BLEND_FACTOR_ONE_MINUS_CONSTANT_ALPHA;
}

static void apply_key(vkr_pipeline_desc_t *d, const vk_raster_key_t *k)
{
	d->topology = (VkPrimitiveTopology)k->topology;
	d->cull = k->cullMode;
	d->depth_clamp = k->depthClampEnable;
	d->blend.colorWriteMask = k->colorWriteMask;
	if (k->blendEnable)
	{
		d->blend.blendEnable = VK_TRUE;
		d->blend.colorBlendOp = (VkBlendOp)k->blendOpColor;
		d->blend.alphaBlendOp = (VkBlendOp)k->blendOpAlpha;
		d->blend.srcColorBlendFactor = (VkBlendFactor)k->srcColor;
		d->blend.srcAlphaBlendFactor = (VkBlendFactor)k->srcAlpha;
		d->blend.dstColorBlendFactor = (VkBlendFactor)k->destColor;
		d->blend.dstAlphaBlendFactor = (VkBlendFactor)k->destAlpha;
		if (is_constant(k->srcColor) || is_constant(k->srcAlpha) || is_constant(k->destColor) || is_constant(k->destAlpha))
			d->uses |= VKR_USES_BLEND_COLOR;
	}
	d->logic_op = k->logicOpEnable;
	d->logic = k->logicOpEnable ? (VkLogicOp)k->logicOp : VK_LOGIC_OP_COPY;
	if (k->depthTestEnable)
	{
		d->depth_test = true;
		d->depth_op = (VkCompareOp)k->depthCompareOp;
		d->depth_write = k->depthWriteEnable;
		d->uses |= VKR_USES_DEPTH_STENCIL;
	}
	if (k->stencilTestEnable)
	{
		d->stencil_test = true;
		d->stencil.compareOp = (VkCompareOp)k->stencilCompareOp;
		d->stencil.passOp = (VkStencilOp)k->stencilPassOp;
		d->stencil.failOp = (VkStencilOp)k->stencilFailOp;
		d->stencil.depthFailOp = (VkStencilOp)k->stencilDepthFailOp;
		d->uses |= VKR_USES_DEPTH_STENCIL;
	}
}

static vkr_pipeline_t *create(const vk_pipelines_t *p, vk_shaders_t *s, vkr_layout_t *layout, const vk_pipeline_key_t *key, const DecVtxFormat *format,
	u32 types, int samples_level, bool later)
{
	const vk_stage_t *vs = vk_vertex_stage(s, key->vs);
	const vk_stage_t *fs = vk_fragment_stage(s, key->fs);
	vkr_pipeline_desc_t desc;
	char tag[64];

	if (!vs || !fs || !vs->shader || !fs->shader)
	{
		ERROR_LOG(LOG_G3D, "No pipeline without its %s shader", vs && vs->shader ? "fragment" : "vertex");
		return NULL;
	}
	memset(&desc, 0, sizeof(desc));
	desc.cache = p->cache;
	desc.layout = layout;
	desc.vs = vs->shader;
	desc.fs = fs->shader;
	if (fs->flags & FRAGMENT_SHADER_USES_DISCARD)
		desc.uses |= VKR_USES_DISCARD;
	apply_key(&desc, &key->raster);
	if (key->hardware)
		decoded_attributes(&desc, format);
	else
		transformed_attributes(&desc, shader_id_bit(key->vs, VS_BIT_LMODE));
	snprintf(tag, sizeof(tag), "game VS %08x%08x FS %08x%08x", (u32)(key->vs >> 32), (u32)key->vs, (u32)(key->fs >> 32), (u32)key->fs);
	return vkr_create_pipeline(p->render, &desc, types, vkr_samples(samples_level), later, tag);
}

vkr_pipeline_t *vk_pipeline(vk_pipelines_t *p, vk_shaders_t *s, vkr_layout_t *layout, const vk_raster_key_t *raster, const DecVtxFormat *format,
	VShaderID vs, FShaderID fs, int samples_level)
{
	vk_pipeline_key_t key;
	vkr_pipeline_t *pipeline;

	void **found;

	key.raster = *raster;
	key.vs = vs;
	key.fs = fs;
	key.format = format ? format->id : 0;
	key.hardware = format != NULL;
	found = key_map_find(&p->map, &key);
	if (found)
		return (vkr_pipeline_t *)*found;
	pipeline = create(p, s, layout, &key, format, 0, samples_level, false);
	if (!key_map_add(&p->map, &key, pipeline))
	{
		vkr_delete_pipeline(pipeline);
		return NULL;
	}
	return pipeline;
}

/* ---- The shader cache ----
 * The IDs of the shaders and the keys of the pipelines that were used. At the next start of the game all of them are made
 * before it draws. */

enum
{
	CACHE_VERSION = 63,
	CACHE_MAX_COUNT = 1 << 20 /* of each. More than that is damage. */
};
#define CACHE_MAGIC 0xff51f420u
/* There was SPIR-V here once. */
#define SPIRV_MAGIC 0x43565053u
#define SPIRV_VERSION 3

typedef struct cache_header
{
	u32 magic;
	u32 version;
	u32 use_flags;
	u32 zero;
	u32 vertex_count;
	u32 fragment_count;
	u32 no_geometry;
	u32 spirv_magic;
	u32 spirv_version;
	u32 no_spirv;
} cache_header_t;

/* Then the IDs, a u32 with the number of pipelines, and these */
typedef struct cache_pipeline
{
	vk_raster_key_t raster;
	VShaderID vs;
	FShaderID fs;
	u64 no_geometry;
	u32 format;
	u32 types; /* vkr_pipeline_types() */
	u64 hardware;
} cache_pipeline_t;
typedef char cache_pipeline_has_no_padding[sizeof(cache_pipeline_t) == 48 ? 1 : -1];

static u64 read_id(const u8 *from)
{
	u64 id;

	memcpy(&id, from, sizeof(id));
	return id;
}

static void load_pipeline(vk_pipelines_t *p, vk_shaders_t *s, vkr_layout_t *layout, int samples_level, const cache_pipeline_t *c)
{
	vk_pipeline_key_t key;
	vkr_pipeline_t *pipeline;
	DecVtxFormat format;
	u32 types = c->types;
	int type;

	if (c->raster.topology == VK_PRIMITIVE_TOPOLOGY_POINT_LIST || c->raster.topology == VK_PRIMITIVE_TOPOLOGY_LINE_LIST)
		return;
	/* Without multisampling, these would be invalid. */
	if (samples_level == 0)
	{
		for (type = 0; type < VKR_PASS_BACKBUFFER; type++)
			if (type & VKR_PASS_MULTISAMPLE)
				types &= ~(1u << type);
	}
	key.raster = c->raster;
	key.vs = c->vs;
	key.fs = c->fs;
	key.hardware = (u8)c->hardware != 0;
	key.format = key.hardware ? c->format : 0;
	if (key_map_find(&p->map, &key))
		return;
	dec_vtx_format_from_id(&format, c->format);
	pipeline = create(p, s, layout, &key, &format, types, samples_level, true);
	if (pipeline && !key_map_add(&p->map, &key, pipeline))
		vkr_delete_pipeline(pipeline);
}

static bool load_all(vk_pipelines_t *p, vk_shaders_t *s, vkr_layout_t *layout, int samples_level, const u8 *data, size_t size)
{
	cache_header_t header;
	cache_pipeline_t c;

	u32 count, i;

	if (size < sizeof(header) + sizeof(count))
		return false;
	memcpy(&header, data, sizeof(header));
	if (header.magic != CACHE_MAGIC || header.version != CACHE_VERSION || header.spirv_magic != SPIRV_MAGIC || header.spirv_version != SPIRV_VERSION || header.no_spirv)
	{
		WARN_LOG(LOG_G3D, "The shader cache is of another version");
		return false;
	}
	data += sizeof(header);
	size -= sizeof(header) + sizeof(count);
	if (header.vertex_count > CACHE_MAX_COUNT || header.fragment_count > CACHE_MAX_COUNT || size < (header.vertex_count + header.fragment_count) * sizeof(u64))
	{
		ERROR_LOG(LOG_G3D, "The shader cache is damaged");
		return false;
	}
	/* This can simply be a result of everUsedEqualDepth having been flipped to true in the previous run. */
	if (header.use_flags != gstate_c_use_flags())
		WARN_LOG(LOG_G3D, "The shader cache is for features %08x, not %08x", header.use_flags, gstate_c_use_flags());
	else
		gstate_c.useFlagsChanged = false; /* They are made for these. */

	for (i = 0; i < header.vertex_count; i++, data += sizeof(u64))
		vk_vertex_stage(s, read_id(data));
	for (i = 0; i < header.fragment_count; i++, data += sizeof(u64))
		vk_fragment_stage(s, read_id(data));
	size -= (header.vertex_count + header.fragment_count) * sizeof(u64);

	memcpy(&count, data, sizeof(count));
	data += sizeof(count);
	if (count > size / sizeof(c))
	{
		ERROR_LOG(LOG_G3D, "The shader cache is cut off");
		count = (u32)(size / sizeof(c));
	}
	for (i = 0; i < count; i++, data += sizeof(c))
	{
		memcpy(&c, data, sizeof(c));
		load_pipeline(p, s, layout, samples_level, &c);
	}
	vkr_compile_queued(p->render);
	NOTICE_LOG(LOG_G3D, "From the shader cache: %u vertex and %u fragment shaders, %u pipelines", header.vertex_count, header.fragment_count, count);
	return true;
}

bool vk_cache_load(vk_pipelines_t *p, vk_shaders_t *s, vkr_layout_t *layout, int samples_level, const char *path)
{
	void *data = NULL;
	int64_t size = 0;
	bool ok;

	if (!path_is_valid(path) || !filestream_read_file(path, &data, &size))
		return false;
	ok = load_all(p, s, layout, samples_level, (const u8 *)data, (size_t)size);
	free(data);
	/* One that is no good is in the way. */
	if (!ok)
		filestream_delete(path);
	return ok;
}

static u8 *save_ids(u8 *to, const key_map_t *map)
{
	const vk_stage_t *stage;
	u32 at = 0;

	while ((stage = (const vk_stage_t *)key_map_next(map, &at)))
	{
		memcpy(to, &stage->id, sizeof(stage->id));
		to += sizeof(stage->id);
	}
	return to;
}

void vk_cache_save(const vk_pipelines_t *p, const vk_shaders_t *s, const char *path)
{
	const size_t size = sizeof(cache_header_t) + (s->vertex.count + s->fragment.count) * sizeof(u64) + sizeof(u32) + p->map.count * sizeof(cache_pipeline_t);
	u8 *data = (u8 *)malloc(size);
	const void *pipeline;
	cache_header_t header;
	u32 count = 0;
	u32 at = 0;

	u8 *to, *count_at;

	if (!data)
		return;
	memset(&header, 0, sizeof(header));
	header.magic = CACHE_MAGIC;
	header.version = CACHE_VERSION;
	header.use_flags = gstate_c_use_flags();
	header.vertex_count = s->vertex.count;
	header.fragment_count = s->fragment.count;
	header.spirv_magic = SPIRV_MAGIC;
	header.spirv_version = SPIRV_VERSION;
	memcpy(data, &header, sizeof(header));
	to = save_ids(data + sizeof(header), &s->vertex);
	to = save_ids(to, &s->fragment);
	count_at = to;
	to += sizeof(count);
	while ((pipeline = key_map_next(&p->map, &at)))
	{
		vk_pipeline_key_t key;
		cache_pipeline_t c;

		memcpy(&key, key_map_key(&p->map, at), sizeof(key));
		memset(&c, 0, sizeof(c));
		c.raster = key.raster;
		c.vs = key.vs;
		c.fs = key.fs;
		c.format = key.format;
		c.types = vkr_pipeline_types((const vkr_pipeline_t *)pipeline);
		c.hardware = key.hardware;
		memcpy(to, &c, sizeof(c));
		to += sizeof(c);
		count++;
	}
	memcpy(count_at, &count, sizeof(count));
	if (filestream_write_file(path, data, to - data))
		NOTICE_LOG(LOG_G3D, "Saved %u vertex and %u fragment shaders, %u pipelines", header.vertex_count, header.fragment_count, count);
	else
		ERROR_LOG(LOG_G3D, "Failed to write the shader cache, disk full?");
	free(data);
}
