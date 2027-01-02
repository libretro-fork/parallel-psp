/* Copyright (c) 2013- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* thin3d on Direct3D 9 */

#include <retro_posix_source.h>

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/CommonWindows.h"
/* Before the header whose IIDs are wanted */
#include <initguid.h>

#include "Common/GPU/D3D9/D3D9StateCache.h"

#include "Common/LogC.h"
#include "Common/GPU/thin3d_create.h"
#include "Common/GPU/D3D9/D3D9ShaderCode.h"

#define FOURCC_INTZ ((D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Z'))
#define FOURCC_INTY ((D3DFORMAT)MAKEFOURCC('I', 'N', 'T', 'Y'))

#define MAX_ATTRIBUTES 16

/* For anything COM that may not be there, and isn't after this */
#define com_drop(x)                            \
	do                                          \
	{                                           \
		if (x)                                   \
			IUnknown_Release((IUnknown *)(x));    \
		(x) = NULL;                              \
	} while (0)

static const u8 compares[] =
{
	D3DCMP_NEVER,
	D3DCMP_LESS,
	D3DCMP_EQUAL,
	D3DCMP_LESSEQUAL,
	D3DCMP_GREATER,
	D3DCMP_NOTEQUAL,
	D3DCMP_GREATEREQUAL,
	D3DCMP_ALWAYS
};

static const u8 blend_ops[] =
{
	D3DBLENDOP_ADD,
	D3DBLENDOP_SUBTRACT,
	D3DBLENDOP_REVSUBTRACT,
	D3DBLENDOP_MIN,
	D3DBLENDOP_MAX
};

static const u8 blend_factors[] =
{
	D3DBLEND_ZERO,
	D3DBLEND_ONE,
	D3DBLEND_SRCCOLOR,
	D3DBLEND_INVSRCCOLOR,
	D3DBLEND_DESTCOLOR,
	D3DBLEND_INVDESTCOLOR,
	D3DBLEND_SRCALPHA,
	D3DBLEND_INVSRCALPHA,
	D3DBLEND_DESTALPHA,
	D3DBLEND_INVDESTALPHA,
	D3DBLEND_BLENDFACTOR,
	D3DBLEND_INVBLENDFACTOR,
	D3DBLEND_BLENDFACTOR,
	D3DBLEND_INVBLENDFACTOR,
	/* There is no second source. */
	D3DBLEND_ZERO,
	D3DBLEND_ZERO,
	D3DBLEND_ZERO,
	D3DBLEND_ZERO
};

static const u8 wraps[] =
{
	D3DTADDRESS_WRAP,
	D3DTADDRESS_MIRROR,
	D3DTADDRESS_CLAMP,
	D3DTADDRESS_BORDER
};

static const u8 filters[] =
{
	D3DTEXF_POINT,
	D3DTEXF_LINEAR
};

/* The vertices of a primitive, and those before the first */
static const struct
{
	u8 type;
	u8 step;
	u8 first;
} primitives[] =
{
	{ D3DPT_POINTLIST, 1, 0 },
	{ D3DPT_LINELIST, 2, 0 },
	{ D3DPT_LINESTRIP, 1, 1 },
	{ D3DPT_TRIANGLELIST, 3, 0 },
	{ D3DPT_TRIANGLESTRIP, 1, 2 },
	{ D3DPT_TRIANGLEFAN, 1, 2 }
};

static const u8 stencil_ops[] =
{
	D3DSTENCILOP_KEEP,
	D3DSTENCILOP_ZERO,
	D3DSTENCILOP_REPLACE,
	D3DSTENCILOP_INCRSAT,
	D3DSTENCILOP_DECRSAT,
	D3DSTENCILOP_INVERT,
	D3DSTENCILOP_INCR,
	D3DSTENCILOP_DECR
};

typedef struct d3d9_sampler
{
	DrawSampler base;
	u8 wrapS, wrapT;
	u8 mag, min, mip;
} d3d9_sampler_t;

typedef struct d3d9_shader
{
	DrawShader base;
	IDirect3DVertexShader9 *vertex;
	IDirect3DPixelShader9 *pixel;
} d3d9_shader_t;

typedef struct d3d9_pipeline
{
	DrawPipeline base;
	IDirect3DVertexShader9 *vertex;
	IDirect3DPixelShader9 *pixel;
	IDirect3DVertexDeclaration9 *declaration;
	const UniformBufferDesc *uniforms;
	int stride;
	DrawPrimitive prim;
	bool depthTest, depthWrite;
	bool stencil;
	bool blend;
	u8 depthFunc;
	u8 stencilFail, stencilDepthFail, stencilPass, stencilFunc;
	u8 blendOp, blendOpAlpha;
	u8 srcColor, dstColor, srcAlpha, dstAlpha;
	u8 colorMask;
} d3d9_pipeline_t;

typedef struct d3d9_texture
{
	DrawTexture base;
	IDirect3DTexture9 *texture;
} d3d9_texture_t;

typedef struct d3d9_framebuffer
{
	DrawFramebuffer base;
	IDirect3DTexture9 *color;
	IDirect3DTexture9 *depth;           /* NULL without INTZ */
	IDirect3DSurface9 *colorSurface;
	IDirect3DSurface9 *depthSurface;
} d3d9_framebuffer_t;

/* Kept for the next readback of the same size */
typedef struct d3d9_staging
{
	IDirect3DSurface9 *surface;
	UINT width, height;
	D3DFORMAT format;
} d3d9_staging_t;

typedef struct d3d9_context
{
	DrawContext base;
	IDirect3D9 *d3d;
	IDirect3DDevice9 *device;
	bool ex;                            /* an IDirect3DDevice9Ex: it has no managed textures. */
	bool depthTextures;                 /* INTZ */
	bool bgraColors;                    /* no D3DDECLTYPE_UBYTE4N */
	enum d3d9sc_model model;

	d3d9_pipeline_t *pipeline;
	u8 stencilRef, stencilWriteMask, stencilCompareMask;

	IDirect3DSurface9 *backbufferColor;
	IDirect3DSurface9 *backbufferDepth;
	d3d9_staging_t crop;                /* a render target */
	d3d9_staging_t cropStaging;
	d3d9_staging_t staging;

	InvalidationCallback invalidation;
	void *invalidationUser;
} d3d9_context_t;

#define SELF ((d3d9_context_t *)draw)

static D3DFORMAT format_to_d3d(DataFormat format)
{
	switch (format)
	{
	case DATA_FORMAT_R16_UNORM: return D3DFMT_L16;  /* The same, if only red is read */
	case DATA_FORMAT_R8G8B8A8_UNORM: return D3DFMT_A8R8G8B8;
	case DATA_FORMAT_B8G8R8A8_UNORM: return D3DFMT_A8R8G8B8;
	case DATA_FORMAT_B4G4R4A4_UNORM_PACK16: return D3DFMT_A4R4G4B4;  /* converted */
	case DATA_FORMAT_A4R4G4B4_UNORM_PACK16: return D3DFMT_A4R4G4B4;
	case DATA_FORMAT_R5G6B5_UNORM_PACK16: return D3DFMT_R5G6B5;
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16: return D3DFMT_A1R5G5B5;
	default: return D3DFMT_UNKNOWN;
	}
}

static BYTE format_to_declaration(DataFormat format, bool bgraColors)
{
	switch (format)
	{
	case DATA_FORMAT_R32_FLOAT: return D3DDECLTYPE_FLOAT1;
	case DATA_FORMAT_R32G32_FLOAT: return D3DDECLTYPE_FLOAT2;
	case DATA_FORMAT_R32G32B32_FLOAT: return D3DDECLTYPE_FLOAT3;
	case DATA_FORMAT_R32G32B32A32_FLOAT: return D3DDECLTYPE_FLOAT4;
	/* D3DCOLOR has its bytes in another order, which the shader sees to. */
	case DATA_FORMAT_R8G8B8A8_UNORM: return bgraColors ? D3DDECLTYPE_D3DCOLOR : D3DDECLTYPE_UBYTE4N;
	default: return D3DDECLTYPE_UNUSED;
	}
}

static u32 format_support(DrawContext *draw, DataFormat format)
{
	switch (format)
	{
	case DATA_FORMAT_R8G8B8A8_UNORM:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_INPUTLAYOUT | FMT_AUTOGEN_MIPS;
	case DATA_FORMAT_B8G8R8A8_UNORM:
	case DATA_FORMAT_R5G6B5_UNORM_PACK16:
	case DATA_FORMAT_A1R5G5B5_UNORM_PACK16:
	case DATA_FORMAT_A4R4G4B4_UNORM_PACK16:
		return FMT_RENDERTARGET | FMT_TEXTURE | FMT_AUTOGEN_MIPS;
	case DATA_FORMAT_B4G4R4A4_UNORM_PACK16:
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK:
	case DATA_FORMAT_BC2_UNORM_BLOCK:
	case DATA_FORMAT_BC3_UNORM_BLOCK:
		return FMT_TEXTURE;
	case DATA_FORMAT_R32_FLOAT:
	case DATA_FORMAT_R32G32_FLOAT:
	case DATA_FORMAT_R32G32B32_FLOAT:
	case DATA_FORMAT_R32G32B32A32_FLOAT:
		return FMT_INPUTLAYOUT;
	default:
		return 0;
	}
}

/* ---- Samplers and shaders ---- */

static void sampler_destroy(DrawObject *object)
{
	free(object);
}

static DrawSampler *create_sampler(DrawContext *draw, const SamplerStateDesc *desc)
{
	d3d9_sampler_t *s = (d3d9_sampler_t *)calloc(1, sizeof(*s));

	if (!s)
		return NULL;
	draw_object_init(&s->base.object, sampler_destroy);
	s->wrapS = wraps[desc->wrapU];
	s->wrapT = wraps[desc->wrapV];
	s->mag = filters[desc->magFilter];
	s->min = filters[desc->minFilter];
	s->mip = filters[desc->mipFilter];
	return &s->base;
}

static void shader_destroy(DrawObject *object)
{
	d3d9_shader_t *s = (d3d9_shader_t *)object;

	com_drop(s->vertex);
	com_drop(s->pixel);
	free(s);
}

/* The "source" is a line that names the shader: see D3D9ShaderCode.h. */
static DrawShader *create_shader(DrawContext *draw, ShaderStage stage, ShaderLanguage language, const char *line, const char *tag)
{
	const bool pixel = stage == SHADER_STAGE_FRAGMENT;
	d3d9_shader_t *s = (d3d9_shader_t *)calloc(1, sizeof(*s));
	d3d9sc_code_t code;
	HRESULT hr = E_FAIL;

	if (!s)
		return NULL;
	draw_object_init(&s->base.object, shader_destroy);
	s->base.stage = stage;
	if (d3d9sc_utility(&code, SELF->model, pixel, SELF->bgraColors, line))
	{
		if (pixel)
			hr = IDirect3DDevice9_CreatePixelShader(SELF->device, (const DWORD *)code.words, &s->pixel);
		else
			hr = IDirect3DDevice9_CreateVertexShader(SELF->device, (const DWORD *)code.words, &s->vertex);
	}
	if (SUCCEEDED(hr))
		return &s->base;
	ERROR_LOG(LOG_G3D, "D3D9 shader '%s' failed: %s", tag ? tag : "", line);
	draw_release(&s->base);
	return NULL;
}

/* ---- Pipelines ---- */

static void pipeline_destroy(DrawObject *object)
{
	d3d9_pipeline_t *p = (d3d9_pipeline_t *)object;

	com_drop(p->vertex);
	com_drop(p->pixel);
	com_drop(p->declaration);
	free(p);
}

static void semantic_to_usage(int semantic, BYTE *usage, BYTE *index)
{
	*index = 0;
	*usage = D3DDECLUSAGE_POSITION;
	switch (semantic)
	{
	case SEM_NORMAL: *usage = D3DDECLUSAGE_NORMAL; break;
	case SEM_TANGENT: *usage = D3DDECLUSAGE_TANGENT; break;
	case SEM_BINORMAL: *usage = D3DDECLUSAGE_BINORMAL; break;
	case SEM_COLOR0: *usage = D3DDECLUSAGE_COLOR; break;
	case SEM_COLOR1: *usage = D3DDECLUSAGE_COLOR; *index = 1; break;
	case SEM_TEXCOORD0: *usage = D3DDECLUSAGE_TEXCOORD; break;
	case SEM_TEXCOORD1: *usage = D3DDECLUSAGE_TEXCOORD; *index = 1; break;
	default: break;
	}
}

static IDirect3DVertexDeclaration9 *create_declaration(d3d9_context_t *ctx, const InputLayoutDesc *desc)
{
	static const D3DVERTEXELEMENT9 last = D3DDECL_END();
	D3DVERTEXELEMENT9 elements[MAX_ATTRIBUTES + 1];
	IDirect3DVertexDeclaration9 *declaration = NULL;
	int i;

	for (i = 0; i < desc->numAttributes && i < MAX_ATTRIBUTES; i++)
	{
		elements[i].Stream = 0;
		elements[i].Offset = (WORD)desc->attributes[i].offset;
		elements[i].Method = D3DDECLMETHOD_DEFAULT;
		elements[i].Type = format_to_declaration(desc->attributes[i].format, ctx->bgraColors);
		semantic_to_usage(desc->attributes[i].location, &elements[i].Usage, &elements[i].UsageIndex);
	}
	elements[i] = last;
	if (FAILED(IDirect3DDevice9_CreateVertexDeclaration(ctx->device, elements, &declaration)))
		ERROR_LOG(LOG_G3D, "Error creating vertex decl");
	return declaration;
}

static DrawPipeline *create_pipeline(DrawContext *draw, const PipelineDesc *desc, const char *tag)
{
	const DepthStencilStateDesc *depth = &desc->depthStencil;
	const BlendStateDesc *blend = &desc->blend;
	d3d9_pipeline_t *p;

	if (!desc->vs || !desc->fs)
	{
		ERROR_LOG(LOG_G3D, "Pipeline %s lacks a shader", tag ? tag : "");
		return NULL;
	}
	p = (d3d9_pipeline_t *)calloc(1, sizeof(*p));
	if (!p)
		return NULL;
	draw_object_init(&p->base.object, pipeline_destroy);
	p->vertex = ((d3d9_shader_t *)desc->vs)->vertex;
	p->pixel = ((d3d9_shader_t *)desc->fs)->pixel;
	IDirect3DVertexShader9_AddRef(p->vertex);
	IDirect3DPixelShader9_AddRef(p->pixel);
	p->declaration = create_declaration(SELF, desc->inputLayout);
	p->stride = desc->inputLayout->stride;
	p->uniforms = desc->uniformDesc;
	p->prim = desc->prim;
	p->depthTest = depth->depthTestEnabled;
	p->depthWrite = depth->depthWriteEnabled;
	p->depthFunc = compares[depth->depthCompare];
	p->stencil = depth->stencilEnabled;
	p->stencilFail = stencil_ops[depth->stencil.failOp];
	p->stencilDepthFail = stencil_ops[depth->stencil.depthFailOp];
	p->stencilPass = stencil_ops[depth->stencil.passOp];
	p->stencilFunc = compares[depth->stencil.compareOp];
	p->blend = blend->enabled;
	p->blendOp = blend_ops[blend->eqCol];
	p->blendOpAlpha = blend_ops[blend->eqAlpha];
	p->srcColor = blend_factors[blend->srcCol];
	p->dstColor = blend_factors[blend->dstCol];
	p->srcAlpha = blend_factors[blend->srcAlpha];
	p->dstAlpha = blend_factors[blend->dstAlpha];
	p->colorMask = (u8)blend->colorMask;
	return &p->base;
}

static void bind_pipeline(DrawContext *draw, DrawPipeline *pipeline)
{
	if (pipeline)
		draw_addref(pipeline);
	if (SELF->pipeline)
		draw_release(&SELF->pipeline->base);
	SELF->pipeline = (d3d9_pipeline_t *)pipeline;
}

static void apply_pipeline(d3d9_context_t *ctx)
{
	const d3d9_pipeline_t *p = ctx->pipeline;

	IDirect3DDevice9_SetVertexDeclaration(ctx->device, p->declaration);
	IDirect3DDevice9_SetVertexShader(ctx->device, p->vertex);
	IDirect3DDevice9_SetPixelShader(ctx->device, p->pixel);

	dxstate_render(D3DRS_ALPHABLENDENABLE, p->blend);
	dxstate_blend_func((D3DBLEND)p->srcColor, (D3DBLEND)p->dstColor, (D3DBLEND)p->srcAlpha, (D3DBLEND)p->dstAlpha);
	dxstate_blend_op((D3DBLENDOP)p->blendOp, (D3DBLENDOP)p->blendOpAlpha);
	dxstate_render(D3DRS_COLORWRITEENABLE, p->colorMask);

	dxstate_render(D3DRS_ZENABLE, p->depthTest);
	if (p->depthTest)
	{
		dxstate_render(D3DRS_ZWRITEENABLE, p->depthWrite);
		dxstate_render(D3DRS_ZFUNC, p->depthFunc);
	}
	dxstate_render(D3DRS_STENCILENABLE, p->stencil);
	if (p->stencil)
	{
		dxstate_stencil_op((D3DSTENCILOP)p->stencilFail, (D3DSTENCILOP)p->stencilDepthFail, (D3DSTENCILOP)p->stencilPass);
		dxstate_render(D3DRS_STENCILFUNC, p->stencilFunc);
		dxstate_render(D3DRS_STENCILREF, ctx->stencilRef);
		dxstate_render(D3DRS_STENCILMASK, ctx->stencilCompareMask);
		dxstate_render(D3DRS_STENCILWRITEMASK, ctx->stencilWriteMask);
	}
	dxstate_render(D3DRS_CULLMODE, D3DCULL_NONE);
	dxstate_render(D3DRS_SCISSORTESTENABLE, TRUE);
	dxstate_render(D3DRS_CLIPPLANEENABLE, 0);
}

static void draw_up(DrawContext *draw, const void *vertices, int count)
{
	d3d9_context_t *ctx = SELF;
	const d3d9_pipeline_t *p = ctx->pipeline;

	if (ctx->invalidation)
		ctx->invalidation(ctx->invalidationUser, INVALIDATE_COMMAND_BUFFER_STATE);
	apply_pipeline(ctx);
	IDirect3DDevice9_DrawPrimitiveUP(ctx->device, (D3DPRIMITIVETYPE)primitives[p->prim].type,
		count / primitives[p->prim].step - primitives[p->prim].first, vertices, p->stride);
}

static void set_uniforms(DrawContext *draw, const void *ub, size_t size)
{
	d3d9_context_t *ctx = SELF;
	const UniformBufferDesc *block = ctx->pipeline->uniforms;
	int i;

	if (ctx->invalidation)
		ctx->invalidation(ctx->invalidationUser, INVALIDATE_COMMAND_BUFFER_STATE);
	for (i = 0; block && i < block->numUniforms; i++)
	{
		const UniformDesc *uniform = &block->uniforms[i];
		const bool matrix = uniform->type == UNIFORM_MATRIX4X4;
		const int components = matrix ? 16 : uniform->type == UNIFORM_FLOAT1 ? 1 : uniform->type == UNIFORM_FLOAT2 ? 2
			: uniform->type == UNIFORM_FLOAT3 ? 3 : 4;
		float value[16];

		memset(value, 0, sizeof(value));
		memcpy(value, (const u8 *)ub + uniform->offset, components * sizeof(float));
		if (uniform->fragmentReg != -1)
			IDirect3DDevice9_SetPixelShaderConstantF(ctx->device, uniform->fragmentReg, value, matrix ? 4 : 1);
		if (uniform->vertexReg == -1)
			continue;
		if (matrix)
		{
			float rows[16];
			int j;

			for (j = 0; j < 16; j++)
				rows[j] = value[(j & 3) * 4 + (j >> 2)];
			IDirect3DDevice9_SetVertexShaderConstantF(ctx->device, uniform->vertexReg, rows, 4);
		}
		else
			IDirect3DDevice9_SetVertexShaderConstantF(ctx->device, uniform->vertexReg, value, 1);
	}
}

/* ---- Textures ---- */

static void texture_destroy(DrawObject *object)
{
	d3d9_texture_t *t = (d3d9_texture_t *)object;

	com_drop(t->texture);
	free(t);
}

static u32 swap_rb(u32 c)
{
	return (c & 0xFF00FF00) | ((c >> 16) & 0xFF) | ((c << 16) & 0xFF0000);
}

/* A row for the texture. May be in place. */
static void write_row(u8 *dest, const u8 *source, int width, DataFormat format)
{
	int i;

	switch (format)
	{
	case DATA_FORMAT_B4G4R4A4_UNORM_PACK16:
		for (i = 0; i < width; i++)
		{
			const u16 color = ((const u16 *)source)[i];

			((u16 *)dest)[i] = (u16)((color << 12) | (color >> 4));
		}
		break;
	case DATA_FORMAT_R8G8B8A8_UNORM:
		for (i = 0; i < width; i++)
			((u32 *)dest)[i] = swap_rb(((const u32 *)source)[i]);
		break;
	default:
		if (dest != source)
			memcpy(dest, source, width * DataFormatSizeInBytes(format));
		break;
	}
}

static void update_texture(DrawContext *draw, DrawTexture *texture, const u8 *const *data, int numLevels, TextureCallback callback, void *user)
{
	d3d9_texture_t *t = (d3d9_texture_t *)texture;
	int w = texture->width;
	int h = texture->height;
	int i, y;

	for (i = 0; i < numLevels; i++)
	{
		int stride = w * (int)DataFormatSizeInBytes(texture->format);
		const u8 *source = data[i];
		D3DLOCKED_RECT rect;

		if (FAILED(IDirect3DTexture9_LockRect(t->texture, i, &rect, NULL, 0)))
		{
			ERROR_LOG(LOG_G3D, "Failed to lock D3D9 texture region");
			return;
		}
		if (callback && callback(user, (u8 *)rect.pBits, source, w, h, 1, rect.Pitch, h * rect.Pitch))
		{
			source = (const u8 *)rect.pBits;
			stride = rect.Pitch;
		}
		for (y = 0; y < h; y++)
			write_row((u8 *)rect.pBits + rect.Pitch * y, source + stride * y, w, texture->format);
		IDirect3DTexture9_UnlockRect(t->texture, i);
		w = MAX(w / 2, 1);
		h = MAX(h / 2, 1);
	}
}

static DrawTexture *create_texture(DrawContext *draw, const TextureDesc *desc)
{
	const D3DFORMAT format = format_to_d3d(desc->format);
	d3d9_texture_t *t;

	if (format == D3DFMT_UNKNOWN || desc->type != DRAW_TEX_LINEAR2D)
		return NULL;
	t = (d3d9_texture_t *)calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	draw_object_init(&t->base.object, texture_destroy);
	t->base.width = desc->width;
	t->base.height = desc->height;
	t->base.depth = desc->depth;
	t->base.format = desc->format;
	if (FAILED(IDirect3DDevice9_CreateTexture(SELF->device, desc->width, desc->height, desc->mipLevels, SELF->ex ? D3DUSAGE_DYNAMIC : 0, format,
		SELF->ex ? D3DPOOL_DEFAULT : D3DPOOL_MANAGED, &t->texture, NULL)))
	{
		ERROR_LOG(LOG_G3D, "D3D9 Texture creation failed");
		draw_release(&t->base);
		return NULL;
	}
	if (desc->numInitData)
		update_texture(draw, &t->base, desc->initData, desc->numInitData, desc->initDataCallback, desc->initDataUser);
	return &t->base;
}

static void bind_native_texture(DrawContext *draw, int slot, void *texture)
{
	IDirect3DDevice9_SetTexture(SELF->device, slot, (IDirect3DBaseTexture9 *)texture);
}

static void bind_texture(DrawContext *draw, int slot, DrawTexture *texture, bool vulkanArray)
{
	bind_native_texture(draw, slot, texture ? ((d3d9_texture_t *)texture)->texture : NULL);
}

static void bind_sampler(DrawContext *draw, int slot, DrawSampler *sampler)
{
	const d3d9_sampler_t *s = (const d3d9_sampler_t *)sampler;

	if (!s)
		return;
	if (slot == 0)
	{
		dxstate_sampler(D3DSAMP_ADDRESSU, s->wrapS);
		dxstate_sampler(D3DSAMP_ADDRESSV, s->wrapT);
		dxstate_sampler(D3DSAMP_MAGFILTER, s->mag);
		dxstate_sampler(D3DSAMP_MINFILTER, s->min);
		dxstate_sampler(D3DSAMP_MIPFILTER, s->mip);
	}
	else
	{
		IDirect3DDevice9_SetSamplerState(SELF->device, slot, D3DSAMP_ADDRESSU, s->wrapS);
		IDirect3DDevice9_SetSamplerState(SELF->device, slot, D3DSAMP_ADDRESSV, s->wrapT);
		IDirect3DDevice9_SetSamplerState(SELF->device, slot, D3DSAMP_MAGFILTER, s->mag);
		IDirect3DDevice9_SetSamplerState(SELF->device, slot, D3DSAMP_MINFILTER, s->min);
		IDirect3DDevice9_SetSamplerState(SELF->device, slot, D3DSAMP_MIPFILTER, s->mip);
	}
}

/* ---- Framebuffers ---- */

static void framebuffer_destroy(DrawObject *object)
{
	d3d9_framebuffer_t *fb = (d3d9_framebuffer_t *)object;

	com_drop(fb->colorSurface);
	com_drop(fb->depthSurface);
	com_drop(fb->color);
	com_drop(fb->depth);
	free(fb);
}

static DrawFramebuffer *create_framebuffer(DrawContext *draw, const FramebufferDesc *desc)
{
	IDirect3DDevice9 *device = SELF->device;
	d3d9_framebuffer_t *fb = (d3d9_framebuffer_t *)calloc(1, sizeof(*fb));
	HRESULT hr;

	if (!fb)
		return NULL;
	draw_object_init(&fb->base.object, framebuffer_destroy);
	fb->base.width = desc->width;
	fb->base.height = desc->height;

	hr = IDirect3DDevice9_CreateTexture(device, desc->width, desc->height, 1, D3DUSAGE_RENDERTARGET, D3DFMT_A8R8G8B8, D3DPOOL_DEFAULT, &fb->color, NULL);
	if (SUCCEEDED(hr))
		hr = IDirect3DTexture9_GetSurfaceLevel(fb->color, 0, &fb->colorSurface);
	if (SUCCEEDED(hr))
	{
		if (SELF->depthTextures)
		{
			hr = IDirect3DDevice9_CreateTexture(device, desc->width, desc->height, 1, D3DUSAGE_DEPTHSTENCIL, FOURCC_INTZ, D3DPOOL_DEFAULT, &fb->depth, NULL);
			if (SUCCEEDED(hr))
				hr = IDirect3DTexture9_GetSurfaceLevel(fb->depth, 0, &fb->depthSurface);
		}
		else
			hr = IDirect3DDevice9_CreateDepthStencilSurface(device, desc->width, desc->height, D3DFMT_D24S8, D3DMULTISAMPLE_NONE, 0, FALSE, &fb->depthSurface, NULL);
	}
	if (SUCCEEDED(hr))
		return &fb->base;
	ERROR_LOG(LOG_G3D, "Failed to create a %dx%d render target", desc->width, desc->height);
	draw_release(&fb->base);
	return NULL;
}

static void copy_framebuffer(DrawContext *draw, DrawFramebuffer *src, int x, int y, DrawFramebuffer *dst, int dstX, int dstY, int width, int height, int aspects, const char *tag)
{
	/* caps.framebufferCopySupported is false. */
}

static void set_rect(RECT *rect, int left, int top, int right, int bottom)
{
	rect->left = left;
	rect->top = top;
	rect->right = right;
	rect->bottom = bottom;
}

static bool blit_framebuffer(DrawContext *draw, DrawFramebuffer *srcfb, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dstfb, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag)
{
	const d3d9_framebuffer_t *src = (const d3d9_framebuffer_t *)srcfb;
	const d3d9_framebuffer_t *dst = (const d3d9_framebuffer_t *)dstfb;
	IDirect3DSurface9 *from;
	IDirect3DSurface9 *to;
	RECT srcRect, dstRect;

	if (aspects == DRAW_ASPECT_COLOR)
	{
		from = src ? src->colorSurface : SELF->backbufferColor;
		to = dst ? dst->colorSurface : SELF->backbufferColor;
	}
	else if ((aspects & DRAW_ASPECT_DEPTH) && src && dst)
	{
		from = src->depthSurface;
		to = dst->depthSurface;
	}
	else
		return false;
	set_rect(&srcRect, srcX1, srcY1, srcX2, srcY2);
	set_rect(&dstRect, dstX1, dstY1, dstX2, dstY2);
	return SUCCEEDED(IDirect3DDevice9_StretchRect(SELF->device, from, &srcRect, to, &dstRect,
		filter == FB_BLIT_LINEAR && aspects == DRAW_ASPECT_COLOR ? D3DTEXF_LINEAR : D3DTEXF_POINT));
}

/* True if the surface is there as wanted */
static bool staging_make(d3d9_context_t *ctx, d3d9_staging_t *s, const D3DSURFACE_DESC *desc, bool target)
{
	HRESULT hr;

	if (s->surface && s->width == desc->Width && s->height == desc->Height && s->format == desc->Format)
		return true;
	com_drop(s->surface);
	if (target)
		hr = IDirect3DDevice9_CreateRenderTarget(ctx->device, desc->Width, desc->Height, desc->Format, D3DMULTISAMPLE_NONE, 0, FALSE, &s->surface, NULL);
	else
		hr = IDirect3DDevice9_CreateOffscreenPlainSurface(ctx->device, desc->Width, desc->Height, desc->Format, D3DPOOL_SYSTEMMEM, &s->surface, NULL);
	if (FAILED(hr))
	{
		s->surface = NULL;
		return false;
	}
	s->width = desc->Width;
	s->height = desc->Height;
	s->format = desc->Format;
	return true;
}

static void staging_drop(d3d9_context_t *ctx)
{
	com_drop(ctx->crop.surface);
	com_drop(ctx->cropStaging.surface);
	com_drop(ctx->staging.surface);
}

/* The surface that is locked, or NULL */
static IDirect3DSurface9 *lock_color(d3d9_context_t *ctx, IDirect3DSurface9 *source, int x, int y, int w, int h, D3DLOCKED_RECT *locked)
{
	D3DSURFACE_DESC desc;
	RECT rect;

	set_rect(&rect, x, y, x + w, y + h);
	IDirect3DSurface9_GetDesc(source, &desc);

	/* GetRenderTargetData() only copies all of it: less than half is cut out on the GPU first. */
	if ((u64)w * h * 2 < (u64)desc.Width * desc.Height && desc.MultiSampleType == D3DMULTISAMPLE_NONE)
	{
		D3DSURFACE_DESC crop = desc;

		crop.Width = w;
		crop.Height = h;
		if (staging_make(ctx, &ctx->crop, &crop, true)
			&& SUCCEEDED(IDirect3DDevice9_StretchRect(ctx->device, source, &rect, ctx->crop.surface, NULL, D3DTEXF_NONE))
			&& staging_make(ctx, &ctx->cropStaging, &crop, false)
			&& SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(ctx->device, ctx->crop.surface, ctx->cropStaging.surface))
			&& SUCCEEDED(IDirect3DSurface9_LockRect(ctx->cropStaging.surface, locked, NULL, D3DLOCK_READONLY)))
			return ctx->cropStaging.surface;
	}
	if (staging_make(ctx, &ctx->staging, &desc, false)
		&& SUCCEEDED(IDirect3DDevice9_GetRenderTargetData(ctx->device, source, ctx->staging.surface))
		&& SUCCEEDED(IDirect3DSurface9_LockRect(ctx->staging.surface, locked, &rect, D3DLOCK_READONLY)))
		return ctx->staging.surface;
	return NULL;
}

static bool read_framebuffer(DrawContext *draw, DrawFramebuffer *src, int aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag)
{
	const d3d9_framebuffer_t *fb = (const d3d9_framebuffer_t *)src;
	u8 *dest = (u8 *)pixels;
	D3DLOCKED_RECT locked;
	RECT rect;
	int i, row;

	if (fb)
	{
		w = MIN(w, src->width - x);
		h = MIN(h, src->height - y);
	}
	if (w <= 0 || h <= 0)
		return true;

	if (aspect == DRAW_ASPECT_COLOR)
	{
		IDirect3DSurface9 *surface = lock_color(SELF, fb ? fb->colorSurface : SELF->backbufferColor, x, y, w, h, &locked);

		if (!surface)
			return false;
		ConvertFromBGRA8888(dest, (const u8 *)locked.pBits, pixelStride, locked.Pitch / 4, w, h, format);
		IDirect3DSurface9_UnlockRect(surface);
		return true;
	}

	if (!fb || !fb->depth)
		return false;
	set_rect(&rect, x, y, x + w, y + h);
	if (FAILED(IDirect3DTexture9_LockRect(fb->depth, 0, &locked, &rect, D3DLOCK_READONLY)))
		return false;
	for (row = 0; format == DATA_FORMAT_D24_S8 && row < h; row++)
		memcpy(dest + (size_t)row * pixelStride * 4, (const u8 *)locked.pBits + row * locked.Pitch, w * 4);
	if (aspect == DRAW_ASPECT_DEPTH && format == DATA_FORMAT_D32F)
		ConvertToD32F(dest, (const u8 *)locked.pBits, pixelStride, locked.Pitch / 4, w, h, DATA_FORMAT_D24_S8);
	else if (aspect == DRAW_ASPECT_DEPTH && format == DATA_FORMAT_D16)
		ConvertToD16(dest, (const u8 *)locked.pBits, pixelStride, locked.Pitch / 4, w, h, DATA_FORMAT_D24_S8);
	for (row = 0; aspect == DRAW_ASPECT_STENCIL && format == DATA_FORMAT_S8 && row < h; row++)
	{
		const u32 *source = (const u32 *)((const u8 *)locked.pBits + row * locked.Pitch);

		for (i = 0; i < w; i++)
			dest[(size_t)row * pixelStride + i] = (u8)(source[i] >> 24);
	}
	IDirect3DTexture9_UnlockRect(fb->depth, 0);
	return true;
}

static void framebuffer_size(DrawContext *draw, DrawFramebuffer *fbo, int *w, int *h)
{
	*w = fbo ? fbo->width : draw->targetWidth;
	*h = fbo ? fbo->height : draw->targetHeight;
}

static void clear_target(DrawContext *draw, int aspects, u32 color, float depth, int stencil)
{
	DWORD flags = 0;

	if (aspects & DRAW_ASPECT_COLOR)
		flags |= D3DCLEAR_TARGET;
	if (aspects & DRAW_ASPECT_DEPTH)
		flags |= D3DCLEAR_ZBUFFER;
	if (aspects & DRAW_ASPECT_STENCIL)
		flags |= D3DCLEAR_STENCIL;
	if (flags)
		IDirect3DDevice9_Clear(SELF->device, 0, NULL, flags, (D3DCOLOR)swap_rb(color), depth, stencil);
}

static void bind_target(DrawContext *draw, DrawFramebuffer *fbo, const RenderPassInfo *rp, const char *tag)
{
	const d3d9_framebuffer_t *fb = (const d3d9_framebuffer_t *)fbo;
	const int clear = (rp->color == DRAW_LOAD_CLEAR ? DRAW_ASPECT_COLOR : 0) | (rp->depth == DRAW_LOAD_CLEAR ? DRAW_ASPECT_DEPTH : 0)
		| (rp->stencil == DRAW_LOAD_CLEAR ? DRAW_ASPECT_STENCIL : 0);

	IDirect3DDevice9_SetRenderTarget(SELF->device, 0, fb ? fb->colorSurface : SELF->backbufferColor);
	IDirect3DDevice9_SetDepthStencilSurface(SELF->device, fb ? fb->depthSurface : SELF->backbufferDepth);
	if (clear)
	{
		dxstate_no_scissor();
		clear_target(draw, clear, rp->clearColor, rp->clearDepth, rp->clearStencil);
	}
	dxstate_restore_target();
	if (SELF->invalidation)
		SELF->invalidation(SELF->invalidationUser, INVALIDATE_RENDER_PASS_STATE);
}

static void bind_framebuffer_texture(DrawContext *draw, DrawFramebuffer *fbo, int binding, int aspect, int layer)
{
	const d3d9_framebuffer_t *fb = (const d3d9_framebuffer_t *)fbo;

	/* None where depth is no texture, rather than what was there before */
	bind_native_texture(draw, binding, aspect == DRAW_ASPECT_DEPTH ? fb->depth : fb->color);
}

/* ---- State ---- */

static void set_scissor(DrawContext *draw, int left, int top, int width, int height)
{
	dxstate_scissor(left, top, left + width, top + height);
	dxstate_render(D3DRS_SCISSORTESTENABLE, TRUE);
}

static void set_viewport(DrawContext *draw, const DrawViewport *v)
{
	const int w = (int)v->Width;
	const int h = (int)v->Height;
	float screen[4];

	dxstate_viewport((int)v->TopLeftX, (int)v->TopLeftY, w, h, v->MinDepth, v->MaxDepth);
	screen[0] = -1.0f - 1.0f / (float)w;
	screen[1] = -1.0f - 1.0f / (float)h;
	screen[2] = 0.0f;
	screen[3] = 0.0f;
	IDirect3DDevice9_SetVertexShaderConstantF(SELF->device, D3D9SC_VS_SCREEN, screen, 1);
}

static void set_stencil(DrawContext *draw, u8 refValue, u8 writeMask, u8 compareMask)
{
	SELF->stencilRef = refValue;
	SELF->stencilWriteMask = writeMask;
	SELF->stencilCompareMask = compareMask;
}

static void invalidate(DrawContext *draw)
{
	bind_pipeline(draw, NULL);
}

static void set_invalidation_callback(DrawContext *draw, InvalidationCallback callback, void *user)
{
	SELF->invalidation = callback;
	SELF->invalidationUser = user;
}

/* ---- The context ---- */

static void begin_frame(DrawContext *draw)
{
}

static void end_frame(DrawContext *draw)
{
	bind_pipeline(draw, NULL);
}

static void present(DrawContext *draw)
{
	draw->frameCount++;
}

static u64 native_object(DrawContext *draw, DrawNative what, void *object)
{
	switch (what)
	{
	case DRAW_NATIVE_DEVICE: return (u64)(uintptr_t)SELF->device;
	case DRAW_NATIVE_TEXTURE_VIEW: return (u64)(uintptr_t)((d3d9_texture_t *)object)->texture;
	default: return 0;
	}
}

static void handle_event(DrawContext *draw, DrawEvent event, int width, int height, void *param1, void *param2)
{
	d3d9_context_t *ctx = SELF;

	switch (event)
	{
	case DRAW_EVENT_LOST_BACKBUFFER:
		staging_drop(ctx);
		com_drop(ctx->backbufferColor);
		com_drop(ctx->backbufferDepth);
		break;
	case DRAW_EVENT_GOT_BACKBUFFER:
		draw->targetWidth = width;
		draw->targetHeight = height;
		com_drop(ctx->backbufferColor);
		com_drop(ctx->backbufferDepth);
		ctx->backbufferColor = (IDirect3DSurface9 *)param1;
		ctx->backbufferDepth = (IDirect3DSurface9 *)param2;
		IDirect3DSurface9_AddRef(ctx->backbufferColor);
		IDirect3DSurface9_AddRef(ctx->backbufferDepth);
		break;
	case DRAW_EVENT_GOT_DEVICE:
	case DRAW_EVENT_LOST_DEVICE:
		staging_drop(ctx);
		break;
	default:
		break;
	}
}

static void destroy(DrawContext *draw)
{
	d3d9_context_t *ctx = SELF;

	draw_destroy_presets(draw);
	bind_pipeline(draw, NULL);
	staging_drop(ctx);
	com_drop(ctx->backbufferColor);
	com_drop(ctx->backbufferDepth);
	com_drop(ctx->d3d);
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
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL,
	NULL
};

/* https://envytools.readthedocs.io/en/latest/hw/pciid.html#gf100 */
static bool nvidia_kepler_or_later(DWORD id)
{
	static const u16 ranges[][2] =
	{
		{ 0x0fc0, 0x0fff }, { 0x1003, 0x1028 }, { 0x1180, 0x11fa }, { 0x1280, 0x12ba },  /* Kepler */
		{ 0x1340, 0x134d }, { 0x1381, 0x13b0 }, { 0x13c0, 0x13d9 }, { 0x1401, 0x1427 },  /* Maxwell */
		{ 0x15f7, 0x15f9 }, { 0x1b00, 0x1b38 }, { 0x1b80, 0x1be1 }, { 0x1c02, 0x1c62 },  /* Pascal */
		{ 0x1c81, 0x1c92 }, { 0x1d01, 0x1d12 },
		{ 0x1d81, 0x1dba }                                                               /* Volta */
	};
	unsigned i;

	for (i = 0; i < ARRAY_SIZE(ranges); i++)
		if (id >= ranges[i][0] && id <= ranges[i][1])
			return true;
	return id >= 0x1e02;                                                                /* Turing, and on */
}

static bool windows_7_or_later(void)
{
	OSVERSIONINFOEXA version;
	DWORDLONG mask = 0;

	memset(&version, 0, sizeof(version));
	version.dwOSVersionInfoSize = sizeof(version);
	version.dwMajorVersion = 6;
	version.dwMinorVersion = 1;
	mask = VerSetConditionMask(mask, VER_MAJORVERSION, VER_GREATER_EQUAL);
	mask = VerSetConditionMask(mask, VER_MINORVERSION, VER_GREATER_EQUAL);
	return VerifyVersionInfoA(&version, VER_MAJORVERSION | VER_MINORVERSION, mask) != 0;
}

static bool depth_format_supported(IDirect3D9 *d3d, D3DFORMAT display, D3DFORMAT format)
{
	return SUCCEEDED(IDirect3D9_CheckDeviceFormat(d3d, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, display, D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, format));
}

static void init_caps(d3d9_context_t *ctx, const D3DCAPS9 *d3dcaps, UINT adapter)
{
	DeviceCaps *caps = &ctx->base.caps;
	D3DADAPTER_IDENTIFIER9 identifier;
	D3DDISPLAYMODE mode;

	memset(&identifier, 0, sizeof(identifier));
	if (FAILED(IDirect3D9_GetAdapterIdentifier(ctx->d3d, adapter, 0, &identifier)))
		ERROR_LOG(LOG_G3D, "Failed to get adapter identifier: %u", adapter);
	switch (identifier.VendorId)
	{
	case 0x10DE: caps->vendor = DRAW_VENDOR_NVIDIA; break;
	case 0x1002:
	case 0x1022: caps->vendor = DRAW_VENDOR_AMD; break;
	case 0x163C:
	case 0x8086:
	case 0x8087: caps->vendor = DRAW_VENDOR_INTEL; break;
	default: caps->vendor = DRAW_VENDOR_UNKNOWN; break;
	}

	caps->preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
	/* StretchRect from a render target that is a texture */
	caps->framebufferBlitSupported = (d3dcaps->DevCaps2 & D3DDEVCAPS2_CAN_STRETCHRECT_FROM_TEXTURES) != 0;
	caps->texture3DSupported = (d3dcaps->TextureCaps & D3DPTEXTURECAPS_VOLUMEMAP) != 0;
	caps->repeatNeedsPowerOfTwo = (d3dcaps->TextureCaps & D3DPTEXTURECAPS_POW2) != 0;
	caps->fragmentShaderDepthWriteSupported = true;
	caps->fragmentShaderFullPrecisionFloat = true;
	caps->requiresHalfPixelOffset = true;
	caps->blendMinMaxSupported = (d3dcaps->PrimitiveMiscCaps & D3DPMISCCAPS_BLENDOP) != 0;
	caps->multiSampleLevelsMask = 1;
	caps->maxTextureSize = MIN(d3dcaps->MaxTextureWidth, d3dcaps->MaxTextureHeight);
	caps->anisoSupported = (d3dcaps->RasterCaps & D3DPRASTERCAPS_ANISOTROPY) && d3dcaps->MaxAnisotropy > 1;

	ctx->model = d3d9sc_pick_model(d3dcaps->VertexShaderVersion, d3dcaps->PixelShaderVersion);
	ctx->bgraColors = !(d3dcaps->DeclTypes & D3DDTCAPS_UBYTE4N);
	INFO_LOG(LOG_G3D, "Direct3D 9 (PS: %04x VS: %04x): shader model %d", (unsigned)(d3dcaps->PixelShaderVersion & 0xFFFF),
		(unsigned)(d3dcaps->VertexShaderVersion & 0xFFFF), (int)ctx->model);

	/* Triangles are culled with a NaN in the vertex shader, which Intel and old NVIDIA hardware gets wrong. Shader
	 * model 2 promises no NaN, nor a branch to write one in. */
	if (ctx->model != D3D9SC_MODEL_3 || caps->vendor == DRAW_VENDOR_INTEL
		|| (caps->vendor == DRAW_VENDOR_NVIDIA && !nvidia_kepler_or_later(identifier.DeviceId)))
		ctx->base.bugs |= GPU_BUG_BROKEN_NAN_IN_CONDITIONAL;

	/* Older drivers of Intel's say that they have INTZ when they don't: those have INTY too. */
	memset(&mode, 0, sizeof(mode));
	IDirect3D9_GetAdapterDisplayMode(ctx->d3d, D3DADAPTER_DEFAULT, &mode);
	ctx->depthTextures = depth_format_supported(ctx->d3d, mode.Format, FOURCC_INTZ) && !depth_format_supported(ctx->d3d, mode.Format, FOURCC_INTY)
		&& windows_7_or_later();
	caps->textureDepthSupported = ctx->depthTextures;
}

DrawContext *T3DCreateDX9Context(IDirect3DDevice9 *device)
{
	D3DDEVICE_CREATION_PARAMETERS params;
	IUnknown *ex = NULL;
	d3d9_context_t *ctx;
	D3DCAPS9 caps;

	memset(&caps, 0, sizeof(caps));
	if (FAILED(IDirect3DDevice9_GetDeviceCaps(device, &caps))
		|| d3d9sc_pick_model(caps.VertexShaderVersion, caps.PixelShaderVersion) == D3D9SC_MODEL_NONE)
	{
		ERROR_LOG(LOG_G3D, "Direct3D 9: the device has vertex shaders %04x and pixel shaders %04x, and 2.0 is the least of both",
			(unsigned)(caps.VertexShaderVersion & 0xFFFF), (unsigned)(caps.PixelShaderVersion & 0xFFFF));
		return NULL;
	}
	if ((caps.TextureCaps & (D3DPTEXTURECAPS_POW2 | D3DPTEXTURECAPS_NONPOW2CONDITIONAL)) == D3DPTEXTURECAPS_POW2)
	{
		ERROR_LOG(LOG_G3D, "Direct3D 9: the device has only textures whose sizes are powers of two");
		return NULL;
	}
	ctx = (d3d9_context_t *)calloc(1, sizeof(*ctx));
	if (!ctx)
		return NULL;
	if (FAILED(IDirect3DDevice9_GetDirect3D(device, &ctx->d3d)) || !ctx->d3d)
	{
		ERROR_LOG(LOG_G3D, "Unable to query the frontend D3D9 device");
		free(ctx);
		return NULL;
	}
	ctx->base.ops = &ops;
	ctx->device = device;
	ctx->stencilWriteMask = 0xFF;
	ctx->stencilCompareMask = 0xFF;
	if (SUCCEEDED(IDirect3DDevice9_QueryInterface(device, &IID_IDirect3DDevice9Ex, (void **)&ex)))
		ctx->ex = true;
	com_drop(ex);
	memset(&params, 0, sizeof(params));
	IDirect3DDevice9_GetCreationParameters(device, &params);
	init_caps(ctx, &caps, params.AdapterOrdinal);
	shader_language_init(&ctx->base.shaderLanguageDesc, D3D9_TOKENS);
	dxstate_restore();
	return &ctx->base;
}
