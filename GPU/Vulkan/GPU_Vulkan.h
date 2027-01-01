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

#pragma once

#include "Common/Data/Collections/KeyMap.h"
#include "Common/GPU/Vulkan/VulkanRenderManager.h"
#include "Common/GPU/thin3d.h"
#include "Common/LogC.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/ShaderBindings.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/Common/TextureRecycler.h"
#include "GPU/Common/temporal_upscaler.h"
#include "GPU/GPUCommonHW.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Shaders ---- */

typedef struct vk_stage
{
	u64 id;
	u32 flags;                      /* FRAGMENT_SHADER_* */
	vkr_shader_t *shader;
} vk_stage_t;

typedef struct vk_uniforms
{
	UB_VS_FS_Base base;
	UB_VS_Lights lights;
} vk_uniforms_t;

typedef struct vk_shaders
{
	DrawContext *draw;
	VulkanContext *vulkan;
	ShaderLanguageDesc language;
	key_map_t vertex;               /* vk_stage_t by ID */
	key_map_t fragment;
	char *code;
	vk_uniforms_t *uniforms;        /* As they are copied to memory that the GPU reads */
	VShaderID last_vs;
	FShaderID last_fs;
} vk_shaders_t;

/* From zeros. False if there is no memory */
bool vk_shaders_init(vk_shaders_t *s, DrawContext *draw);
void vk_shaders_free(vk_shaders_t *s);
void vk_shaders_clear(vk_shaders_t *s);
void vk_shaders_device_lost(vk_shaders_t *s);
void vk_shaders_device_restore(vk_shaders_t *s, DrawContext *draw);
void vk_shaders_ids(vk_shaders_t *s, u32 vertexType, const ComputedPipelineState *state, bool hardware, ClipInfoFlags clip, VShaderID *vs, FShaderID *fs);
/* Those of an ID. NULL if there is no memory */
const vk_stage_t *vk_vertex_stage(vk_shaders_t *s, VShaderID id);
const vk_stage_t *vk_fragment_stage(vk_shaders_t *s, FShaderID id);
/* The uniforms that are dirty, into their blocks. Returns which they were. */
u64 vk_update_uniforms(vk_shaders_t *s, bool pixelMapped);

/* ---- Pipelines ---- */

/* An enable that is 0 has 0 in all that it is for as well. There is no padding.
 * In the shader cache on disk, as part of the key: changing either requires bumping CACHE_VERSION in PipelineManagerVulkan.c. */
typedef struct vk_raster_key
{
	u32 blendEnable : 1;
	u32 srcColor : 5;               /* VkBlendFactor */
	u32 destColor : 5;
	u32 srcAlpha : 5;
	u32 destAlpha : 5;
	u32 blendOpColor : 3;           /* VkBlendOp */
	u32 blendOpAlpha : 3;
	u32 logicOpEnable : 1;
	u32 logicOp : 4;                /* VkLogicOp */
	u32 colorWriteMask : 4;

	u32 depthClampEnable : 1;
	u32 depthTestEnable : 1;
	u32 depthWriteEnable : 1;
	u32 depthCompareOp : 3;         /* VkCompareOp */
	u32 stencilTestEnable : 1;
	u32 stencilCompareOp : 3;       /* VkCompareOp. The masks and the reference aren't of the pipeline. */
	u32 stencilPassOp : 4;          /* VkStencilOp */
	u32 stencilFailOp : 4;
	u32 stencilDepthFailOp : 4;
	u32 cullMode : 2;               /* VkCullModeFlagBits */
	u32 topology : 4;               /* VkPrimitiveTopology */
} vk_raster_key_t;

typedef struct vk_pipeline_key
{
	vk_raster_key_t raster;
	VShaderID vs;
	FShaderID fs;
	u32 format;                     /* of decoded vertices, not that of the source */
	u32 hardware;                   /* or the vertices are transformed already, and format is 0. */
} vk_pipeline_key_t;

typedef struct vk_pipelines
{
	vk_render_manager_t *render;    /* NULL without a device */
	VkPipelineCache cache;
	key_map_t map;                  /* vkr_pipeline_t by vk_pipeline_key_t. NULL for one that failed */
} vk_pipelines_t;

/* From zeros */
void vk_pipelines_init(vk_pipelines_t *p, DrawContext *draw);
void vk_pipelines_device_lost(vk_pipelines_t *p);
/* Their shaders go after them. */
void vk_pipelines_clear(vk_pipelines_t *p);
void vk_pipelines_free(vk_pipelines_t *p);
void vk_pipelines_drop_multisampled(vk_pipelines_t *p);
/* NULL if the draw has to be skipped. format is NULL for transformed vertices. */
vkr_pipeline_t *vk_pipeline(vk_pipelines_t *p, vk_shaders_t *s, vkr_layout_t *layout, const vk_raster_key_t *raster, const DecVtxFormat *format,
	VShaderID vs, FShaderID fs, int samples_level);

/* What the game used before, from the IDs and keys of it. The pipelines are then still being made. False without them */
bool vk_cache_load(vk_pipelines_t *p, vk_shaders_t *s, vkr_layout_t *layout, int samples_level, const char *path);
void vk_cache_save(const vk_pipelines_t *p, const vk_shaders_t *s, const char *path);

/* ---- Textures ---- */

enum { VK_SCALER_PASSES = 4 };

/* Scales textures as they are uploaded, in compute shaders. Zeros to begin with. Its pipelines are made when it is chosen. */
typedef struct vk_scaler
{
	VulkanContext *vulkan;          /* NULL without a device */
	char name[256];                 /* of the one in use, "" for none */
	int scale;
	int passes;                     /* 0 for none */
	VkPipeline pipelines[VK_SCALER_PASSES];
	VkDescriptorSetLayout set_layout;
	VkPipelineLayout layout;
	vk_desc_pool_t sets[VULKAN_FRAMES];
	/* What it reads besides the texture, loaded with its first one */
	char constants_path[1024];      /* until then */
	VkBuffer constants;
	vk_heap_alloc_t constants_alloc;
	u32 constants_size;
} vk_scaler_t;

typedef struct vk_scaler_job
{
	VkCommandBuffer cmd;
	vk_push_pool_t *push;
	VkImageView to;                 /* in VK_IMAGE_LAYOUT_GENERAL */
	int to_width;
	int to_height;
	VkBuffer from;
	u32 offset;
	u32 size;
	int width;
	int height;
} vk_scaler_job_t;

void vk_scaler_device_lost(vk_scaler_t *s);
/* Looks at the config. True if it's another one now */
bool vk_scaler_choose(vk_scaler_t *s, VulkanContext *vulkan);
void vk_scaler_begin_frame(vk_scaler_t *s);
/* False if nothing was written */
bool vk_scaler_run(vk_scaler_t *s, const vk_scaler_job_t *job);
/* The program around one that has a single pass. To be freed. NULL if there is no memory */
char *vk_scaler_source(const char *scaler);

typedef struct vk_textures
{
	texture_cache_t base;
	VulkanContext *vulkan;
	struct vk_draw_engine *engine;
	key_map_t samplers;             /* 1 + index in the next one by SamplerCacheKey. */
	VkSampler *sampler_list;        /* of array/rbuf.h */
	VkImageView view;               /* What is bound */
	VkSampler sampler;
	texture_recycler_t recycled;
	vk_scaler_t scaler;
} vk_textures_t;

/* From zeros. It is freed by its ops. */
void vk_textures_init(vk_textures_t *t, DrawContext *draw, draw2d_t *draw2D);

/* ---- Motion vectors: GPU/Common/temporal_upscaler.h ---- */

typedef struct vk_motion vk_motion_t;

/* All of its pipelines are made here. NULL where the device can't draw them: frames are then shown as they are. */
vk_motion_t *vk_motion_create(VulkanContext *vulkan);
void vk_motion_destroy(vk_motion_t *m);
/* When the frame is shown from source: uploads its geometry, and records the pass after what was drawn so far. */
void vk_motion_add(vk_motion_t *m, vk_render_manager_t *render, vkr_framebuffer_t *source, const tu_frame_t *frame,
	vk_push_pool_t *vertices, vk_push_pool_t *indices);

/* ---- Drawing ---- */

/* A block of uniforms as it was last written */
typedef struct vk_block
{
	VkBuffer buffer;
	u32 offset;
} vk_block_t;

/* All draws have the same layout, even if their shaders don't read all of it: texture, framebuffer to blend with, palette,
 * base uniforms (and the fragment state), lights. */
typedef struct vk_draw_engine
{
	draw_engine_t base;
	DrawContext *draw;
	VulkanContext *vulkan;
	vk_render_manager_t *render;
	vk_shaders_t *shaders;
	vk_pipelines_t *pipelines;
	vk_textures_t *textures;
	framebuffer_manager_t *framebuffers;
	vkr_layout_t *layout;
	vk_push_pool_t *push;           /* thin3d's, for uniforms and textures */
	vk_push_pool_t vertices;
	vk_push_pool_t indices;
	vk_motion_t *motion;            /* NULL if the frontend has no upscaler */
	VkSampler nearest;
	VkSampler linear;

	/* What is bound */
	vkr_pipeline_t *pipeline;
	GEPrimitiveType prim;
	VkImageView view;
	VkSampler sampler;
	VkImageView secondary;
	VkImageView palette;
	bool smooth_palette;
	u64 dirty;                      /* uniforms */
	vk_block_t uniforms;
	vk_block_t lights;

	/* The state, as it is in a pipeline and what is set apart */
	vk_raster_key_t key;
	VkViewport viewport;
	int scissor[4];                 /* x, y, width, height */
	u32 blend_color;
	bool use_stencil;
	u8 stencil_ref;
	u8 stencil_write;
	u8 stencil_compare;
	FBOTexState fbo_tex;
} vk_draw_engine_t;

/* From zeros */
void vk_draw_engine_init(vk_draw_engine_t *e, DrawContext *draw);
void vk_draw_engine_free(vk_draw_engine_t *e);
void vk_draw_engine_begin_frame(vk_draw_engine_t *e);
void vk_draw_engine_set_palette(vk_draw_engine_t *e, VkImageView palette, bool smooth);

/* StateMappingVulkan.c: what is dirty of the key and the rest. Then, with the pipeline bound, that which isn't in it */
void vk_convert_state(vk_draw_engine_t *e, int prim);
void vk_bind_blend_texture(vk_draw_engine_t *e);
void vk_apply_state_late(vk_draw_engine_t *e, bool setStencil, u8 stencilValue);

#ifdef __cplusplus
}
#endif
