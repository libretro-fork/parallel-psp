/* Copyright (c) 2012- PPSSPP Project.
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

/* The PSP's GPU on Direct3D 11 */

#pragma once

#ifndef COBJMACROS
#define COBJMACROS
#endif

#include "Common/CommonWindows.h"
#include <d3d11.h>
#include <d3d11_1.h>

#include "Common/Data/Collections/KeyMap.h"
#include "Common/GPU/thin3d.h"
#include "Common/LogC.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GPUCommonHW.h"

#ifdef __cplusplus
extern "C" {
#endif

#define D3D11_CHECK(x) \
	do \
	{ \
		if (FAILED(x)) \
			ERROR_LOG(LOG_G3D, "Failed: %s", #x); \
	} while (0)

/* HLSL to bytecode. NULL if it has errors, which are logged */
ID3DBlob *d3d11_compile(const char *code, const char *target);

/* ---- Shaders ---- */

typedef struct d3d11_vertex_shader
{
	ID3D11VertexShader *module;     /* NULL if it failed */
	ID3DBlob *bytecode;             /* for the input layouts */
} d3d11_vertex_shader_t;

typedef struct d3d11_uniforms
{
	UB_VS_FS_Base base;
	UB_VS_Lights lights;
} d3d11_uniforms_t;

typedef struct d3d11_shaders
{
	DrawContext *draw;
	ID3D11Device *device;
	ID3D11DeviceContext *context;
	D3D_FEATURE_LEVEL featureLevel;
	key_map_t vertex;               /* d3d11_vertex_shader_t by ID */
	key_map_t fragment;             /* ID3D11PixelShader by ID; NULL if it failed */
	char *code;
	/* Copied to the constant buffers when they change */
	d3d11_uniforms_t *uniforms;
	ID3D11Buffer *baseBuffer;
	ID3D11Buffer *lightBuffer;

	const d3d11_vertex_shader_t *lastVertex;
	ID3D11PixelShader *lastFragment;
	VShaderID lastVSID;
	FShaderID lastFSID;
} d3d11_shaders_t;

/* From zeros. False if there is no memory */
bool d3d11_shaders_init(d3d11_shaders_t *s, DrawContext *draw);
void d3d11_shaders_free(d3d11_shaders_t *s);
void d3d11_shaders_clear(d3d11_shaders_t *s);
void d3d11_shaders_device_lost(d3d11_shaders_t *s);
void d3d11_shaders_device_restore(d3d11_shaders_t *s, DrawContext *draw);
/* Sets the shaders of the state, and the uniforms. NULL if they can't be compiled */
const d3d11_vertex_shader_t *d3d11_shaders_apply(d3d11_shaders_t *s, u32 vertexType, const ComputedPipelineState *pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags, bool pixelMapped);

/* ---- Textures ---- */

typedef struct d3d11_textures
{
	texture_cache_t base;
	ID3D11Device *device;
	ID3D11DeviceContext *context;
	key_map_t samplers;             /* ID3D11SamplerState by SamplerCacheKey */
	ID3D11SamplerState *samplerPoint;
	ID3D11SamplerState *samplerLinear;
	ID3D11ShaderResourceView *lastBound;    /* D3D11_INVALID_TEX: not known */
	/* The levels of a texture, reused. More than a cap goes back after the texture. */
	u8 *scratch;
	size_t scratchSize;
} d3d11_textures_t;

/* From zeros. It is freed by its ops. */
void d3d11_textures_init(d3d11_textures_t *t, DrawContext *draw, draw2d_t *draw2D);

/* ---- Drawing ---- */

/* State objects are cached, by keys that they are made from. */
typedef union d3d11_blend_key
{
	uint64_t value;
	struct
	{
		unsigned int blendEnable : 1;
		unsigned int srcColor : 5;      /* D3D11_BLEND */
		unsigned int destColor : 5;
		unsigned int srcAlpha : 5;
		unsigned int destAlpha : 5;
		unsigned int blendOpColor : 3;  /* D3D11_BLEND_OP */
		unsigned int blendOpAlpha : 3;
		unsigned int logicOpEnable : 1;
		unsigned int logicOp : 4;       /* D3D11_LOGIC_OP */
		unsigned int colorWriteMask : 4;
	} b;
} d3d11_blend_key_t;

typedef union d3d11_depth_key
{
	uint64_t value;
	struct
	{
		unsigned int depthTestEnable : 1;
		unsigned int depthWriteEnable : 1;
		unsigned int depthCompareOp : 4;        /* D3D11_COMPARISON_FUNC */
		unsigned int stencilTestEnable : 1;
		unsigned int stencilCompareFunc : 4;
		unsigned int stencilPassOp : 4;         /* D3D11_STENCIL_OP */
		unsigned int stencilFailOp : 4;
		unsigned int stencilDepthFailOp : 4;
		unsigned int stencilWriteMask : 8;      /* Unfortunately these are baked into the state. */
		unsigned int stencilCompareMask : 8;
	} b;
} d3d11_depth_key_t;

typedef union d3d11_raster_key
{
	uint32_t value;
	struct
	{
		unsigned int cullMode : 2;              /* D3D11_CULL_MODE */
		unsigned int depthClipEnable : 1;
	} b;
} d3d11_raster_key_t;

typedef struct d3d11_push
{
	ID3D11Buffer *buffer;
	size_t position;
	size_t size;
	bool discard;
} d3d11_push_t;

typedef struct d3d11_draw_engine
{
	draw_engine_t base;
	DrawContext *draw;              /* for framebuffer related things */
	ID3D11Device *device;
	ID3D11Device1 *device1;         /* NULL before Direct3D 11.1 */
	ID3D11DeviceContext *context;

	d3d11_shaders_t *shaders;
	d3d11_textures_t *textures;
	framebuffer_manager_t *framebuffers;

	d3d11_push_t vertices;
	d3d11_push_t indices;

	/* These are never trimmed, although D3D11 allows only 4096 unique state objects per type. That's deliberate: games
	 * use far fewer combinations, and eviction would cost more than it's worth. */
	key_map_t layouts;              /* ID3D11InputLayout by shader and vertex format */
	key_map_t blends;               /* ID3D11BlendState */
	key_map_t depths;               /* ID3D11DepthStencilState */
	key_map_t rasters;              /* ID3D11RasterizerState */

	/* Of the last state; the maps own them */
	ID3D11BlendState *blendState;
	ID3D11DepthStencilState *depthState;
	ID3D11RasterizerState *rasterState;
	d3d11_blend_key_t blendKey;
	d3d11_depth_key_t depthKey;
	d3d11_raster_key_t rasterKey;
	uint32_t blendColor;
	uint8_t stencilRef;
	DrawViewport viewport;
	D3D11_RECT scissor;
} d3d11_draw_engine_t;

/* From zeros */
void d3d11_draw_engine_init(d3d11_draw_engine_t *e, DrawContext *draw);
void d3d11_draw_engine_free(d3d11_draw_engine_t *e);
void d3d11_draw_engine_begin_frame(d3d11_draw_engine_t *e);
void d3d11_draw_engine_clear_layouts(d3d11_draw_engine_t *e);

/* StateMappingD3D11.c: The first only works the state out. */
void d3d11_convert_state(d3d11_draw_engine_t *e, int prim);
void d3d11_set_state(d3d11_draw_engine_t *e, bool setStencil, uint8_t stencilValue);

#ifdef __cplusplus
}
#endif
