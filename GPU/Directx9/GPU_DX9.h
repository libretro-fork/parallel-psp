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

/* The PSP's GPU on Direct3D 9, with shader model 3 or 2 */

#pragma once

#ifndef COBJMACROS
#define COBJMACROS
#endif

#include "Common/CommonWindows.h"
#include <d3d9.h>

#include "Common/Data/Collections/KeyMap.h"
#include "Common/GPU/D3D9/D3D9ShaderCode.h"
#include "Common/GPU/thin3d.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/GPUCommonHW.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Shaders ---- */

/* What an ID asks of Common/GPU/D3D9/D3D9ShaderCode.c. (The rest of a description is of the device and of
 * the game's settings.) */
void DescribeVertexShaderDX9(VShaderID id, d3d9sc_vertex_desc_t *desc);
void DescribeFragmentShaderDX9(FShaderID id, d3d9sc_pixel_desc_t *desc);

/* As the vertex shaders' constants are */
typedef struct d3d9_uniforms
{
	UB_VS_FS_Base base;
	float halfPixel[4];
	UB_VS_Lights lights;
} d3d9_uniforms_t;

typedef struct d3d9_shaders
{
	DrawContext *draw;
	IDirect3DDevice9 *device;
	/* What the device draws with: shaders of this model, and vertices with (or without) these types */
	enum d3d9sc_model model;
	bool bgraColors;
	bool shortNormals;

	key_map_t vertex;               /* IDirect3DVertexShader9 by ID; NULL if it failed */
	key_map_t fragment;             /* IDirect3DPixelShader9 */
	d3d9_uniforms_t *uniforms;
	d3d9sc_code_t code;

	IDirect3DVertexShader9 *lastVertex;
	IDirect3DPixelShader9 *lastFragment;
	VShaderID lastVSID;
	FShaderID lastFSID;
} d3d9_shaders_t;

/* From zeros. False if there is no memory */
bool d3d9_shaders_init(d3d9_shaders_t *s, DrawContext *draw);
void d3d9_shaders_free(d3d9_shaders_t *s);
void d3d9_shaders_clear(d3d9_shaders_t *s);
void d3d9_shaders_device_lost(d3d9_shaders_t *s);
void d3d9_shaders_device_restore(d3d9_shaders_t *s, DrawContext *draw);
/* Something else has set shaders and constants. */
void d3d9_shaders_dirty(d3d9_shaders_t *s);
/* Sets the shaders of the state, and the uniforms. False if there are none */
bool d3d9_shaders_apply(d3d9_shaders_t *s, u32 vertexType, const ComputedPipelineState *pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags, bool pixelMapped);

/* ---- Textures ---- */

typedef struct d3d9_textures
{
	texture_cache_t base;
	IDirect3DDevice9 *device;
	int maxAnisotropy;
	IDirect3DBaseTexture9 *lastBound;       /* D3D9_INVALID_TEX: not known */
	/* A level with red and blue the other way round, before it goes into the texture */
	u8 *upload;
	size_t uploadSize;
} d3d9_textures_t;

/* From zeros. It is freed by its ops. */
void d3d9_textures_init(d3d9_textures_t *t, DrawContext *draw, draw2d_t *draw2D);
void d3d9_textures_forget_last(d3d9_textures_t *t);

/* ---- Drawing ---- */

typedef struct d3d9_draw_engine
{
	draw_engine_t base;
	DrawContext *draw;
	IDirect3DDevice9 *device;
	DWORD declTypes;                /* D3DDTCAPS_* */

	d3d9_shaders_t *shaders;
	d3d9_textures_t *textures;
	framebuffer_manager_t *framebuffers;

	IDirect3DVertexBuffer9 *vertices;
	IDirect3DIndexBuffer9 *indices;
	unsigned vertexOffset;
	unsigned indexOffset;
	unsigned vertexCapacity;
	unsigned indexCapacity;

	key_map_t declarations;         /* IDirect3DVertexDeclaration9 by the GE's vertex type; NULL if it failed */
	IDirect3DVertexDeclaration9 *transformedDeclaration;
	FBOTexState fboTexBindState;
} d3d9_draw_engine_t;

/* From zeros */
void d3d9_draw_engine_init(d3d9_draw_engine_t *e, DrawContext *draw);
void d3d9_draw_engine_free(d3d9_draw_engine_t *e);

/* StateMappingDX9.c */
void d3d9_apply_state(d3d9_draw_engine_t *e, int prim);

#ifdef __cplusplus
}
#endif
