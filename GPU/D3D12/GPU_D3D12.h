/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

/* The PSP's GPU on Direct3D 12: GPU/Vulkan's part. Draws go through the device core of Common/GPU/D3D12/psp_d3d12.h;
 * framebuffers, the 2D passes and presentation through thin3d on the same core. */

#pragma once

#include "Common/Data/Collections/KeyMap.h"
#include "Common/GPU/Shader.h"
#include "Common/GPU/thin3d.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/D3D12/psp_d3d12_game.h"
#include "GPU/GPUCommonHW.h"

#ifdef __cplusplus
extern "C" {
#endif

struct d3d12_draw_engine;

/* ---- Shaders ---- */

/* A game shader: a module of the shader bank, found by the Vulkan GLSL its ID generates, and the block of
 * specialization words that source set. One container serves every ID of the module; nothing compiles. */
typedef struct d3d12_shader
{
	uint64_t specAddress;   /* where the device reads its words */
	uint32_t bankId;        /* D3D12_BANK_VS_ID / D3D12_BANK_PS_ID; a vertex shader's without the mask */
	uint8_t linkMask;       /* a pixel shader's: the locations it reads */
	bool valid;
} d3d12_shader_t;

typedef struct d3d12_uniforms
{
	UB_VS_FS_Base base;
	UB_VS_Lights lights;
} d3d12_uniforms_t;

typedef struct d3d12_shaders
{
	DrawContext *draw;
	pd3d12_t *device;
	ShaderLanguageDesc compat;
	key_map_t vertex;       /* d3d12_shader_t by ID */
	key_map_t fragment;
	char *code;
	d3d12_uniforms_t *uniforms;
	FShaderID lastFSID;
	VShaderID lastVSID;
	bool warned;
} d3d12_shaders_t;

/* From zeros. False if there is no memory */
bool d3d12_shaders_init(d3d12_shaders_t *s, DrawContext *draw);
void d3d12_shaders_free(d3d12_shaders_t *s);
void d3d12_shaders_clear(d3d12_shaders_t *s);
void d3d12_shaders_device_lost(d3d12_shaders_t *s);
void d3d12_shaders_device_restore(d3d12_shaders_t *s, DrawContext *draw);
void d3d12_shaders_ids(d3d12_shaders_t *s, u32 vertexType, const ComputedPipelineState *pipelineState, bool useHWTransform, ClipInfoFlags clipInfoFlags, VShaderID *vsid, FShaderID *fsid);
/* Always a shader: one the bank has not is not valid. */
const d3d12_shader_t *d3d12_vertex_shader(d3d12_shaders_t *s, VShaderID id);
const d3d12_shader_t *d3d12_fragment_shader(d3d12_shaders_t *s, FShaderID id);
/* The dirty uniforms, into the blocks. Returns which they were. */
uint64_t d3d12_update_uniforms(d3d12_shaders_t *s, bool pixelMapped);

/* ---- Pipelines ---- */

/* The pipeline states themselves are the device core's, kept by what they are made of and made again at load from the
 * file of their keys. */
typedef struct d3d12_pipelines
{
	pd3d12_t *device;
	key_map_t map;          /* pd3d12_pipeline_t; NULL for one that failed */
} d3d12_pipelines_t;

/* From zeros */
void d3d12_pipelines_init(d3d12_pipelines_t *p, pd3d12_t *device);
void d3d12_pipelines_free(d3d12_pipelines_t *p);
void d3d12_pipelines_clear(d3d12_pipelines_t *p);
/* NULL if the draw has to be skipped. decFmt is NULL for transformed vertices, and color1 says whether these have a
 * second color. */
pd3d12_pipeline_t *d3d12_pipeline(d3d12_pipelines_t *p, pd3d12_layout_t *layout, const pd3d12_game_key_t *raster, const DecVtxFormat *decFmt, const d3d12_shader_t *vs, const d3d12_shader_t *fs, bool color1);

/* ---- Textures ---- */

/* Decoded on the CPU into the command list's upload memory. Texture replacement packs go through the common plan; scaling
 * in compute shaders is not carried over from Vulkan. */
typedef struct d3d12_textures
{
	texture_cache_t base;
	pd3d12_t *device;
	struct d3d12_draw_engine *drawEngine;
	key_map_t samplers;     /* the device core's numbers of them, by SamplerCacheKey */
	/* What the draw binds: the texture of the last apply, a framebuffer's included */
	pd3d12_texture_t *texture;
	unsigned sampler;
} d3d12_textures_t;

/* From zeros. It is freed by its ops. */
void d3d12_textures_init(d3d12_textures_t *t, DrawContext *draw, draw2d_t *draw2D);

/* ---- Drawing ---- */

/* Vertices, indices and uniform blocks go into the upload memory of the device core's command list, and the draws straight
 * onto that list. */
typedef struct d3d12_draw_engine
{
	draw_engine_t base;
	DrawContext *draw;
	pd3d12_t *device;
	pd3d12_layout_t *layout;
	struct pd3d12_motion *motionPass;

	d3d12_shaders_t *shaders;
	d3d12_pipelines_t *pipelines;
	d3d12_textures_t *textures;
	framebuffer_manager_t *framebuffers;

	pd3d12_pipeline_t *lastPipeline;
	bool lastUsesBlendConstant;
	GEPrimitiveType lastPrim;
	uint64_t vsSpec;
	uint64_t fsSpec;

	pd3d12_texture_t *texture;
	unsigned sampler;
	pd3d12_texture_t *boundSecondary;
	pd3d12_texture_t *boundDepal;
	bool boundDepalSmoothed;
	unsigned samplerNearest;
	unsigned samplerLinear;

	/* The uniform blocks in the list's upload memory: pushed again when they change and with every new list */
	uint64_t dirtyUniforms;
	uint64_t baseAddress;
	uint64_t lightAddress;
	unsigned uboSerial;

	/* The state, as it is in a pipeline and what is set on the command list with a draw */
	pd3d12_game_key_t key;
	float viewport[4];
	int scissor[4];
	uint32_t blendColor;
	bool useStencil;
	uint8_t stencilRef;
	FBOTexState fboTexBindState;
} d3d12_draw_engine_t;

/* From zeros */
void d3d12_draw_engine_init(d3d12_draw_engine_t *e, DrawContext *draw);
void d3d12_draw_engine_free(d3d12_draw_engine_t *e);
void d3d12_draw_engine_begin_frame(d3d12_draw_engine_t *e);
/* What is bound isn't any more. */
void d3d12_draw_engine_dirty(d3d12_draw_engine_t *e);
void d3d12_draw_engine_set_depal(d3d12_draw_engine_t *e, pd3d12_texture_t *depal, bool smooth);

#ifdef __cplusplus
}
#endif
