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

/* The PSP's GPU on OpenGL and OpenGL ES */

#pragma once

#include "Common/Data/Collections/KeyMap.h"
#include "Common/GPU/OpenGL/GLRenderManager.h"
#include "Common/GPU/thin3d.h"
#include "Common/LogC.h"
#include "GPU/Common/DrawEngineCommon.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/ShaderBindings.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/TextureCacheCommon.h"
#include "GPU/Common/TextureRecycler.h"
#include "GPU/GPUCommonHW.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Shaders ---- */

typedef struct gl_stage
{
	u64 id;
	glr_shader_t *shader;
	u64 uniforms;                   /* DIRTY_x that it reads */
	bool hardware;                  /* A vertex shader that transforms */
} gl_stage_t;

struct gl_linked;

/* What there is of a program is looked through at every change of shaders, so it is all in one array. */
typedef struct gl_link
{
	const gl_stage_t *vs;
	const gl_stage_t *fs;
	glr_program_t *program;
	struct gl_linked *linked;       /* goes with the program */
	u64 dirty;                      /* uniforms that it doesn't have yet */
} gl_link_t;

typedef struct gl_shaders
{
	DrawContext *draw;
	gl_render_manager_t *render;
	/* gl_stage_t by ID; NULL if there was an error */
	key_map_t vertex;
	key_map_t fragment;
	gl_link_t *links;               /* of array/rbuf.h */
	char *code;
	int last;                       /* of links, or -1 */
	bool sameVertex;
	VShaderID lastVSID;
	FShaderID lastFSID;
	u64 switchDirty;
} gl_shaders_t;

/* From zeros. False if there is no memory */
bool gl_shaders_init(gl_shaders_t *s, DrawContext *draw);
void gl_shaders_free(gl_shaders_t *s);
void gl_shaders_clear(gl_shaders_t *s);
void gl_shaders_device_lost(gl_shaders_t *s);
void gl_shaders_device_restore(gl_shaders_t *s, DrawContext *draw);
/* The second is to follow the first. NULL and false if there is no drawing with them */
const gl_stage_t *gl_shaders_apply_vertex(gl_shaders_t *s, bool useHWTransform, u32 vertexType, ClipInfoFlags clipInfoFlags);
bool gl_shaders_apply_fragment(gl_shaders_t *s, const gl_stage_t *vs, const ComputedPipelineState *pipelineState, ClipInfoFlags clipInfoFlags, bool pixelMapped);
/* Makes all that the game used before, from their IDs: false without them. */
bool gl_shaders_load(gl_shaders_t *s, const char *path);
void gl_shaders_save(const gl_shaders_t *s, const char *path);

/* ---- Textures ---- */

typedef struct gl_textures
{
	texture_cache_t base;
	gl_render_manager_t *render;
	glr_texture_t *lastBound;
	/* Single-level textures that were dropped, to upload into again */
	texture_recycler_t recycled;
} gl_textures_t;

/* From zeros. It is freed by its ops. */
void gl_textures_init(gl_textures_t *t, DrawContext *draw, draw2d_t *draw2D);

/* ---- Alpha and color tests by texture, for shaders without bitwise operations ---- */

typedef struct gl_test
{
	u32 alpha;
	u32 colorRefFunc;
	u32 colorMask;
	int lastFrame;
	glr_texture_t *texture;
} gl_test_t;

typedef struct gl_tests
{
	gl_render_manager_t *render;
	gl_test_t *tests;               /* of array/rbuf.h */
	const glr_texture_t *last;      /* that is bound */
	int decimation;
} gl_tests_t;

void gl_tests_init(gl_tests_t *t, DrawContext *draw);
void gl_tests_free(gl_tests_t *t);
void gl_tests_clear(gl_tests_t *t);
void gl_tests_begin_frame(gl_tests_t *t);
/* The one for the state, if that needs one */
void gl_tests_bind(gl_tests_t *t, int slot);

/* ---- Drawing ---- */

typedef struct gl_draw_engine
{
	draw_engine_t base;
	DrawContext *draw;
	gl_render_manager_t *render;
	gl_shaders_t *shaders;
	gl_textures_t *textures;
	gl_tests_t *tests;
	framebuffer_manager_t *framebuffers;
	glr_push_buffer_t *vertices[GLR_FRAMES];
	glr_push_buffer_t *indices[GLR_FRAMES];
	key_map_t layouts;              /* glr_input_layout_t by decoded vertex format */
	glr_input_layout_t *transformed;
	/* Needed again when clearing */
	ViewportAndScissor viewport;
	GenericStencilFuncState stencil;
} gl_draw_engine_t;

/* From zeros */
void gl_draw_engine_init(gl_draw_engine_t *e, DrawContext *draw);
void gl_draw_engine_free(gl_draw_engine_t *e);
void gl_draw_engine_begin_frame(gl_draw_engine_t *e);

/* StateMappingGLES.c: The first can start a render pass, so it comes before all else that is bound. */
void gl_apply_state(gl_draw_engine_t *e, int prim);
void gl_apply_state_late(gl_draw_engine_t *e, bool setStencil, u8 stencilValue);

#ifdef __cplusplus
}
#endif
