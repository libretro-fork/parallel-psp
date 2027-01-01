/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <stddef.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/LogC.h"
#include "GPU/Common/ShaderBindings.h"
#include "GPU/D3D12/GPU_D3D12.h"

/* What a game pipeline is made of. The shaders are the bank's modules, not
 * their IDs: every ID of a module draws with the same pipeline state. */
typedef struct pipeline_key
{
	pd3d12_game_key_t raster;
	uint32_t vsId;
	uint32_t psId;
	uint32_t vtxFmtId; /* the decoded format; 0 for transformed vertices */
	uint32_t flags; /* bit 0: hardware transform, bit 1: transformed vertices with a second color */
} pipeline_key_t;

/* DXGI_FORMAT values of the decoded vertex components (VertexDecoderCommon.h's DEC_*). */
static const uint8_t dec_formats[] = {
	0, /* DEC_NONE */
	41, /* DEC_FLOAT_1: R32_FLOAT */
	16, /* DEC_FLOAT_2: R32G32_FLOAT */
	6, /* DEC_FLOAT_3: R32G32B32_FLOAT */
	2, /* DEC_FLOAT_4: R32G32B32A32_FLOAT */
	31, /* DEC_S8_3: R8G8B8A8_SNORM */
	13, /* DEC_S16_3: R16G16B16A16_SNORM */
	28, 28, 28, 28, /* DEC_U8_1 to 4: R8G8B8A8_UNORM */
	35, 35, /* DEC_U16_1, 2: R16G16_UNORM */
	11, 11 /* DEC_U16_3, 4: R16G16B16A16_UNORM */
};

static void attribute(pd3d12_attribute_t *attr, int fmt, size_t offset, int location)
{
	attr->location = (uint8_t)location;
	attr->offset = (uint16_t)offset;
	attr->format = dec_formats[fmt];
	attr->pad = 0;
}

static const int needed[] = { ATTR_TEXCOORD, ATTR_NORMAL, ATTR_COLOR0 };

/* As PipelineManagerVulkan.c's decoded_attributes(): an attribute the format has not
 * reads the position, so that every input of the shader has one. */
static unsigned decoded_attributes(pd3d12_attribute_t *attrs, const DecVtxFormat *fmt)
{
	unsigned count = 0, i, j;

	if (fmt->w0fmt != 0)
		attribute(&attrs[count++], fmt->w0fmt, fmt->w0off, ATTR_W1);
	if (fmt->w1fmt != 0)
		attribute(&attrs[count++], fmt->w1fmt, fmt->w1off, ATTR_W2);
	if (fmt->uvfmt != 0)
		attribute(&attrs[count++], fmt->uvfmt, fmt->uvoff, ATTR_TEXCOORD);
	if (fmt->c0fmt != 0)
		attribute(&attrs[count++], fmt->c0fmt, fmt->c0off, ATTR_COLOR0);
	if (fmt->c1fmt != 0)
		attribute(&attrs[count++], fmt->c1fmt, fmt->c1off, ATTR_COLOR1);
	if (fmt->nrmfmt != 0)
		attribute(&attrs[count++], fmt->nrmfmt, fmt->nrmoff, ATTR_NORMAL);
	attribute(&attrs[count++], DEC_FLOAT_3, fmt->posoff, ATTR_POSITION);
	for (i = 0; i < ARRAY_SIZE(needed); i++)
	{
		bool found = false;

		for (j = 0; j < count; j++)
			found |= attrs[j].location == (uint8_t)needed[i];
		if (!found)
			attribute(&attrs[count++], DEC_FLOAT_1, fmt->posoff, needed[i]);
	}
	return count;
}

static unsigned transformed_attributes(pd3d12_attribute_t *attrs, bool color1)
{
	unsigned count = 0;

	attribute(&attrs[count++], DEC_FLOAT_4, offsetof(TransformedVertex, pos), ATTR_POSITION);
	attribute(&attrs[count++], DEC_FLOAT_3, offsetof(TransformedVertex, uv), ATTR_TEXCOORD);
	attribute(&attrs[count++], DEC_U8_4, offsetof(TransformedVertex, color0_32), ATTR_COLOR0);
	if (color1)
		attribute(&attrs[count++], DEC_U8_4, offsetof(TransformedVertex, color1_32), ATTR_COLOR1);
	attribute(&attrs[count++], DEC_FLOAT_1, offsetof(TransformedVertex, fog), ATTR_NORMAL);
	return count;
}

void d3d12_pipelines_init(d3d12_pipelines_t *p, pd3d12_t *device)
{
	p->device = device;
	key_map_init(&p->map, sizeof(pipeline_key_t));
}

void d3d12_pipelines_clear(d3d12_pipelines_t *p)
{
	void *pipeline;
	u32 i = 0;

	while (p->device && (pipeline = key_map_next(&p->map, &i)))
		pd3d12_pipeline_release(p->device, (pd3d12_pipeline_t *)pipeline);
	key_map_clear(&p->map);
}

void d3d12_pipelines_free(d3d12_pipelines_t *p)
{
	d3d12_pipelines_clear(p);
	key_map_free(&p->map);
}

pd3d12_pipeline_t *d3d12_pipeline(d3d12_pipelines_t *p, pd3d12_layout_t *layout, const pd3d12_game_key_t *raster, const DecVtxFormat *decFmt, const d3d12_shader_t *vs, const d3d12_shader_t *fs, bool color1)
{
	pipeline_key_t key;
	pd3d12_attribute_t attrs[PD3D12_KEY_ATTRIBUTES];
	pd3d12_pipeline_t *pipeline;
	unsigned count;

	void **found;
	if (!vs->valid || !fs->valid)
		return NULL;
	memset(&key, 0, sizeof(key));
	key.raster = *raster;
	key.vsId = D3D12_BANK_VS_ID(D3D12_BANK_ID_INDEX(vs->bankId), fs->linkMask);
	key.psId = fs->bankId;
	key.vtxFmtId = decFmt ? decFmt->id : 0;
	key.flags = decFmt ? 1 : color1 ? 2 :
									  0;
	found = key_map_find(&p->map, &key);
	if (found)
		return (pd3d12_pipeline_t *)*found;

	/* A key not seen in this run. Its pipeline state is the device core's: made
	 * at load when an earlier run saw it, here when this is the first time. */
	count = decFmt ? decoded_attributes(attrs, decFmt) : transformed_attributes(attrs, color1);
	pipeline = pd3d12_game_pipeline(p->device, layout, raster, key.vsId, key.psId, attrs, count, decFmt ? decFmt->stride : (unsigned)sizeof(TransformedVertex));
	if (!pipeline)
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": no pipeline for bank modules %u and %u", D3D12_BANK_ID_INDEX(key.vsId), D3D12_BANK_ID_INDEX(key.psId));
	/* (kept if it failed too, so that it is tried and reported once) */
	if (!key_map_add(&p->map, &key, pipeline) && pipeline)
	{
		pd3d12_pipeline_release(p->device, pipeline);
		return NULL;
	}
	return pipeline;
}
