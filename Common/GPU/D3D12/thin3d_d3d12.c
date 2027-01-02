/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* thin3d on Direct3D 12. The device work is Common/GPU/D3D12/psp_d3d12.c; the shaders come from the
 * Direct3D 12 shader bank, matched by their Vulkan GLSL source. */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#ifdef HAVE_DEKO3D
#include "Common/GPU/Deko3D/d3d12_values.h"
#else
#include "Common/CommonWindows.h"
#include <d3d12.h>
#endif

#include "Common/LogC.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "Common/GPU/D3D12/D3D12ShaderBank.h"
#include "Common/GPU/D3D12/psp_d3d12.h"

/* The layout of every pipeline, as Vulkan's (thin3d_vulkan.c): the uniform block at binding 0, combined
 * image samplers at 1 to 3 of set 0, and the bank's block of specialization words */
enum
{
	PARAM_UNIFORMS = 0,
	PARAM_TEXTURE0 = 1,
	PARAM_SAMPLER0 = PARAM_TEXTURE0 + MAX_TEXTURE_SLOTS,
	PARAM_SPEC = PARAM_SAMPLER0 + MAX_TEXTURE_SLOTS,
	PARAM_COUNT
};

/* The software renderer makes a texture a frame: as many are kept for the next one (the device keeps
 * the texture itself the same way). */
#define TEXTURE_POOL 8

/* Stencil masks that a pipeline is drawn with: one bit each for the stencil upload, all, and then some */
#define MAX_VARIANTS 16

typedef struct d3d12_context d3d12_context_t;

typedef struct d3d12_sampler
{
	DrawSampler base;
	unsigned id;
} d3d12_sampler_t;

/* A module of the bank, and what its source set the specialization constants to */
typedef struct d3d12_shader
{
	DrawShader base;
	u32 index;
	int numSpecs;
	builtin_spec_t specs[1];   /* as many as there are */
} d3d12_shader_t;

typedef struct d3d12_texture
{
	DrawTexture base;
	d3d12_context_t *ctx;
	pd3d12_texture_t *texture;
} d3d12_texture_t;

typedef struct d3d12_framebuffer
{
	DrawFramebuffer base;
	pd3d12_t *device;
	pd3d12_texture_t *color;
	pd3d12_texture_t *depth;
} d3d12_framebuffer_t;

/* Direct3D 12 keeps the stencil masks in the pipeline state: a pipeline that tests stencil has one for
 * each pair of masks it is drawn with. Those that the stencil upload uses are made with the pipeline. */
typedef struct d3d12_pipeline
{
	DrawPipeline base;
	pd3d12_t *device;
	pd3d12_pipeline_desc_t desc;
	struct
	{
		pd3d12_pipeline_t *state;
		u8 writeMask;
		u8 compareMask;
	} variants[MAX_VARIANTS];
	int numVariants;
	u32 words[D3D12_BANK_SPEC_WORDS];
	unsigned stride;
	pd3d12_attribute_t attributes[PD3D12_KEY_ATTRIBUTES];
} d3d12_pipeline_t;

struct d3d12_context
{
	DrawContext base;
	pd3d12_t *device;
	pd3d12_layout_t *layout;
	InvalidationCallback invalidation;
	void *invalidationUser;
	d3d12_pipeline_t *pipeline;
	u8 stencilWriteMask;
	u8 stencilCompareMask;
	int backbufferWidth;
	int backbufferHeight;
	bool warnedShader;
	d3d12_texture_t *pool[TEXTURE_POOL];
	int pooled;
};

#define SELF ((d3d12_context_t *)draw)

static DXGI_FORMAT format_to_dxgi(DataFormat format)
{
	switch (format)
	{
	case DATA_FORMAT_R32_FLOAT: return DXGI_FORMAT_R32_FLOAT;
	case DATA_FORMAT_R32G32_FLOAT: return DXGI_FORMAT_R32G32_FLOAT;
	case DATA_FORMAT_R32G32B32_FLOAT: return DXGI_FORMAT_R32G32B32_FLOAT;
	case DATA_FORMAT_R32G32B32A32_FLOAT: return DXGI_FORMAT_R32G32B32A32_FLOAT;
	case DATA_FORMAT_A4R4G4B4_UNORM_PACK16: return DXGI_FORMAT_B4G4R4A4_UNORM;
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: return DXGI_FORMAT_B5G5R5A1_UNORM;
	case DATA_FORMAT_R5G6B5_UNORM_PACK16: return DXGI_FORMAT_B5G6R5_UNORM;
	case DATA_FORMAT_R8_UNORM: return DXGI_FORMAT_R8_UNORM;
	case DATA_FORMAT_R8G8_UNORM: return DXGI_FORMAT_R8G8_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	case DATA_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DATA_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	case DATA_FORMAT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
	case DATA_FORMAT_R16_FLOAT: return DXGI_FORMAT_R16_FLOAT;
	case DATA_FORMAT_R16G16_FLOAT: return DXGI_FORMAT_R16G16_FLOAT;
	case DATA_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	case DATA_FORMAT_D24_S8: return DXGI_FORMAT_D24_UNORM_S8_UINT;
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK: return DXGI_FORMAT_BC1_UNORM;
	case DATA_FORMAT_BC2_UNORM_BLOCK: return DXGI_FORMAT_BC2_UNORM;
	case DATA_FORMAT_BC3_UNORM_BLOCK: return DXGI_FORMAT_BC3_UNORM;
	case DATA_FORMAT_BC4_UNORM_BLOCK: return DXGI_FORMAT_BC4_UNORM;
	case DATA_FORMAT_BC5_UNORM_BLOCK: return DXGI_FORMAT_BC5_UNORM;
	case DATA_FORMAT_BC7_UNORM_BLOCK: return DXGI_FORMAT_BC7_UNORM;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

static const u8 blend_factors[] =
{
	D3D12_BLEND_ZERO, D3D12_BLEND_ONE,
	D3D12_BLEND_SRC_COLOR, D3D12_BLEND_INV_SRC_COLOR,
	D3D12_BLEND_DEST_COLOR, D3D12_BLEND_INV_DEST_COLOR,
	D3D12_BLEND_SRC_ALPHA, D3D12_BLEND_INV_SRC_ALPHA,
	D3D12_BLEND_DEST_ALPHA, D3D12_BLEND_INV_DEST_ALPHA,
	D3D12_BLEND_BLEND_FACTOR, D3D12_BLEND_INV_BLEND_FACTOR,
	D3D12_BLEND_BLEND_FACTOR, D3D12_BLEND_INV_BLEND_FACTOR,
	D3D12_BLEND_SRC1_COLOR, D3D12_BLEND_INV_SRC1_COLOR,
	D3D12_BLEND_SRC1_ALPHA, D3D12_BLEND_INV_SRC1_ALPHA
};

static const u8 wraps[] =
{
	D3D12_TEXTURE_ADDRESS_MODE_WRAP,
	D3D12_TEXTURE_ADDRESS_MODE_MIRROR,
	D3D12_TEXTURE_ADDRESS_MODE_CLAMP,
	D3D12_TEXTURE_ADDRESS_MODE_BORDER
};

static const u8 topologies[] =
{
	D3D_PRIMITIVE_TOPOLOGY_POINTLIST,
	D3D_PRIMITIVE_TOPOLOGY_LINELIST,
	D3D_PRIMITIVE_TOPOLOGY_LINESTRIP,
	D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
	D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
	D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST  /* There are no fans. */
};

static void color_to_floats(u32 color, float *rgba)
{
	rgba[0] = (float)(color & 0xff) * (1.0f / 255.0f);
	rgba[1] = (float)((color >> 8) & 0xff) * (1.0f / 255.0f);
	rgba[2] = (float)((color >> 16) & 0xff) * (1.0f / 255.0f);
	rgba[3] = (float)(color >> 24) * (1.0f / 255.0f);
}

static u32 format_support(DrawContext *draw, DataFormat format)
{
	const DXGI_FORMAT dxgi = format_to_dxgi(format);
	u32 support = 0;
	unsigned bits;

	if (dxgi == DXGI_FORMAT_UNKNOWN)
		return 0;
	bits = pd3d12_format_support(SELF->device, dxgi);
	if (bits & PD3D12_FMT_TEXTURE)
		support |= FMT_TEXTURE;
	if (bits & PD3D12_FMT_RENDER_TARGET)
		support |= FMT_RENDERTARGET;
	if (bits & PD3D12_FMT_DEPTH)
		support |= FMT_DEPTHSTENCIL;
	if (bits & PD3D12_FMT_VERTEX)
		support |= FMT_INPUTLAYOUT;
	return support;
}

/* ---- Samplers and shaders ---- */

static void object_free(DrawObject *object)
{
	free(object);
}

static DrawSampler *create_sampler(DrawContext *draw, const SamplerStateDesc *desc)
{
	d3d12_sampler_t *s = (d3d12_sampler_t *)calloc(1, sizeof(*s));
	pd3d12_sampler_desc_t sd;

	if (!s)
		return NULL;
	draw_object_init(&s->base.object, object_free);
	memset(&sd, 0, sizeof(sd));
	if (desc->maxAniso > 1.0f)
	{
		sd.filter = D3D12_FILTER_ANISOTROPIC;
		sd.aniso = (uint8_t)(desc->maxAniso > 16.0f ? 16.0f : desc->maxAniso);
	}
	else
		sd.filter = (uint8_t)((desc->minFilter == DRAW_FILTER_LINEAR ? 0x10 : 0) | (desc->magFilter == DRAW_FILTER_LINEAR ? 0x4 : 0)
			| (desc->mipFilter == DRAW_FILTER_LINEAR ? 0x1 : 0));
	if (desc->shadowCompareEnabled)
	{
		sd.filter |= 0x80;
		sd.compare = (uint8_t)(desc->shadowCompareFunc + 1);
	}
	sd.address[0] = wraps[desc->wrapU];
	sd.address[1] = wraps[desc->wrapV];
	sd.address[2] = wraps[desc->wrapW];
	sd.border = desc->borderColor == DRAW_BORDER_OPAQUE_BLACK ? 1 : desc->borderColor == DRAW_BORDER_OPAQUE_WHITE ? 2 : 0;
	sd.max_lod = 1000.0f;
	s->id = pd3d12_sampler(SELF->device, &sd);
	return &s->base;
}

static DrawShader *create_shader(DrawContext *draw, ShaderStage stage, ShaderLanguage language, const char *code, const char *tag)
{
	const u32 bankStage = stage == SHADER_STAGE_VERTEX ? D3D12_BANK_STAGE_VERTEX : D3D12_BANK_STAGE_PIXEL;
	const d3d12_bank_entry_t *entry = NULL;
	builtin_shader_match_t match;
	d3d12_shader_t *s;

	if (language == GLSL_VULKAN && (stage == SHADER_STAGE_VERTEX || stage == SHADER_STAGE_FRAGMENT)
		&& builtin_shader_find(bankStage, code, &match))
		entry = d3d12_bank_entry(match.index);
	if (!entry || entry->count == 0)
	{
		/* Nothing compiles shaders here: one that isn't in the bank there is not. */
		if (!SELF->warnedShader)
			ERROR_LOG(LOG_G3D, PD3D12_NAME ": shader '%s' is not in the shader bank", tag ? tag : "");
		SELF->warnedShader = true;
		return NULL;
	}
	s = (d3d12_shader_t *)calloc(1, sizeof(*s) + match.spec_count * sizeof(s->specs[0]));
	if (!s)
		return NULL;
	draw_object_init(&s->base.object, object_free);
	s->base.stage = stage;
	s->index = match.index;
	s->numSpecs = match.spec_count;
	memcpy(s->specs, match.specs, match.spec_count * sizeof(s->specs[0]));
	return &s->base;
}

/* Where the bank reads a specialization constant (D3D12ShaderBank.h), or -1 */
static int spec_word(u32 id)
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

/* ---- Pipelines ---- */

static void pipeline_destroy(DrawObject *object)
{
	d3d12_pipeline_t *p = (d3d12_pipeline_t *)object;
	int i;

	for (i = 0; i < p->numVariants; i++)
		pd3d12_pipeline_release(p->device, p->variants[i].state);
	free(p);
}

static pd3d12_pipeline_t *pipeline_state(d3d12_pipeline_t *p, u8 writeMask, u8 compareMask)
{
	int i;

	if (!p->desc.stencil_enable && p->numVariants)
		return p->variants[0].state;
	for (i = 0; i < p->numVariants; i++)
		if (p->variants[i].writeMask == writeMask && p->variants[i].compareMask == compareMask)
			return p->variants[i].state;
	/* The last one makes room. */
	if (i == MAX_VARIANTS)
		pd3d12_pipeline_release(p->device, p->variants[--i].state);
	p->desc.stencil_write_mask = writeMask;
	p->desc.stencil_read_mask = compareMask;
	p->variants[i].state = pd3d12_pipeline_create(p->device, &p->desc);
	p->variants[i].writeMask = writeMask;
	p->variants[i].compareMask = compareMask;
	p->numVariants = i + 1;
	return p->variants[i].state;
}

static bool set_specs(d3d12_pipeline_t *p, const d3d12_shader_t *s)
{
	bool any = false;
	int i;

	for (i = 0; i < s->numSpecs; i++)
	{
		const int word = spec_word(s->specs[i].id);

		if (word < 0)
			continue;
		p->words[word] = s->specs[i].value;
		any = true;
	}
	return any;
}

static DrawPipeline *create_pipeline(DrawContext *draw, const PipelineDesc *desc, const char *tag)
{
	const d3d12_shader_t *vs = (const d3d12_shader_t *)desc->vs;
	const d3d12_shader_t *fs = (const d3d12_shader_t *)desc->fs;
	const InputLayoutDesc *input = desc->inputLayout;
	const BlendStateDesc *blend = &desc->blend;
	const DepthStencilStateDesc *depth = &desc->depthStencil;
	pd3d12_pipeline_desc_t *pd;
	d3d12_pipeline_t *p;
	bool specialized;
	int i;

	if (!vs || !fs || input->numAttributes > PD3D12_KEY_ATTRIBUTES)
	{
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": pipeline '%s' lacks a shader", tag ? tag : "");
		return NULL;
	}
	p = (d3d12_pipeline_t *)calloc(1, sizeof(*p));
	if (!p)
		return NULL;
	draw_object_init(&p->base.object, pipeline_destroy);
	p->device = SELF->device;
	pd = &p->desc;
	for (i = 0; i < input->numAttributes; i++)
	{
		p->attributes[i].location = (uint8_t)input->attributes[i].location;
		p->attributes[i].offset = (uint16_t)input->attributes[i].offset;
		p->attributes[i].format = format_to_dxgi(input->attributes[i].format);
	}
	specialized = set_specs(p, vs);
	specialized |= set_specs(p, fs);

	/* The vertex shader's container for the locations that this pixel shader reads */
	pd->layout = SELF->layout;
	pd->ps = d3d12_bank_container(fs->index, 0, &pd->ps_size);
	pd->vs = d3d12_bank_container(vs->index, d3d12_bank_entry(fs->index)->mask[0], &pd->vs_size);
	if (!pd->vs || !pd->ps)
	{
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": pipeline '%s': the shader bank does not link modules %u and %u", tag ? tag : "", vs->index, fs->index);
		draw_release(&p->base);
		return NULL;
	}
	/* By which the cache of pipeline states, and its file, know them */
	pd->vs_id = D3D12_BANK_VS_ID(vs->index, d3d12_bank_entry(fs->index)->mask[0]);
	pd->ps_id = D3D12_BANK_PS_ID(fs->index);
	pd->layout_id = D3D12_LAYOUT_ID_THIN3D;
	pd->attributes = p->attributes;
	pd->attribute_count = (unsigned)input->numAttributes;
	pd->stride = (unsigned)input->stride;
	pd->topology = topologies[desc->prim];
	pd->color_format = DXGI_FORMAT_R8G8B8A8_UNORM;
	pd->targets = PD3D12_TARGET_COLOR | PD3D12_TARGET_COLOR_DEPTH;
	pd->spec = specialized ? p->words : NULL;
	pd->spec_param = PARAM_SPEC;
	pd->blend_enable = blend->enabled;
	pd->blend_src = blend_factors[blend->srcCol];
	pd->blend_dst = blend_factors[blend->dstCol];
	pd->blend_op = (uint8_t)(blend->eqCol + 1);
	pd->blend_src_alpha = blend_factors[blend->srcAlpha];
	pd->blend_dst_alpha = blend_factors[blend->dstAlpha];
	pd->blend_op_alpha = (uint8_t)(blend->eqAlpha + 1);
	pd->write_mask = (uint8_t)(blend->colorMask & 0xf);
	pd->logic_enable = blend->logicEnabled && draw->caps.logicOpSupported;
	pd->logic_op = (uint8_t)blend->logicOp;
	pd->depth_test = depth->depthTestEnabled;
	pd->depth_write = depth->depthWriteEnabled;
	pd->depth_func = (uint8_t)(depth->depthCompare + 1);
	pd->stencil_enable = depth->stencilEnabled;
	pd->stencil_fail = (uint8_t)(depth->stencil.failOp + 1);
	pd->stencil_depth_fail = (uint8_t)(depth->stencil.depthFailOp + 1);
	pd->stencil_pass = (uint8_t)(depth->stencil.passOp + 1);
	pd->stencil_func = (uint8_t)(depth->stencil.compareOp + 1);
	pd->cull = D3D12_CULL_MODE_NONE;
	pd->front_ccw = true;
	pd->depth_clip = true;
	p->stride = (unsigned)input->stride;

	/* The states are made here, ahead of every draw that uses them. */
	if (!pipeline_state(p, 0xff, 0xff))
	{
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": pipeline '%s' could not be made", tag ? tag : "");
		draw_release(&p->base);
		return NULL;
	}
	if (pd->stencil_enable)
		for (i = 0; i < 8; i++)
			pipeline_state(p, (u8)(1 << i), 0xff);
	return &p->base;
}

/* ---- Textures ---- */

static void texture_destroy(DrawObject *object)
{
	d3d12_texture_t *t = (d3d12_texture_t *)object;
	d3d12_context_t *ctx = t->ctx;

	pd3d12_texture_release(ctx->device, t->texture);
	if (ctx->pooled < TEXTURE_POOL)
		ctx->pool[ctx->pooled++] = t;
	else
		free(t);
}

static void update_texture(DrawContext *draw, DrawTexture *texture, const u8 *const *data, int numLevels, TextureCallback callback, void *user)
{
	pd3d12_texture_t *t = ((d3d12_texture_t *)texture)->texture;
	const bool block8 = texture->format == DATA_FORMAT_BC1_RGBA_UNORM_BLOCK || texture->format == DATA_FORMAT_BC4_UNORM_BLOCK;
	const unsigned bytes = pd3d12_format_bytes(format_to_dxgi(texture->format));
	unsigned w = texture->width;
	unsigned h = texture->height;
	unsigned d = texture->depth > 0 ? texture->depth : 1;
	int i;

	for (i = 0; i < numLevels; i++)
	{
		if (callback || d > 1 || !bytes)
		{
			/* Rows of 4x4 blocks in the compressed formats */
			const unsigned rows = bytes ? h : (h + 3) / 4;
			const unsigned row = bytes ? w * bytes : ((w + 3) / 4) * (block8 ? 8 : 16);
			unsigned rowPitch = 0;
			unsigned slicePitch = 0;
			u8 *dest = (u8 *)pd3d12_texture_write(SELF->device, t, i, 0, 0, 0, w, h, d, &rowPitch, &slicePitch);

			if (!dest)
				return;
			if (!callback || !callback(user, dest, data[i], w, h, d, rowPitch, slicePitch))
			{
				unsigned y, z;

				for (z = 0; z < d; z++)
					for (y = 0; y < rows; y++)
						memcpy(dest + (size_t)z * slicePitch + (size_t)y * rowPitch, data[i] + ((size_t)z * rows + y) * row, row);
			}
		}
		else
			pd3d12_texture_upload(SELF->device, t, i, 0, 0, w, h, data[i], w * bytes);
		w = w > 1 ? w / 2 : 1;
		h = h > 1 ? h / 2 : 1;
		d = d > 1 ? d / 2 : 1;
	}
}

static DrawTexture *create_texture(DrawContext *draw, const TextureDesc *desc)
{
	d3d12_context_t *ctx = SELF;
	pd3d12_texture_desc_t td;
	pd3d12_texture_t *texture;
	d3d12_texture_t *t;

	memset(&td, 0, sizeof(td));
	td.width = desc->width;
	td.height = desc->height;
	td.depth = desc->type == DRAW_TEX_LINEAR3D ? desc->depth : 1;
	/* Nothing makes levels here: there are those that are given. */
	td.mips = desc->mipLevels > 0 ? desc->mipLevels : 1;
	if (desc->numInitData && desc->numInitData < (int)td.mips)
		td.mips = (unsigned)desc->numInitData;
	td.format = format_to_dxgi(desc->format);
	td.flags = desc->type == DRAW_TEX_LINEAR3D ? PD3D12_TEX_3D : PD3D12_TEX_RECYCLE;
	switch (desc->swizzle)
	{
	case DRAW_SWIZZLE_R8_AS_ALPHA: td.mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(5, 5, 5, 0); break;
	case DRAW_SWIZZLE_R8_AS_GRAYSCALE: td.mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(0, 0, 0, 5); break;
	case DRAW_SWIZZLE_R8_AS_PREMUL_ALPHA: td.mapping = D3D12_ENCODE_SHADER_4_COMPONENT_MAPPING(0, 0, 0, 0); break;
	default: break;
	}
	if (td.format == DXGI_FORMAT_UNKNOWN || desc->width <= 0 || desc->height <= 0)
	{
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": no texture of format %d, %dx%d", (int)desc->format, desc->width, desc->height);
		return NULL;
	}
	texture = pd3d12_texture_create(ctx->device, &td);
	if (!texture)
		return NULL;
	t = ctx->pooled ? ctx->pool[--ctx->pooled] : (d3d12_texture_t *)malloc(sizeof(*t));
	if (!t)
	{
		pd3d12_texture_release(ctx->device, texture);
		return NULL;
	}
	draw_object_init(&t->base.object, texture_destroy);
	t->base.width = desc->width;
	t->base.height = desc->height;
	t->base.depth = desc->depth;
	t->base.format = desc->format;
	t->ctx = ctx;
	t->texture = texture;
	if (desc->numInitData)
		update_texture(draw, &t->base, desc->initData, (int)td.mips, desc->initDataCallback, desc->initDataUser);
	return &t->base;
}

/* ---- Framebuffers ---- */

static void framebuffer_destroy(DrawObject *object)
{
	d3d12_framebuffer_t *fb = (d3d12_framebuffer_t *)object;

	pd3d12_texture_release(fb->device, fb->color);
	pd3d12_texture_release(fb->device, fb->depth);
	free(fb);
}

static DrawFramebuffer *create_framebuffer(DrawContext *draw, const FramebufferDesc *desc)
{
	d3d12_framebuffer_t *fb = (d3d12_framebuffer_t *)calloc(1, sizeof(*fb));
	pd3d12_texture_desc_t td;

	if (!fb)
		return NULL;
	draw_object_init(&fb->base.object, framebuffer_destroy);
	fb->base.width = desc->width;
	fb->base.height = desc->height;
	fb->base.layers = 1;
	fb->device = SELF->device;
	memset(&td, 0, sizeof(td));
	td.width = desc->width;
	td.height = desc->height;
	td.format = DXGI_FORMAT_R8G8B8A8_UNORM;
	td.flags = PD3D12_TEX_RENDER_TARGET;
	fb->color = pd3d12_texture_create(fb->device, &td);
	if (desc->z_stencil)
	{
		td.format = DXGI_FORMAT_D24_UNORM_S8_UINT;
		td.flags = PD3D12_TEX_DEPTH;
		fb->depth = pd3d12_texture_create(fb->device, &td);
	}
	if (!fb->color || (desc->z_stencil && !fb->depth))
	{
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": no %dx%d framebuffer", desc->width, desc->height);
		draw_release(&fb->base);
		return NULL;
	}
	return &fb->base;
}

static void copy_framebuffer(DrawContext *draw, DrawFramebuffer *srcfb, int x, int y, DrawFramebuffer *dstfb, int dstX, int dstY, int width, int height, int aspects, const char *tag)
{
	d3d12_framebuffer_t *src = (d3d12_framebuffer_t *)srcfb;
	d3d12_framebuffer_t *dst = (d3d12_framebuffer_t *)dstfb;

	if (aspects & DRAW_ASPECT_COLOR)
		pd3d12_texture_copy(SELF->device, dst->color, dstX, dstY, src->color, x, y, width, height);
	/* Depth and stencil go together and whole, as on Direct3D 11. */
	if ((aspects & (DRAW_ASPECT_DEPTH | DRAW_ASPECT_STENCIL)) && src->depth && dst->depth)
		pd3d12_texture_copy(SELF->device, dst->depth, 0, 0, src->depth, 0, 0, 0, 0);
}

static bool blit_framebuffer(DrawContext *draw, DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag)
{
	return false;
}

static bool read_framebuffer(DrawContext *draw, DrawFramebuffer *srcfb, int aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag)
{
	d3d12_framebuffer_t *src = (d3d12_framebuffer_t *)srcfb;
	pd3d12_t *device = SELF->device;
	unsigned pitch = 0;
	const u8 *rows;

	if (w <= 0 || h <= 0)
		return false;
	if (aspect == DRAW_ASPECT_COLOR)
	{
		pd3d12_texture_t *color = src ? src->color : NULL;

		if (format == DATA_FORMAT_R8G8B8A8_UNORM)
			return pd3d12_texture_read(device, color, 0, x, y, w, h, pixels, pixelStride * 4);
		/* Converted from where the queue left the rows, without a copy of the picture in between */
		rows = (const u8 *)pd3d12_texture_read_lend(device, color, 0, x, y, w, h, &pitch, NULL);
		if (!rows)
			return false;
		ConvertFromRGBA8888((u8 *)pixels, rows, pixelStride, pitch / 4, w, h, format);
		return true;
	}
	if (!src || !src->depth)
		return false;
	if (aspect == DRAW_ASPECT_STENCIL && format == DATA_FORMAT_S8)
		return pd3d12_texture_read(device, src->depth, 1, x, y, w, h, pixels, pixelStride);
	if (aspect != DRAW_ASPECT_DEPTH || (format != DATA_FORMAT_D32F && format != DATA_FORMAT_D16 && format != DATA_FORMAT_D24_S8))
		return false;
	/* 24 bits of depth in the low bits of a word, as D24_S8 has it */
	rows = (const u8 *)pd3d12_texture_read_lend(device, src->depth, 0, x, y, w, h, &pitch, NULL);
	if (!rows)
		return false;
	if (format == DATA_FORMAT_D32F)
		ConvertToD32F((u8 *)pixels, rows, pixelStride, pitch / 4, w, h, DATA_FORMAT_D24_S8);
	else if (format == DATA_FORMAT_D16)
		ConvertToD16((u8 *)pixels, rows, pixelStride, pitch / 4, w, h, DATA_FORMAT_D24_S8);
	else
	{
		int row;

		for (row = 0; row < h; row++)
			memcpy((u8 *)pixels + (size_t)row * pixelStride * 4, rows + (size_t)row * pitch, (size_t)w * 4);
	}
	return true;
}

static int start_read(DrawContext *draw, DrawFramebuffer *src, int x, int y, int w, int h, const char *tag)
{
	(void)tag;
	return w > 0 && h > 0 ? pd3d12_read_start(SELF->device, ((d3d12_framebuffer_t *)src)->color, x, y, w, h) : 0;
}

static bool read_done(DrawContext *draw, int read)
{
	return pd3d12_read_done(SELF->device, read);
}

static bool finish_read(DrawContext *draw, int read, DataFormat format, void *pixels, int pixelStride, bool *interrupted)
{
	unsigned pitch = 0, w = 0, h = 0;
	const u8 *rows;

	if (!pixels)
	{
		pd3d12_read_end(SELF->device, read);
		return true;
	}
	rows = (const u8 *)pd3d12_read_lend(SELF->device, read, &pitch, &w, &h, interrupted);
	if (rows)
		ConvertFromRGBA8888((u8 *)pixels, rows, pixelStride, pitch / 4, w, h, format);
	pd3d12_read_end(SELF->device, read);
	return rows != NULL;
}

static void framebuffer_size(DrawContext *draw, DrawFramebuffer *fbo, int *w, int *h)
{
	*w = fbo ? fbo->width : SELF->backbufferWidth;
	*h = fbo ? fbo->height : SELF->backbufferHeight;
}

static void bind_target(DrawContext *draw, DrawFramebuffer *fbo, const RenderPassInfo *rp, const char *tag)
{
	d3d12_framebuffer_t *fb = (d3d12_framebuffer_t *)fbo;
	const unsigned clear = (rp->color == DRAW_LOAD_CLEAR ? PD3D12_CLEAR_COLOR : 0) | (rp->depth == DRAW_LOAD_CLEAR ? PD3D12_CLEAR_DEPTH : 0)
		| (rp->stencil == DRAW_LOAD_CLEAR ? PD3D12_CLEAR_STENCIL : 0);
	float color[4];

	color_to_floats(rp->clearColor, color);
	pd3d12_bind_target(SELF->device, fb ? fb->color : NULL, fb ? fb->depth : NULL, clear, color, rp->clearDepth, rp->clearStencil);
	/* The viewport and scissor are the target's now: whoever draws with its own sets them again. */
	if (SELF->invalidation)
		SELF->invalidation(SELF->invalidationUser, INVALIDATE_RENDER_PASS_STATE);
}

static void clear_target(DrawContext *draw, int aspects, u32 colorval, float depth, int stencil)
{
	const unsigned clear = ((aspects & DRAW_ASPECT_COLOR) ? PD3D12_CLEAR_COLOR : 0) | ((aspects & DRAW_ASPECT_DEPTH) ? PD3D12_CLEAR_DEPTH : 0)
		| ((aspects & DRAW_ASPECT_STENCIL) ? PD3D12_CLEAR_STENCIL : 0);
	float color[4];

	color_to_floats(colorval, color);
	pd3d12_clear(SELF->device, clear, color, depth, stencil);
}

/* ---- What is bound ---- */

static void bind_native_texture(DrawContext *draw, int slot, void *texture)
{
	pd3d12_bind_texture(SELF->device, PARAM_TEXTURE0 + slot, (pd3d12_texture_t *)texture);
}

static void bind_framebuffer_texture(DrawContext *draw, DrawFramebuffer *fbo, int binding, int aspect, int layer)
{
	const d3d12_framebuffer_t *fb = (const d3d12_framebuffer_t *)fbo;

	/* Stencil isn't sampled: nothing is bound for it. */
	bind_native_texture(draw, binding, aspect == DRAW_ASPECT_COLOR ? fb->color : aspect == DRAW_ASPECT_DEPTH ? fb->depth : NULL);
}

static void bind_texture(DrawContext *draw, int slot, DrawTexture *texture, bool vulkanArray)
{
	bind_native_texture(draw, slot, texture ? ((d3d12_texture_t *)texture)->texture : NULL);
}

static void bind_sampler(DrawContext *draw, int slot, DrawSampler *sampler)
{
	pd3d12_bind_sampler(SELF->device, PARAM_SAMPLER0 + slot, sampler ? ((d3d12_sampler_t *)sampler)->id : 0);
}

static void bind_pipeline(DrawContext *draw, DrawPipeline *pipeline)
{
	d3d12_pipeline_t *p = (d3d12_pipeline_t *)pipeline;

	SELF->pipeline = p;
	pd3d12_bind_pipeline(SELF->device, p ? pipeline_state(p, SELF->stencilWriteMask, SELF->stencilCompareMask) : NULL);
}

static void set_uniforms(DrawContext *draw, const void *ub, size_t size)
{
	uint64_t address = 0;
	/* A constant buffer is read in blocks of 256 bytes. */
	void *memory = pd3d12_push(SELF->device, (size + 255) & ~(size_t)255, 256, &address);

	if (!memory)
		return;
	memcpy(memory, ub, size);
	pd3d12_bind_constants(SELF->device, PARAM_UNIFORMS, address);
}

static void set_scissor(DrawContext *draw, int left, int top, int width, int height)
{
	pd3d12_set_scissor(SELF->device, left, top, width, height);
}

static void set_viewport(DrawContext *draw, const DrawViewport *v)
{
	pd3d12_set_viewport(SELF->device, v->TopLeftX, v->TopLeftY, v->Width, v->Height, v->MinDepth, v->MaxDepth);
}

static void set_stencil(DrawContext *draw, u8 refValue, u8 writeMask, u8 compareMask)
{
	d3d12_context_t *ctx = SELF;

	pd3d12_set_stencil_ref(ctx->device, refValue);
	if (writeMask == ctx->stencilWriteMask && compareMask == ctx->stencilCompareMask)
		return;
	ctx->stencilWriteMask = writeMask;
	ctx->stencilCompareMask = compareMask;
	if (ctx->pipeline && ctx->pipeline->desc.stencil_enable)
		pd3d12_bind_pipeline(ctx->device, pipeline_state(ctx->pipeline, writeMask, compareMask));
}

static void draw_up(DrawContext *draw, const void *vertices, int count)
{
	d3d12_context_t *ctx = SELF;
	uint64_t address = 0;
	size_t size;
	void *memory;

	if (!ctx->pipeline || count <= 0)
		return;
	size = (size_t)count * ctx->pipeline->stride;
	memory = pd3d12_push(ctx->device, size, 16, &address);
	if (!memory)
		return;
	memcpy(memory, vertices, size);
	pd3d12_bind_vertices(ctx->device, address, size);
	pd3d12_draw(ctx->device, count, 0);
}

/* Nothing else records into the list, so what is bound is what this bound; callers also mean "let go of
 * the textures" by it. */
static void invalidate(DrawContext *draw)
{
	int i;

	for (i = 0; i < MAX_TEXTURE_SLOTS; i++)
		bind_native_texture(draw, i, NULL);
}

/* ---- The context ---- */

static void begin_frame(DrawContext *draw)
{
	pd3d12_frame_begin(SELF->device);
	draw->frameCount++;
}

static void end_frame(DrawContext *draw)
{
}

static void present(DrawContext *draw)
{
	pd3d12_frame_end(SELF->device);
}

static bool draws_held(DrawContext *draw)
{
	return pd3d12_held(SELF->device);
}

static bool queue_behind(DrawContext *draw)
{
	return pd3d12_queue_behind(SELF->device);
}

static void set_invalidation_callback(DrawContext *draw, InvalidationCallback callback, void *user)
{
	SELF->invalidation = callback;
	SELF->invalidationUser = user;
}

static u64 native_object(DrawContext *draw, DrawNative what, void *object)
{
	const void *native = NULL;

	switch (what)
	{
	case DRAW_NATIVE_DEVICE_EX: native = SELF->device; break;
	case DRAW_NATIVE_THIN3D_PIPELINE_LAYOUT: native = SELF->layout; break;
	case DRAW_NATIVE_TEXTURE_VIEW: native = ((d3d12_texture_t *)object)->texture; break;
	/* What is bound to a slot, a framebuffer's color included: a pd3d12_texture_t */
	case DRAW_NATIVE_BOUND_TEXTURE0_IMAGEVIEW: native = pd3d12_bound_texture(SELF->device, PARAM_TEXTURE0); break;
	case DRAW_NATIVE_BOUND_TEXTURE1_IMAGEVIEW: native = pd3d12_bound_texture(SELF->device, PARAM_TEXTURE0 + 1); break;
	/* A framebuffer's color, and its depth */
	case DRAW_NATIVE_FRAMEBUFFER: native = ((d3d12_framebuffer_t *)object)->color; break;
	case DRAW_NATIVE_BACKBUFFER_DEPTH_TEX: native = object ? ((d3d12_framebuffer_t *)object)->depth : NULL; break;
	default: break;
	}
	return (u64)(uintptr_t)native;
}

static void handle_event(DrawContext *draw, DrawEvent event, int width, int height, void *param1, void *param2)
{
	if (event != DRAW_EVENT_GOT_BACKBUFFER && event != DRAW_EVENT_RESIZED)
		return;
	SELF->backbufferWidth = width;
	SELF->backbufferHeight = height;
	if (!pd3d12_backbuffer_size(SELF->device, width, height, DXGI_FORMAT_R8G8B8A8_UNORM, PD3D12_BACKBUFFER_DEPTH))
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": no %dx%d backbuffer", width, height);
}

static void destroy(DrawContext *draw)
{
	d3d12_context_t *ctx = SELF;

	draw_destroy_presets(draw);
	pd3d12_layout_release(ctx->device, ctx->layout);
	pd3d12_destroy(ctx->device);
	d3d12_bank_close();
	while (ctx->pooled)
		free(ctx->pool[--ctx->pooled]);
	free(ctx);
}

static const draw_ops_t ops =
{
	destroy,
	create_sampler,
	create_shader,
	create_pipeline,
	create_texture,
	create_framebuffer,
	format_support,
	update_texture,
	copy_framebuffer,
	blit_framebuffer,
	read_framebuffer,
	framebuffer_size,
	bind_target,
	bind_framebuffer_texture,
	bind_texture,
	bind_native_texture,
	bind_sampler,
	bind_pipeline,
	set_uniforms,
	set_scissor,
	set_viewport,
	set_stencil,
	draw_up,
	clear_target,
	begin_frame,
	end_frame,
	present,
	invalidate,
	set_invalidation_callback,
	native_object,
	handle_event,
	NULL,
	draws_held,
	NULL,
	queue_behind,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	start_read,
	read_done,
	finish_read
};

static void log_from_device(void *user, int level, const char *text)
{
	if (level == PD3D12_LOG_ERROR)
		ERROR_LOG(LOG_G3D, "%s", text);
	else if (level == PD3D12_LOG_WARN)
		WARN_LOG(LOG_G3D, "%s", text);
	else
		INFO_LOG(LOG_G3D, "%s", text);
}

DrawContext *T3DCreateD3D12Context(const PD3D12_INTERFACE *iface)
{
	static const pd3d12_binding_t bindings[PARAM_COUNT] =
	{
		{ PD3D12_BIND_CONSTANTS, 0, 0, PD3D12_STAGE_VERTEX | PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE, 1, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE, 2, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_TEXTURE, 3, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 1, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 2, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_SAMPLER, 3, 0, PD3D12_STAGE_PIXEL },
		{ PD3D12_BIND_CONSTANTS, 0, 2, PD3D12_STAGE_VERTEX | PD3D12_STAGE_PIXEL }
	};
	d3d12_context_t *ctx;
	DeviceCaps *caps;

	if (!d3d12_bank_open())
	{
		ERROR_LOG(LOG_G3D, PD3D12_NAME ": the shader bank could not be unpacked");
		return NULL;
	}
	ctx = (d3d12_context_t *)calloc(1, sizeof(*ctx));
	if (ctx)
		ctx->device = pd3d12_create(iface, log_from_device, NULL);
	if (ctx && ctx->device)
		ctx->layout = pd3d12_layout_create(ctx->device, bindings, PARAM_COUNT);
	if (!ctx || !ctx->layout)
	{
		if (ctx)
			pd3d12_destroy(ctx->device);
		free(ctx);
		d3d12_bank_close();
		return NULL;
	}
	ctx->base.ops = &ops;
	ctx->stencilWriteMask = 0xff;
	ctx->stencilCompareMask = 0xff;

	caps = &ctx->base.caps;
	caps->maxTextureSize = 16384;
	caps->maxClipDistances = 8;
	caps->maxCullDistances = 8;
	caps->clipPlanesSupported = 8;
	caps->preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
	caps->anisoSupported = true;
	caps->dualSourceBlend = true;
	caps->depthClampSupported = true;
	caps->framebufferCopySupported = true;
	caps->texture3DSupported = true;
	caps->fragmentShaderFullPrecisionFloat = true;
	caps->fragmentShaderDepthWriteSupported = true;
	caps->textureDepthSupported = true;
	caps->blendMinMaxSupported = true;
	caps->samplerLodControl = true;
	caps->provokingVertexLast = PD3D12_PROVOKING_LAST != 0;
	caps->multiSampleLevelsMask = 1;
	caps->vendor = DRAW_VENDOR_UNKNOWN;
	/* The generators write what the Vulkan bank, and so that of Direct3D 12, matches. */
	shader_language_init(&ctx->base.shaderLanguageDesc, GLSL_VULKAN);
	return &ctx->base;
}
