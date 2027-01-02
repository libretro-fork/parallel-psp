/* Copyright (c) 2017- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* thin3d on Direct3D 11 */

#include <retro_posix_source.h>

#include <float.h>
#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/GPU/D3D9/D3DCompilerLoader.h"

#include <initguid.h>
#include <dxgi.h>
#include <d3d11.h>
#include <d3d11_1.h>

#include <array/rbuf.h>

#include "Common/LogC.h"
#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/GPU/thin3d_create.h"

#define MAX_ATTRIBUTES 16

/* What one draw may take */
#define VERTEX_BYTES (65536 * 24)

/* Frames that an upload may still be read for before its staging texture is free again */
#define UPLOADS 3

/* Staging textures to read from: small pictures, larger ones, and depth */
enum
{
	READBACK_SMALL,
	READBACK_LARGE,
	READBACK_DEPTH,
	READBACKS
};

/* For anything COM that may not be there, and isn't after this */
#define com_drop(x)                            \
	do                                          \
	{                                           \
		if (x)                                   \
			IUnknown_Release((IUnknown *)(x));    \
		(x) = NULL;                              \
	} while (0)

static const D3D11_COMPARISON_FUNC compares[] =
{
	D3D11_COMPARISON_NEVER,
	D3D11_COMPARISON_LESS,
	D3D11_COMPARISON_EQUAL,
	D3D11_COMPARISON_LESS_EQUAL,
	D3D11_COMPARISON_GREATER,
	D3D11_COMPARISON_NOT_EQUAL,
	D3D11_COMPARISON_GREATER_EQUAL,
	D3D11_COMPARISON_ALWAYS
};

static const D3D11_STENCIL_OP stencil_ops[] =
{
	D3D11_STENCIL_OP_KEEP,
	D3D11_STENCIL_OP_ZERO,
	D3D11_STENCIL_OP_REPLACE,
	D3D11_STENCIL_OP_INCR_SAT,
	D3D11_STENCIL_OP_DECR_SAT,
	D3D11_STENCIL_OP_INVERT,
	D3D11_STENCIL_OP_INCR,
	D3D11_STENCIL_OP_DECR
};

static const D3D11_PRIMITIVE_TOPOLOGY topologies[] =
{
	D3D11_PRIMITIVE_TOPOLOGY_POINTLIST,
	D3D11_PRIMITIVE_TOPOLOGY_LINELIST,
	D3D11_PRIMITIVE_TOPOLOGY_LINESTRIP,
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST,
	D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP,
	D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED  /* There are no fans. */
};

static const D3D11_BLEND_OP blend_ops[] =
{
	D3D11_BLEND_OP_ADD,
	D3D11_BLEND_OP_SUBTRACT,
	D3D11_BLEND_OP_REV_SUBTRACT,
	D3D11_BLEND_OP_MIN,
	D3D11_BLEND_OP_MAX
};

static const D3D11_BLEND blend_factors[] =
{
	D3D11_BLEND_ZERO,
	D3D11_BLEND_ONE,
	D3D11_BLEND_SRC_COLOR,
	D3D11_BLEND_INV_SRC_COLOR,
	D3D11_BLEND_DEST_COLOR,
	D3D11_BLEND_INV_DEST_COLOR,
	D3D11_BLEND_SRC_ALPHA,
	D3D11_BLEND_INV_SRC_ALPHA,
	D3D11_BLEND_DEST_ALPHA,
	D3D11_BLEND_INV_DEST_ALPHA,
	D3D11_BLEND_BLEND_FACTOR,
	D3D11_BLEND_INV_BLEND_FACTOR,
	D3D11_BLEND_BLEND_FACTOR,
	D3D11_BLEND_INV_BLEND_FACTOR,
	D3D11_BLEND_SRC1_COLOR,
	D3D11_BLEND_INV_SRC1_COLOR,
	D3D11_BLEND_SRC1_ALPHA,
	D3D11_BLEND_INV_SRC1_ALPHA
};

static const D3D11_TEXTURE_ADDRESS_MODE wraps[] =
{
	D3D11_TEXTURE_ADDRESS_WRAP,
	D3D11_TEXTURE_ADDRESS_MIRROR,
	D3D11_TEXTURE_ADDRESS_CLAMP,
	D3D11_TEXTURE_ADDRESS_BORDER
};

typedef struct d3d11_sampler
{
	DrawSampler base;
	ID3D11SamplerState *state;
} d3d11_sampler_t;

typedef struct d3d11_shader
{
	DrawShader base;
	ID3DBlob *bytecode;                 /* of a vertex shader, for the input layouts */
	ID3D11VertexShader *vertex;
	ID3D11PixelShader *pixel;
} d3d11_shader_t;

typedef struct d3d11_pipeline
{
	DrawPipeline base;
	ID3D11InputLayout *layout;
	ID3D11VertexShader *vertex;
	ID3D11PixelShader *pixel;
	ID3D11BlendState *blend;
	ID3D11RasterizerState *raster;
	ID3D11Buffer *uniforms;
	size_t uniformSize;
	UINT stride;
	D3D11_PRIMITIVE_TOPOLOGY topology;
	DepthStencilStateDesc depth;        /* A state for each pair of stencil masks: depth_state() */
} d3d11_pipeline_t;

typedef struct d3d11_texture
{
	DrawTexture base;
	ID3D11Texture2D *texture;
	ID3D11ShaderResourceView *view;
} d3d11_texture_t;

/* Kept for the next use of the same size */
typedef struct d3d11_staging
{
	ID3D11Texture2D *texture;
	UINT width, height;
	DXGI_FORMAT format;
} d3d11_staging_t;

/* Pictures on their way from the GPU, for those that take an old one over a wait */
typedef struct d3d11_delayed
{
	ID3D11Texture2D *staging[2];
	u64 sequence[2];                    /* 0: free */
	u64 submitted;
	u8 *pixels;                         /* the newest that arrived */
	bool filled;
	int x, y, width, height;
} d3d11_delayed_t;

typedef struct d3d11_framebuffer
{
	DrawFramebuffer base;
	ID3D11Texture2D *color;
	ID3D11RenderTargetView *colorTarget;
	ID3D11ShaderResourceView *colorView;
	ID3D11Texture2D *depth;
	ID3D11DepthStencilView *depthTarget;
	ID3D11ShaderResourceView *depthView;
	d3d11_delayed_t delayed;
} d3d11_framebuffer_t;

typedef struct d3d11_depth_state
{
	u64 key;
	ID3D11DepthStencilState *state;
} d3d11_depth_state_t;

typedef struct d3d11_context
{
	DrawContext base;
	ID3D11Device *device;
	ID3D11DeviceContext *context;
	ID3D11Device1 *device1;             /* NULL before Direct3D 11.1 */
	D3D_FEATURE_LEVEL featureLevel;

	/* The frontend's */
	ID3D11Texture2D *backbuffer;
	ID3D11RenderTargetView *backbufferTarget;
	ID3D11Texture2D *backbufferDepth;
	ID3D11DepthStencilView *backbufferDepthTarget;
	int backbufferWidth;
	int backbufferHeight;

	ID3D11RenderTargetView *colorTarget;
	ID3D11DepthStencilView *depthTarget;
	d3d11_pipeline_t *pipeline;
	d3d11_pipeline_t *applied;          /* whose states are set */
	u8 stencilRef, stencilWriteMask, stencilCompareMask;
	bool stencilDirty;

	d3d11_depth_state_t *depthStates;   /* of array/rbuf.h: a few */
	ID3D11Buffer *vertices;
	d3d11_staging_t readbacks[READBACKS];
	d3d11_staging_t uploads[UPLOADS];
	unsigned nextUpload;

	InvalidationCallback invalidation;
	void *invalidationUser;
} d3d11_context_t;

#define SELF ((d3d11_context_t *)draw)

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
	case DATA_FORMAT_R8G8B8A8_UNORM: return DXGI_FORMAT_R8G8B8A8_UNORM;
	case DATA_FORMAT_R8G8B8A8_UNORM_SRGB: return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
	case DATA_FORMAT_B8G8R8A8_UNORM: return DXGI_FORMAT_B8G8R8A8_UNORM;
	case DATA_FORMAT_B8G8R8A8_UNORM_SRGB: return DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
	case DATA_FORMAT_R16_UNORM: return DXGI_FORMAT_R16_UNORM;
	case DATA_FORMAT_R16_FLOAT: return DXGI_FORMAT_R16_FLOAT;
	case DATA_FORMAT_R16G16_FLOAT: return DXGI_FORMAT_R16G16_FLOAT;
	case DATA_FORMAT_R16G16B16A16_FLOAT: return DXGI_FORMAT_R16G16B16A16_FLOAT;
	case DATA_FORMAT_D24_S8: return DXGI_FORMAT_D24_UNORM_S8_UINT;
	case DATA_FORMAT_D16: return DXGI_FORMAT_D16_UNORM;
	case DATA_FORMAT_D32F: return DXGI_FORMAT_D32_FLOAT;
	case DATA_FORMAT_D32F_S8: return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
	case DATA_FORMAT_BC1_RGBA_UNORM_BLOCK: return DXGI_FORMAT_BC1_UNORM;
	case DATA_FORMAT_BC2_UNORM_BLOCK: return DXGI_FORMAT_BC2_UNORM;
	case DATA_FORMAT_BC3_UNORM_BLOCK: return DXGI_FORMAT_BC3_UNORM;
	case DATA_FORMAT_BC4_UNORM_BLOCK: return DXGI_FORMAT_BC4_UNORM;
	case DATA_FORMAT_BC5_UNORM_BLOCK: return DXGI_FORMAT_BC5_UNORM;
	case DATA_FORMAT_BC7_UNORM_BLOCK: return DXGI_FORMAT_BC7_UNORM;
	default: return DXGI_FORMAT_UNKNOWN;
	}
}

static u32 format_support(DrawContext *draw, DataFormat format)
{
	const DXGI_FORMAT dxgi = format_to_dxgi(format);
	UINT bits = 0;
	u32 support = 0;

	if (dxgi == DXGI_FORMAT_UNKNOWN || FAILED(ID3D11Device_CheckFormatSupport(SELF->device, dxgi, &bits)))
		return 0;
	if (bits & D3D11_FORMAT_SUPPORT_TEXTURE2D)
		support |= FMT_TEXTURE;
	if (bits & D3D11_FORMAT_SUPPORT_RENDER_TARGET)
		support |= FMT_RENDERTARGET;
	if (bits & D3D11_FORMAT_SUPPORT_IA_VERTEX_BUFFER)
		support |= FMT_INPUTLAYOUT;
	if (bits & D3D11_FORMAT_SUPPORT_DEPTH_STENCIL)
		support |= FMT_DEPTHSTENCIL;
	if (bits & D3D11_FORMAT_SUPPORT_MIP_AUTOGEN)
		support |= FMT_AUTOGEN_MIPS;
	return support;
}

static void texture_desc(D3D11_TEXTURE2D_DESC *desc, UINT width, UINT height, DXGI_FORMAT format, UINT bind)
{
	memset(desc, 0, sizeof(*desc));
	desc->Width = width;
	desc->Height = height;
	desc->MipLevels = 1;
	desc->ArraySize = 1;
	desc->Format = format;
	desc->SampleDesc.Count = 1;
	desc->Usage = D3D11_USAGE_DEFAULT;
	desc->BindFlags = bind;
}

static ID3D11Texture2D *staging_texture(d3d11_context_t *ctx, UINT width, UINT height, DXGI_FORMAT format, UINT access)
{
	D3D11_TEXTURE2D_DESC desc;
	ID3D11Texture2D *texture = NULL;

	texture_desc(&desc, width, height, format, 0);
	desc.Usage = D3D11_USAGE_STAGING;
	desc.CPUAccessFlags = access;
	return SUCCEEDED(ID3D11Device_CreateTexture2D(ctx->device, &desc, NULL, &texture)) ? texture : NULL;
}

static bool staging_make(d3d11_context_t *ctx, d3d11_staging_t *s, UINT width, UINT height, DXGI_FORMAT format, UINT access)
{
	if (s->texture && s->width == width && s->height == height && s->format == format)
		return true;
	com_drop(s->texture);
	s->texture = staging_texture(ctx, width, height, format, access);
	s->width = width;
	s->height = height;
	s->format = format;
	return s->texture != NULL;
}

/* ---- Samplers and shaders ---- */

static void sampler_destroy(DrawObject *object)
{
	d3d11_sampler_t *s = (d3d11_sampler_t *)object;

	com_drop(s->state);
	free(s);
}

static DrawSampler *create_sampler(DrawContext *draw, const SamplerStateDesc *desc)
{
	d3d11_sampler_t *s = (d3d11_sampler_t *)calloc(1, sizeof(*s));
	D3D11_SAMPLER_DESC sd;
	int i;

	if (!s)
		return NULL;
	draw_object_init(&s->base.object, sampler_destroy);
	memset(&sd, 0, sizeof(sd));
	sd.AddressU = wraps[desc->wrapU];
	sd.AddressV = wraps[desc->wrapV];
	sd.AddressW = wraps[desc->wrapW];
	sd.Filter = desc->magFilter == DRAW_FILTER_LINEAR ? D3D11_FILTER_MIN_MAG_MIP_LINEAR : D3D11_FILTER_MIN_MAG_MIP_POINT;
	sd.MaxAnisotropy = 1;
	sd.MinLOD = -FLT_MAX;
	sd.MaxLOD = FLT_MAX;
	sd.ComparisonFunc = compares[desc->shadowCompareFunc];
	for (i = 0; i < 4; i++)
		sd.BorderColor[i] = 1.0f;
	if (SUCCEEDED(ID3D11Device_CreateSamplerState(SELF->device, &sd, &s->state)))
		return &s->base;
	draw_release(&s->base);
	return NULL;
}

static void shader_destroy(DrawObject *object)
{
	d3d11_shader_t *s = (d3d11_shader_t *)object;

	com_drop(s->bytecode);
	com_drop(s->vertex);
	com_drop(s->pixel);
	free(s);
}

static DrawShader *create_shader(DrawContext *draw, ShaderStage stage, ShaderLanguage language, const char *code, const char *tag)
{
	const bool old = SELF->featureLevel <= D3D_FEATURE_LEVEL_9_3;
	const bool pixel = stage == SHADER_STAGE_FRAGMENT;
	const char *target = pixel ? (old ? "ps_4_0_level_9_1" : "ps_4_0") : (old ? "vs_4_0_level_9_1" : "vs_4_0");
	d3d11_shader_t *s;
	const void *bytes;
	SIZE_T size;
	HRESULT hr;

	if (language != HLSL_D3D11 || (!pixel && stage != SHADER_STAGE_VERTEX))
	{
		ERROR_LOG(LOG_G3D, "Unsupported shader stage or language");
		return NULL;
	}
	s = (d3d11_shader_t *)calloc(1, sizeof(*s));
	if (!s)
		return NULL;
	draw_object_init(&s->base.object, shader_destroy);
	s->base.stage = stage;
	s->bytecode = d3d_compile(code, target, D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY);
	if (!s->bytecode)
	{
		ERROR_LOG(LOG_G3D, "Failed compiling %s", tag ? tag : "");
		draw_release(&s->base);
		return NULL;
	}
	bytes = ID3D10Blob_GetBufferPointer(s->bytecode);
	size = ID3D10Blob_GetBufferSize(s->bytecode);
	if (pixel)
	{
		hr = ID3D11Device_CreatePixelShader(SELF->device, bytes, size, NULL, &s->pixel);
		com_drop(s->bytecode);
	}
	else
		hr = ID3D11Device_CreateVertexShader(SELF->device, bytes, size, NULL, &s->vertex);
	if (SUCCEEDED(hr))
		return &s->base;
	draw_release(&s->base);
	return NULL;
}

/* ---- Pipelines ---- */

static void pipeline_destroy(DrawObject *object)
{
	d3d11_pipeline_t *p = (d3d11_pipeline_t *)object;

	com_drop(p->layout);
	com_drop(p->vertex);
	com_drop(p->pixel);
	com_drop(p->blend);
	com_drop(p->raster);
	com_drop(p->uniforms);
	free(p);
}

static void set_semantic(D3D11_INPUT_ELEMENT_DESC *element, int semantic)
{
	element->SemanticIndex = 0;
	switch (semantic)
	{
	case SEM_POSITION: element->SemanticName = "POSITION"; break;
	case SEM_COLOR0: element->SemanticName = "COLOR"; break;
	case SEM_COLOR1: element->SemanticName = "COLOR"; element->SemanticIndex = 1; break;
	case SEM_TEXCOORD0: element->SemanticName = "TEXCOORD"; break;
	case SEM_TEXCOORD1: element->SemanticName = "TEXCOORD"; element->SemanticIndex = 1; break;
	case SEM_NORMAL: element->SemanticName = "NORMAL"; break;
	case SEM_TANGENT: element->SemanticName = "TANGENT"; break;
	case SEM_BINORMAL: element->SemanticName = "BINORMAL"; break;
	default: element->SemanticName = "UNKNOWN"; break;
	}
}

static bool create_layout(d3d11_context_t *ctx, d3d11_pipeline_t *p, const InputLayoutDesc *desc, ID3DBlob *bytecode)
{
	D3D11_INPUT_ELEMENT_DESC elements[MAX_ATTRIBUTES];
	HRESULT hr;
	int i;

	for (i = 0; i < desc->numAttributes && i < MAX_ATTRIBUTES; i++)
	{
		D3D11_INPUT_ELEMENT_DESC *e = &elements[i];

		set_semantic(e, desc->attributes[i].location);
		e->Format = format_to_dxgi(desc->attributes[i].format);
		e->InputSlot = 0;
		e->AlignedByteOffset = desc->attributes[i].offset;
		e->InputSlotClass = D3D11_INPUT_PER_VERTEX_DATA;
		e->InstanceDataStepRate = 0;
	}
	p->stride = desc->stride;
	hr = ID3D11Device_CreateInputLayout(ctx->device, elements, i, ID3D10Blob_GetBufferPointer(bytecode), ID3D10Blob_GetBufferSize(bytecode), &p->layout);
	if (FAILED(hr))
		ERROR_LOG(LOG_G3D, "Failed to create the input layout: %08x", (unsigned)hr);
	return SUCCEEDED(hr);
}

static bool create_states(d3d11_context_t *ctx, d3d11_pipeline_t *p, const PipelineDesc *desc)
{
	const BlendStateDesc *blend = &desc->blend;
	D3D11_RASTERIZER_DESC rd;
	D3D11_BLEND_DESC bd;
	D3D11_BUFFER_DESC ud;

	memset(&bd, 0, sizeof(bd));
	bd.RenderTarget[0].BlendEnable = blend->enabled;
	bd.RenderTarget[0].RenderTargetWriteMask = (UINT8)blend->colorMask;
	bd.RenderTarget[0].BlendOp = blend_ops[blend->eqCol];
	bd.RenderTarget[0].BlendOpAlpha = blend_ops[blend->eqAlpha];
	bd.RenderTarget[0].SrcBlend = blend_factors[blend->srcCol];
	bd.RenderTarget[0].SrcBlendAlpha = blend_factors[blend->srcAlpha];
	bd.RenderTarget[0].DestBlend = blend_factors[blend->dstCol];
	bd.RenderTarget[0].DestBlendAlpha = blend_factors[blend->dstAlpha];
	if (FAILED(ID3D11Device_CreateBlendState(ctx->device, &bd, &p->blend)))
		return false;

	memset(&rd, 0, sizeof(rd));
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.FrontCounterClockwise = TRUE;
	rd.ScissorEnable = TRUE;
	rd.DepthClipEnable = TRUE;
	if (FAILED(ID3D11Device_CreateRasterizerState(ctx->device, &rd, &p->raster)))
		return false;

	if (!desc->uniformDesc)
		return true;
	p->uniformSize = desc->uniformDesc->uniformBufferSize;
	memset(&ud, 0, sizeof(ud));
	ud.ByteWidth = ((UINT)p->uniformSize + 15) & ~15u;
	ud.StructureByteStride = ud.ByteWidth;
	ud.Usage = D3D11_USAGE_DYNAMIC;
	ud.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	ud.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	return SUCCEEDED(ID3D11Device_CreateBuffer(ctx->device, &ud, NULL, &p->uniforms));
}

static void set_stencil_side(D3D11_DEPTH_STENCILOP_DESC *side, const StencilSetup *setup)
{
	side->StencilFunc = compares[setup->compareOp];
	side->StencilDepthFailOp = stencil_ops[setup->depthFailOp];
	side->StencilFailOp = stencil_ops[setup->failOp];
	side->StencilPassOp = stencil_ops[setup->passOp];
}

/* Direct3D 11 has the stencil masks in the state. */
static ID3D11DepthStencilState *depth_state(d3d11_context_t *ctx, const DepthStencilStateDesc *d, u8 writeMask, u8 compareMask)
{
	const u64 key = (u64)d->depthTestEnabled | (u64)d->depthWriteEnabled << 1 | (u64)d->stencilEnabled << 2 | (u64)d->depthCompare << 3
		| (u64)d->stencil.failOp << 6 | (u64)d->stencil.passOp << 9 | (u64)d->stencil.depthFailOp << 12 | (u64)d->stencil.compareOp << 15
		| (u64)writeMask << 18 | (u64)compareMask << 26;
	D3D11_DEPTH_STENCIL_DESC desc;
	d3d11_depth_state_t made;
	size_t i;

	for (i = 0; i < RBUF_LEN(ctx->depthStates); i++)
		if (ctx->depthStates[i].key == key)
			return ctx->depthStates[i].state;

	memset(&desc, 0, sizeof(desc));
	desc.DepthEnable = d->depthTestEnabled;
	desc.DepthWriteMask = d->depthWriteEnabled ? D3D11_DEPTH_WRITE_MASK_ALL : D3D11_DEPTH_WRITE_MASK_ZERO;
	desc.DepthFunc = compares[d->depthCompare];
	desc.StencilEnable = d->stencilEnabled;
	desc.StencilReadMask = compareMask;
	desc.StencilWriteMask = writeMask;
	if (d->stencilEnabled)
	{
		set_stencil_side(&desc.FrontFace, &d->stencil);
		set_stencil_side(&desc.BackFace, &d->stencil);
	}
	made.key = key;
	made.state = NULL;
	if (FAILED(ID3D11Device_CreateDepthStencilState(ctx->device, &desc, &made.state)))
		return NULL;
	if (!RBUF_TRYFIT(ctx->depthStates, RBUF_LEN(ctx->depthStates) + 1))
	{
		com_drop(made.state);
		return NULL;
	}
	RBUF_PUSH(ctx->depthStates, made);
	return made.state;
}

static DrawPipeline *create_pipeline(DrawContext *draw, const PipelineDesc *desc, const char *tag)
{
	const d3d11_shader_t *vs = (const d3d11_shader_t *)desc->vs;
	const d3d11_shader_t *fs = (const d3d11_shader_t *)desc->fs;
	d3d11_pipeline_t *p;
	int i;

	if (!vs || !fs)
		return NULL;
	p = (d3d11_pipeline_t *)calloc(1, sizeof(*p));
	if (!p)
		return NULL;
	draw_object_init(&p->base.object, pipeline_destroy);
	p->vertex = vs->vertex;
	p->pixel = fs->pixel;
	ID3D11VertexShader_AddRef(p->vertex);
	ID3D11PixelShader_AddRef(p->pixel);
	p->topology = topologies[desc->prim];
	p->depth = desc->depthStencil;
	if (!create_states(SELF, p, desc) || !create_layout(SELF, p, desc->inputLayout, vs->bytecode))
	{
		draw_release(&p->base);
		return NULL;
	}
	/* Ahead of every draw that uses them: all bits, and those of the stencil upload one at a time */
	depth_state(SELF, &p->depth, 0xFF, 0xFF);
	for (i = 0; i < 8 && p->depth.stencilEnabled; i++)
		depth_state(SELF, &p->depth, (u8)(1 << i), 0xFF);
	return &p->base;
}

static void hold_pipeline(d3d11_pipeline_t **slot, d3d11_pipeline_t *p)
{
	if (*slot == p)
		return;
	if (p)
		draw_addref(&p->base);
	if (*slot)
		draw_release(&(*slot)->base);
	*slot = p;
}

static void bind_pipeline(DrawContext *draw, DrawPipeline *pipeline)
{
	hold_pipeline(&SELF->pipeline, (d3d11_pipeline_t *)pipeline);
}

/* The states that differ from those of the pipeline before */
static void apply_pipeline(d3d11_context_t *ctx)
{
	static const float factor[4];
	const d3d11_pipeline_t *p = ctx->pipeline;
	const d3d11_pipeline_t *was = ctx->applied;
	ID3D11DeviceContext *context = ctx->context;
	const UINT offset = 0;

	if (!was || was->blend != p->blend)
		ID3D11DeviceContext_OMSetBlendState(context, p->blend, factor, 0xFFFFFFFF);
	if (was != p || ctx->stencilDirty)
		ID3D11DeviceContext_OMSetDepthStencilState(context, depth_state(ctx, &p->depth, ctx->stencilWriteMask, ctx->stencilCompareMask), ctx->stencilRef);
	if (!was || was->raster != p->raster)
		ID3D11DeviceContext_RSSetState(context, p->raster);
	if (!was || was->layout != p->layout)
		ID3D11DeviceContext_IASetInputLayout(context, p->layout);
	if (!was || was->vertex != p->vertex)
		ID3D11DeviceContext_VSSetShader(context, p->vertex, NULL, 0);
	if (!was || was->pixel != p->pixel)
		ID3D11DeviceContext_PSSetShader(context, p->pixel, NULL, 0);
	if (!was || was->topology != p->topology)
		ID3D11DeviceContext_IASetPrimitiveTopology(context, p->topology);
	ctx->stencilDirty = false;
	hold_pipeline(&ctx->applied, ctx->pipeline);

	ID3D11DeviceContext_IASetVertexBuffers(context, 0, 1, &ctx->vertices, &p->stride, &offset);
	if (p->uniforms)
	{
		ID3D11DeviceContext_VSSetConstantBuffers(context, 0, 1, &p->uniforms);
		ID3D11DeviceContext_PSSetConstantBuffers(context, 0, 1, &p->uniforms);
	}
}

/* The old contents go: that is what a dynamic buffer is for. */
static bool fill_buffer(d3d11_context_t *ctx, ID3D11Buffer *buffer, const void *data, size_t size)
{
	D3D11_MAPPED_SUBRESOURCE map;

	if (FAILED(ID3D11DeviceContext_Map(ctx->context, (ID3D11Resource *)buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &map)))
		return false;
	memcpy(map.pData, data, size);
	ID3D11DeviceContext_Unmap(ctx->context, (ID3D11Resource *)buffer, 0);
	return true;
}

static void set_uniforms(DrawContext *draw, const void *ub, size_t size)
{
	const d3d11_pipeline_t *p = SELF->pipeline;

	if (p->uniformSize != size)
	{
		ERROR_LOG(LOG_G3D, "Uniforms: %d bytes given, the pipeline takes %d", (int)size, (int)p->uniformSize);
		return;
	}
	fill_buffer(SELF, p->uniforms, ub, size);
}

static void draw_up(DrawContext *draw, const void *vertices, int count)
{
	const size_t size = (size_t)count * SELF->pipeline->stride;

	if (size > VERTEX_BYTES || !fill_buffer(SELF, SELF->vertices, vertices, size))
		return;
	apply_pipeline(SELF);
	ID3D11DeviceContext_Draw(SELF->context, count, 0);
}

/* ---- Textures ---- */

static void texture_destroy(DrawObject *object)
{
	d3d11_texture_t *t = (d3d11_texture_t *)object;

	com_drop(t->view);
	com_drop(t->texture);
	free(t);
}

/* Mapped, and not in use by the GPU: one that was used before if there is one, else a new one */
static d3d11_staging_t *map_upload(d3d11_context_t *ctx, UINT width, UINT height, DXGI_FORMAT format, D3D11_MAPPED_SUBRESOURCE *map)
{
	d3d11_staging_t *s;
	int i;

	for (i = 0; i < UPLOADS; i++)
	{
		s = &ctx->uploads[i];
		if (s->texture && s->width == width && s->height == height && s->format == format
			&& SUCCEEDED(ID3D11DeviceContext_Map(ctx->context, (ID3D11Resource *)s->texture, 0, D3D11_MAP_WRITE, D3D11_MAP_FLAG_DO_NOT_WAIT, map)))
			return s;
	}
	s = &ctx->uploads[ctx->nextUpload++ % UPLOADS];
	com_drop(s->texture);
	if (!staging_make(ctx, s, width, height, format, D3D11_CPU_ACCESS_WRITE)
		|| FAILED(ID3D11DeviceContext_Map(ctx->context, (ID3D11Resource *)s->texture, 0, D3D11_MAP_WRITE, 0, map)))
		return NULL;
	return s;
}

static void update_texture(DrawContext *draw, DrawTexture *texture, const u8 *const *data, int numLevels, TextureCallback callback, void *user)
{
	d3d11_context_t *ctx = SELF;
	d3d11_texture_t *t = (d3d11_texture_t *)texture;
	int w = texture->width;
	int h = texture->height;
	int i, y;

	for (i = 0; i < numLevels; i++)
	{
		const UINT stride = w * (UINT)DataFormatSizeInBytes(texture->format);

		if (callback)
		{
			D3D11_MAPPED_SUBRESOURCE map;
			d3d11_staging_t *s = map_upload(ctx, w, h, format_to_dxgi(texture->format), &map);

			if (!s)
				return;
			if (!callback(user, (u8 *)map.pData, data[i], w, h, 1, map.RowPitch, map.DepthPitch))
				for (y = 0; y < h; y++)
					memcpy((u8 *)map.pData + (size_t)map.RowPitch * y, data[i] + (size_t)stride * y, stride);
			ID3D11DeviceContext_Unmap(ctx->context, (ID3D11Resource *)s->texture, 0);
			ID3D11DeviceContext_CopySubresourceRegion(ctx->context, (ID3D11Resource *)t->texture, i, 0, 0, 0, (ID3D11Resource *)s->texture, 0, NULL);
		}
		else
			ID3D11DeviceContext_UpdateSubresource(ctx->context, (ID3D11Resource *)t->texture, i, NULL, data[i], stride, 0);
		w = MAX(w / 2, 1);
		h = MAX(h / 2, 1);
	}
}

static DrawTexture *create_texture(DrawContext *draw, const TextureDesc *desc)
{
	D3D11_TEXTURE2D_DESC td;
	d3d11_texture_t *t;
	HRESULT hr;

	if (desc->type != DRAW_TEX_LINEAR2D || !(format_support(draw, desc->format) & FMT_TEXTURE))
		return NULL;
	t = (d3d11_texture_t *)calloc(1, sizeof(*t));
	if (!t)
		return NULL;
	draw_object_init(&t->base.object, texture_destroy);
	t->base.width = desc->width;
	t->base.height = desc->height;
	t->base.depth = desc->depth;
	t->base.format = desc->format;

	texture_desc(&td, desc->width, desc->height, format_to_dxgi(desc->format), D3D11_BIND_SHADER_RESOURCE);
	td.MipLevels = desc->mipLevels;
	hr = ID3D11Device_CreateTexture2D(SELF->device, &td, NULL, &t->texture);
	if (SUCCEEDED(hr))
		hr = ID3D11Device_CreateShaderResourceView(SELF->device, (ID3D11Resource *)t->texture, NULL, &t->view);
	if (FAILED(hr))
	{
		draw_release(&t->base);
		return NULL;
	}
	if (desc->numInitData)
		update_texture(draw, &t->base, desc->initData, desc->numInitData, desc->initDataCallback, desc->initDataUser);
	return &t->base;
}

static void bind_native_texture(DrawContext *draw, int slot, void *texture)
{
	ID3D11ShaderResourceView *view = (ID3D11ShaderResourceView *)texture;

	ID3D11DeviceContext_PSSetShaderResources(SELF->context, slot, 1, &view);
}

static void bind_texture(DrawContext *draw, int slot, DrawTexture *texture, bool vulkanArray)
{
	bind_native_texture(draw, slot, texture ? ((d3d11_texture_t *)texture)->view : NULL);
}

static void bind_sampler(DrawContext *draw, int slot, DrawSampler *sampler)
{
	ID3D11SamplerState *state = sampler ? ((d3d11_sampler_t *)sampler)->state : NULL;

	ID3D11DeviceContext_PSSetSamplers(SELF->context, slot, 1, &state);
}

/* ---- Framebuffers ---- */

static void delayed_free(d3d11_delayed_t *r)
{
	com_drop(r->staging[0]);
	com_drop(r->staging[1]);
	free(r->pixels);
	memset(r, 0, sizeof(*r));
}

static void framebuffer_destroy(DrawObject *object)
{
	d3d11_framebuffer_t *fb = (d3d11_framebuffer_t *)object;

	delayed_free(&fb->delayed);
	com_drop(fb->colorView);
	com_drop(fb->colorTarget);
	com_drop(fb->color);
	com_drop(fb->depthView);
	com_drop(fb->depthTarget);
	com_drop(fb->depth);
	free(fb);
}

static bool make_color(d3d11_context_t *ctx, d3d11_framebuffer_t *fb)
{
	D3D11_TEXTURE2D_DESC desc;

	texture_desc(&desc, fb->base.width, fb->base.height, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE);
	return SUCCEEDED(ID3D11Device_CreateTexture2D(ctx->device, &desc, NULL, &fb->color))
		&& SUCCEEDED(ID3D11Device_CreateRenderTargetView(ctx->device, (ID3D11Resource *)fb->color, NULL, &fb->colorTarget))
		&& SUCCEEDED(ID3D11Device_CreateShaderResourceView(ctx->device, (ID3D11Resource *)fb->color, NULL, &fb->colorView));
}

static ID3D11DepthStencilView *depth_target(d3d11_context_t *ctx, ID3D11Texture2D *texture)
{
	D3D11_DEPTH_STENCIL_VIEW_DESC desc;
	ID3D11DepthStencilView *view = NULL;

	memset(&desc, 0, sizeof(desc));
	desc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
	desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
	return SUCCEEDED(ID3D11Device_CreateDepthStencilView(ctx->device, (ID3D11Resource *)texture, &desc, &view)) ? view : NULL;
}

static bool make_depth(d3d11_context_t *ctx, d3d11_framebuffer_t *fb)
{
	D3D11_SHADER_RESOURCE_VIEW_DESC view;
	D3D11_TEXTURE2D_DESC desc;

	/* Typeless, for a view that reads the depth */
	texture_desc(&desc, fb->base.width, fb->base.height, DXGI_FORMAT_R24G8_TYPELESS, D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE);
	if (FAILED(ID3D11Device_CreateTexture2D(ctx->device, &desc, NULL, &fb->depth)))
		return false;
	fb->depthTarget = depth_target(ctx, fb->depth);
	if (!fb->depthTarget)
		return false;
	memset(&view, 0, sizeof(view));
	view.Format = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
	view.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
	view.Texture2D.MipLevels = 1;
	if (FAILED(ID3D11Device_CreateShaderResourceView(ctx->device, (ID3D11Resource *)fb->depth, &view, &fb->depthView)))
	{
		WARN_LOG(LOG_G3D, "Failed to create SRV for depth buffer.");
		fb->depthView = NULL;
	}
	return true;
}

static DrawFramebuffer *create_framebuffer(DrawContext *draw, const FramebufferDesc *desc)
{
	d3d11_framebuffer_t *fb = (d3d11_framebuffer_t *)calloc(1, sizeof(*fb));

	if (!fb)
		return NULL;
	draw_object_init(&fb->base.object, framebuffer_destroy);
	fb->base.width = desc->width;
	fb->base.height = desc->height;
	if (make_color(SELF, fb) && (!desc->z_stencil || make_depth(SELF, fb)))
		return &fb->base;
	draw_release(&fb->base);
	return NULL;
}

static void set_box(D3D11_BOX *box, int x, int y, int w, int h)
{
	box->left = x;
	box->top = y;
	box->front = 0;
	box->right = x + w;
	box->bottom = y + h;
	box->back = 1;
}

static void copy_framebuffer(DrawContext *draw, DrawFramebuffer *srcfb, int x, int y, DrawFramebuffer *dstfb, int dstX, int dstY, int width, int height, int aspects, const char *tag)
{
	const bool color = aspects == DRAW_ASPECT_COLOR;
	const bool whole = width == srcfb->width && width == dstfb->width && height == srcfb->height && height == dstfb->height
		&& !x && !y && !dstX && !dstY;
	ID3D11Texture2D *src = color ? ((d3d11_framebuffer_t *)srcfb)->color : ((d3d11_framebuffer_t *)srcfb)->depth;
	ID3D11Texture2D *dst = color ? ((d3d11_framebuffer_t *)dstfb)->color : ((d3d11_framebuffer_t *)dstfb)->depth;
	D3D11_BOX box;

	if (!src || !dst)
		return;
	if (whole)
	{
		ID3D11DeviceContext_CopyResource(SELF->context, (ID3D11Resource *)dst, (ID3D11Resource *)src);
		return;
	}
	/* Of depth there are only whole copies. */
	if (!color)
		return;
	if (x < 0)
	{
		width += x;
		dstX -= x;
		x = 0;
	}
	if (y < 0)
	{
		height += y;
		dstY -= y;
		y = 0;
	}
	width = MIN(width, srcfb->width - x);
	height = MIN(height, srcfb->height - y);
	if (width <= 0 || height <= 0)
		return;
	set_box(&box, x, y, width, height);
	ID3D11DeviceContext_CopySubresourceRegion(SELF->context, (ID3D11Resource *)dst, 0, dstX, dstY, 0, (ID3D11Resource *)src, 0, &box);
}

static bool blit_framebuffer(DrawContext *draw, DrawFramebuffer *src, int srcX1, int srcY1, int srcX2, int srcY2, DrawFramebuffer *dst, int dstX1, int dstY1, int dstX2, int dstY2, int aspects, FBBlitFilter filter, const char *tag)
{
	/* caps.framebufferBlitSupported is false. */
	return false;
}

/* What arrived last is taken, and another copy put on its way: only the first one is waited for. */
static bool read_delayed(d3d11_context_t *ctx, d3d11_framebuffer_t *fb, int x, int y, int w, int h, DataFormat format, void *pixels, int stride)
{
	d3d11_delayed_t *r = &fb->delayed;
	ID3D11Resource *color = (ID3D11Resource *)fb->color;
	bool first;
	D3D11_BOX box;
	int i, row;

	if (r->width != w || r->height != h || r->x != x || r->y != y)
	{
		delayed_free(r);
		r->x = x;
		r->y = y;
		r->width = w;
		r->height = h;
	}
	if (!r->pixels)
	{
		r->pixels = (u8 *)malloc((size_t)w * h * 4);
		r->staging[0] = staging_texture(ctx, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_CPU_ACCESS_READ);
		r->staging[1] = staging_texture(ctx, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_CPU_ACCESS_READ);
		if (!r->pixels || !r->staging[0] || !r->staging[1])
		{
			delayed_free(r);
			return false;
		}
	}
	set_box(&box, x, y, w, h);
	first = !r->filled;
	if (first)
		ID3D11DeviceContext_CopySubresourceRegion(ctx->context, (ID3D11Resource *)r->staging[0], 0, 0, 0, 0, color, 0, &box);
	for (i = 0; i < 2; i++)
	{
		D3D11_MAPPED_SUBRESOURCE map;
		HRESULT hr;
		/* The older one first */
		int slot = 0;

		if (!first)
		{
			if (!r->sequence[0] && !r->sequence[1])
				break;
			slot = !r->sequence[0] || (r->sequence[1] && r->sequence[1] < r->sequence[0]);
		}
		hr = ID3D11DeviceContext_Map(ctx->context, (ID3D11Resource *)r->staging[slot], 0, D3D11_MAP_READ, first ? 0 : D3D11_MAP_FLAG_DO_NOT_WAIT, &map);
		if (hr == DXGI_ERROR_WAS_STILL_DRAWING && !first)
			break;
		if (FAILED(hr))
			return false;
		for (row = 0; row < h; row++)
			memcpy(r->pixels + (size_t)row * w * 4, (const u8 *)map.pData + (size_t)row * map.RowPitch, w * 4);
		ID3D11DeviceContext_Unmap(ctx->context, (ID3D11Resource *)r->staging[slot], 0);
		r->filled = true;
		r->sequence[slot] = 0;
		if (first)
			break;
	}
	for (i = 0; !first && i < 2; i++)
	{
		if (r->sequence[i])
			continue;
		ID3D11DeviceContext_CopySubresourceRegion(ctx->context, (ID3D11Resource *)r->staging[i], 0, 0, 0, 0, color, 0, &box);
		r->sequence[i] = ++r->submitted;
		break;
	}
	ConvertFromRGBA8888((u8 *)pixels, r->pixels, stride, w, w, h, format);
	return true;
}

static bool read_framebuffer(DrawContext *draw, DrawFramebuffer *src, int aspect, int x, int y, int w, int h, DataFormat format, void *pixels, int pixelStride, DrawReadback mode, const char *tag)
{
	d3d11_context_t *ctx = SELF;
	d3d11_framebuffer_t *fb = (d3d11_framebuffer_t *)src;
	const bool color = aspect == DRAW_ASPECT_COLOR;
	u8 *dest = (u8 *)pixels;
	D3D11_MAPPED_SUBRESOURCE map;
	d3d11_staging_t *readback;
	ID3D11Resource *staging;
	const u8 *rows;
	int i, row;

	if (fb)
	{
		w = MIN(w, src->width - x);
		h = MIN(h, src->height - y);
	}
	if (w <= 0 || h <= 0)
		return true;
	if (mode == DRAW_READBACK_OLD_DATA_OK && fb && color && read_delayed(ctx, fb, x, y, w, h, format, pixels, pixelStride))
		return true;

	if (color)
	{
		ID3D11Texture2D *from = fb ? fb->color : ctx->backbuffer;
		/* One size for all that is small */
		const bool small_one = w <= 512 && h <= 512;
		D3D11_BOX box;

		readback = &ctx->readbacks[small_one ? READBACK_SMALL : READBACK_LARGE];
		if (!from || !staging_make(ctx, readback, small_one ? 512 : w, small_one ? 512 : h, DXGI_FORMAT_R8G8B8A8_UNORM, D3D11_CPU_ACCESS_READ))
			return false;
		staging = (ID3D11Resource *)readback->texture;
		set_box(&box, x, y, w, h);
		ID3D11DeviceContext_CopySubresourceRegion(ctx->context, staging, 0, 0, 0, 0, (ID3D11Resource *)from, 0, &box);
	}
	else
	{
		/* Of depth there are only whole copies. */
		readback = &ctx->readbacks[READBACK_DEPTH];
		if (!fb || !fb->depth || !staging_make(ctx, readback, src->width, src->height, DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_CPU_ACCESS_READ))
			return false;
		staging = (ID3D11Resource *)readback->texture;
		ID3D11DeviceContext_CopyResource(ctx->context, staging, (ID3D11Resource *)fb->depth);
	}

	if (FAILED(ID3D11DeviceContext_Map(ctx->context, staging, 0, D3D11_MAP_READ, 0, &map)))
		return false;
	rows = (const u8 *)map.pData;
	if (!color)
		rows += (size_t)y * map.RowPitch + (size_t)x * 4;
	if (color)
		ConvertFromRGBA8888(dest, rows, pixelStride, map.RowPitch / 4, w, h, format);
	else if (format == DATA_FORMAT_D24_S8)
		for (row = 0; row < h; row++)
			memcpy(dest + (size_t)row * pixelStride * 4, rows + (size_t)row * map.RowPitch, w * 4);
	else if (aspect == DRAW_ASPECT_DEPTH && format == DATA_FORMAT_D32F)
		ConvertToD32F(dest, rows, pixelStride, map.RowPitch / 4, w, h, DATA_FORMAT_D24_S8);
	else if (aspect == DRAW_ASPECT_DEPTH && format == DATA_FORMAT_D16)
		ConvertToD16(dest, rows, pixelStride, map.RowPitch / 4, w, h, DATA_FORMAT_D24_S8);
	else if (aspect == DRAW_ASPECT_STENCIL && format == DATA_FORMAT_S8)
		for (row = 0; row < h; row++)
		{
			const u32 *source = (const u32 *)(rows + (size_t)row * map.RowPitch);

			for (i = 0; i < w; i++)
				dest[(size_t)row * pixelStride + i] = (u8)(source[i] >> 24);
		}
	ID3D11DeviceContext_Unmap(ctx->context, staging, 0);
	return true;
}

static void framebuffer_size(DrawContext *draw, DrawFramebuffer *fbo, int *w, int *h)
{
	*w = fbo ? fbo->width : SELF->backbufferWidth;
	*h = fbo ? fbo->height : SELF->backbufferHeight;
}

/* ---- What is drawn to ---- */

static void hold_targets(d3d11_context_t *ctx, ID3D11RenderTargetView *color, ID3D11DepthStencilView *depth)
{
	if (color)
		ID3D11RenderTargetView_AddRef(color);
	if (depth)
		ID3D11DepthStencilView_AddRef(depth);
	com_drop(ctx->colorTarget);
	com_drop(ctx->depthTarget);
	ctx->colorTarget = color;
	ctx->depthTarget = depth;
}

static void clear_target(DrawContext *draw, int aspects, u32 colorval, float depth, int stencil)
{
	const UINT flags = ((aspects & DRAW_ASPECT_DEPTH) ? D3D11_CLEAR_DEPTH : 0) | ((aspects & DRAW_ASPECT_STENCIL) ? D3D11_CLEAR_STENCIL : 0);

	if ((aspects & DRAW_ASPECT_COLOR) && SELF->colorTarget)
	{
		float color[4];

		Uint8x4ToFloat4(color, colorval);
		ID3D11DeviceContext_ClearRenderTargetView(SELF->context, SELF->colorTarget, color);
	}
	if (flags && SELF->depthTarget)
		ID3D11DeviceContext_ClearDepthStencilView(SELF->context, SELF->depthTarget, flags, depth, (UINT8)stencil);
}

static void bind_target(DrawContext *draw, DrawFramebuffer *fbo, const RenderPassInfo *rp, const char *tag)
{
	d3d11_context_t *ctx = SELF;
	d3d11_framebuffer_t *fb = (d3d11_framebuffer_t *)fbo;
	ID3D11RenderTargetView *color = fb ? fb->colorTarget : ctx->backbufferTarget;
	ID3D11DepthStencilView *depth = fb ? fb->depthTarget : ctx->backbufferDepthTarget;
	const int clear = (rp->color == DRAW_LOAD_CLEAR ? DRAW_ASPECT_COLOR : 0) | (rp->depth == DRAW_LOAD_CLEAR ? DRAW_ASPECT_DEPTH : 0)
		| (rp->stencil == DRAW_LOAD_CLEAR ? DRAW_ASPECT_STENCIL : 0);

	if (color != ctx->colorTarget || depth != ctx->depthTarget)
	{
		/* The first slot may well have it as a texture. */
		if (fb)
			bind_native_texture(draw, 0, NULL);
		ID3D11DeviceContext_OMSetRenderTargets(ctx->context, 1, &color, depth);
		hold_targets(ctx, color, depth);
	}
	if (clear)
		clear_target(draw, clear, rp->clearColor, rp->clearDepth, rp->clearStencil);
	if (ctx->invalidation)
		ctx->invalidation(ctx->invalidationUser, INVALIDATE_RENDER_PASS_STATE);
}

static void bind_framebuffer_texture(DrawContext *draw, DrawFramebuffer *fbo, int binding, int aspect, int layer)
{
	const d3d11_framebuffer_t *fb = (const d3d11_framebuffer_t *)fbo;
	ID3D11ShaderResourceView *view = aspect == DRAW_ASPECT_COLOR ? fb->colorView : aspect == DRAW_ASPECT_DEPTH ? fb->depthView : NULL;

	if (view)
		bind_native_texture(draw, binding, view);
}

/* ---- State ---- */

static void set_scissor(DrawContext *draw, int left, int top, int width, int height)
{
	D3D11_RECT rect;

	rect.left = left;
	rect.top = top;
	rect.right = left + width;
	rect.bottom = top + height;
	ID3D11DeviceContext_RSSetScissorRects(SELF->context, 1, &rect);
}

static void set_viewport(DrawContext *draw, const DrawViewport *v)
{
	D3D11_VIEWPORT viewport;

	viewport.TopLeftX = v->TopLeftX;
	viewport.TopLeftY = v->TopLeftY;
	viewport.Width = v->Width;
	viewport.Height = v->Height;
	viewport.MinDepth = v->MinDepth;
	viewport.MaxDepth = v->MaxDepth;
	ID3D11DeviceContext_RSSetViewports(SELF->context, 1, &viewport);
}

static void set_stencil(DrawContext *draw, u8 refValue, u8 writeMask, u8 compareMask)
{
	SELF->stencilRef = refValue;
	SELF->stencilWriteMask = writeMask;
	SELF->stencilCompareMask = compareMask;
	SELF->stencilDirty = true;
}

static void invalidate(DrawContext *draw)
{
	hold_pipeline(&SELF->applied, NULL);
	hold_pipeline(&SELF->pipeline, NULL);
}

static void set_invalidation_callback(DrawContext *draw, InvalidationCallback callback, void *user)
{
	SELF->invalidation = callback;
	SELF->invalidationUser = user;
}

/* ---- The context ---- */

static void begin_frame(DrawContext *draw)
{
	/* The frontend drew on this context since. All of a pipeline is set again with the next draw. */
	hold_pipeline(&SELF->applied, NULL);
	ID3D11DeviceContext_OMSetRenderTargets(SELF->context, 1, &SELF->colorTarget, SELF->depthTarget);
}

static void end_frame(DrawContext *draw)
{
	hold_pipeline(&SELF->pipeline, NULL);
}

static void present(DrawContext *draw)
{
	hold_targets(SELF, NULL, NULL);
	draw->frameCount++;
}

static u64 native_object(DrawContext *draw, DrawNative what, void *object)
{
	switch (what)
	{
	case DRAW_NATIVE_DEVICE: return (u64)(uintptr_t)SELF->device;
	case DRAW_NATIVE_CONTEXT: return (u64)(uintptr_t)SELF->context;
	case DRAW_NATIVE_DEVICE_EX: return (u64)(uintptr_t)SELF->device1;
	case DRAW_NATIVE_FEATURE_LEVEL: return (u64)SELF->featureLevel;
	case DRAW_NATIVE_TEXTURE_VIEW: return (u64)(uintptr_t)((d3d11_texture_t *)object)->view;
	default: return 0;
	}
}

static void drop_backbuffer_depth(d3d11_context_t *ctx)
{
	com_drop(ctx->backbufferDepthTarget);
	com_drop(ctx->backbufferDepth);
}

static void handle_event(DrawContext *draw, DrawEvent event, int width, int height, void *param1, void *param2)
{
	d3d11_context_t *ctx = SELF;
	const bool bound = ctx->backbufferTarget && ctx->colorTarget == ctx->backbufferTarget;

	if (event == DRAW_EVENT_LOST_BACKBUFFER)
	{
		if (bound || (ctx->depthTarget && ctx->depthTarget == ctx->backbufferDepthTarget))
		{
			ID3D11DeviceContext_OMSetRenderTargets(ctx->context, 0, NULL, NULL);
			hold_targets(ctx, NULL, NULL);
		}
		drop_backbuffer_depth(ctx);
		ctx->backbufferTarget = NULL;
		ctx->backbuffer = NULL;
	}
	else if (event == DRAW_EVENT_GOT_BACKBUFFER)
	{
		/* Bound only if the one that it replaces was: the frame binds the backbuffer when it draws to it. One of the
		 * same size keeps the depth buffer: libretro hands over another every frame when it has several. */
		ctx->backbufferTarget = (ID3D11RenderTargetView *)param1;
		ctx->backbuffer = (ID3D11Texture2D *)param2;
		if (!ctx->backbufferDepthTarget || ctx->backbufferWidth != width || ctx->backbufferHeight != height)
		{
			D3D11_TEXTURE2D_DESC desc;

			drop_backbuffer_depth(ctx);
			texture_desc(&desc, width, height, DXGI_FORMAT_D24_UNORM_S8_UINT, D3D11_BIND_DEPTH_STENCIL);
			if (SUCCEEDED(ID3D11Device_CreateTexture2D(ctx->device, &desc, NULL, &ctx->backbufferDepth)))
				ctx->backbufferDepthTarget = depth_target(ctx, ctx->backbufferDepth);
		}
		ctx->backbufferWidth = width;
		ctx->backbufferHeight = height;
		if (bound)
		{
			ID3D11DeviceContext_OMSetRenderTargets(ctx->context, 1, &ctx->backbufferTarget, ctx->backbufferDepthTarget);
			hold_targets(ctx, ctx->backbufferTarget, ctx->backbufferDepthTarget);
		}
	}
}

static void destroy(DrawContext *draw)
{
	d3d11_context_t *ctx = SELF;
	ID3D11ShaderResourceView *none[MAX_TEXTURE_SLOTS];
	size_t i;

	draw_destroy_presets(draw);
	invalidate(draw);
	hold_targets(ctx, NULL, NULL);
	memset(none, 0, sizeof(none));
	ID3D11DeviceContext_OMSetRenderTargets(ctx->context, 0, NULL, NULL);
	ID3D11DeviceContext_PSSetShaderResources(ctx->context, 0, MAX_TEXTURE_SLOTS, none);
	drop_backbuffer_depth(ctx);
	for (i = 0; i < RBUF_LEN(ctx->depthStates); i++)
		com_drop(ctx->depthStates[i].state);
	RBUF_FREE(ctx->depthStates);
	for (i = 0; i < UPLOADS; i++)
		com_drop(ctx->uploads[i].texture);
	for (i = 0; i < READBACKS; i++)
		com_drop(ctx->readbacks[i].texture);
	com_drop(ctx->vertices);
	com_drop(ctx->device1);
	com_drop(ctx->context);
	com_drop(ctx->device);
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

static DrawVendor find_vendor(ID3D11Device *device)
{
	IDXGIDevice *dxgi = NULL;
	IDXGIAdapter *adapter = NULL;
	DXGI_ADAPTER_DESC desc;

	memset(&desc, 0, sizeof(desc));
	if (SUCCEEDED(ID3D11Device_QueryInterface(device, &IID_IDXGIDevice, (void **)&dxgi))
		&& SUCCEEDED(IDXGIDevice_GetAdapter(dxgi, &adapter)))
		IDXGIAdapter_GetDesc(adapter, &desc);
	com_drop(adapter);
	com_drop(dxgi);
	switch (desc.VendorId)
	{
	case 0x10DE: return DRAW_VENDOR_NVIDIA;
	case 0x1002:
	case 0x1022: return DRAW_VENDOR_AMD;
	case 0x163C:
	case 0x8086:
	case 0x8087: return DRAW_VENDOR_INTEL;
	default: return DRAW_VENDOR_UNKNOWN;
	}
}

DrawContext *T3DCreateD3D11Context(ID3D11Device *device, ID3D11DeviceContext *context, D3D_FEATURE_LEVEL featureLevel)
{
	d3d11_context_t *ctx = (d3d11_context_t *)calloc(1, sizeof(*ctx));
	D3D11_BUFFER_DESC desc;
	DeviceCaps *caps;

	if (!ctx)
		return NULL;
	ctx->base.ops = &ops;
	ctx->device = device;
	ctx->context = context;
	ctx->featureLevel = featureLevel;
	ctx->stencilWriteMask = 0xFF;
	ctx->stencilCompareMask = 0xFF;
	ID3D11Device_AddRef(device);
	ID3D11DeviceContext_AddRef(context);
	if (FAILED(ID3D11Device_QueryInterface(device, &IID_ID3D11Device1, (void **)&ctx->device1)))
		ctx->device1 = NULL;

	caps = &ctx->base.caps;
	caps->vendor = find_vendor(device);
	caps->maxTextureSize = featureLevel >= D3D_FEATURE_LEVEL_11_0 ? 16384 : featureLevel >= D3D_FEATURE_LEVEL_10_0 ? 8192
		: featureLevel >= D3D_FEATURE_LEVEL_9_3 ? 4096 : 2048;
	if (featureLevel >= D3D_FEATURE_LEVEL_10_0)
	{
		caps->dualSourceBlend = true;
		caps->depthClampSupported = true;
		caps->maxClipDistances = 8;
		caps->maxCullDistances = 8;
	}
	caps->fragmentShaderFullPrecisionFloat = true;
	caps->framebufferCopySupported = true;
	caps->preferredDepthBufferFormat = DATA_FORMAT_D24_S8;
	caps->textureDepthSupported = true;
	caps->texture3DSupported = true;
	caps->anisoSupported = true;
	caps->fragmentShaderDepthWriteSupported = true;
	caps->blendMinMaxSupported = true;
	caps->multiSampleLevelsMask = 1;
	caps->samplerLodControl = true;
	shader_language_init(&ctx->base.shaderLanguageDesc, HLSL_D3D11);

	memset(&desc, 0, sizeof(desc));
	desc.ByteWidth = VERTEX_BYTES;
	desc.Usage = D3D11_USAGE_DYNAMIC;
	desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(ID3D11Device_CreateBuffer(device, &desc, NULL, &ctx->vertices)))
	{
		destroy(&ctx->base);
		return NULL;
	}
	return &ctx->base;
}
