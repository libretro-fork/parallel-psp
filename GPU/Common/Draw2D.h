/* Copyright (c) 2014- PPSSPP Project.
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

/* Copies, conversions and scaling of framebuffers and textures by drawing them */

#include "Common/GPU/thin3d.h"
#include "GPU/Common/DepalettizeShaderCommon.h"
#include "GPU/Common/Draw2DShaders.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Draw2DVertex {
	float x;
	float y;
	float u;
	float v;
} Draw2DVertex;

typedef enum Draw2DShader {
	DRAW2D_COPY_COLOR,
	DRAW2D_COPY_DEPTH,
	DRAW2D_ENCODE_R16_TO_DEPTH,
	DRAW2D_565_TO_DEPTH,
	DRAW2D_565_TO_DEPTH_DESWIZZLE,
	DRAW2D_COPY_COLOR_RECT2LIN,
	DRAW2D_SHADERS
} Draw2DShader;

typedef struct Draw2DPipeline {
	DrawPipeline *pipeline;
	bool failed;  /* It isn't tried again. */
	Draw2DPipelineInfo info;
} Draw2DPipeline;

/* Writes the shader and tells what it is for. */
typedef void (*draw2d_generate_t)(const void *user, shader_writer_t *writer, Draw2DPipelineInfo *info);

typedef struct draw2d {
	DrawContext *draw;
	DrawSampler *linear;
	DrawSampler *nearest;
	DrawShader *vs;
	Draw2DPipeline pipelines[DRAW2D_SHADERS];
	Draw2DPipeline reinterpret[4][4];  /* from, to */
	Draw2DPipeline palette[DEPAL_SHADERS];
	DepalUniforms paletteUniforms;     /* of the last that was asked for */
} draw2d_t;

/* draw is NULL when the device is lost: everything goes. */
void draw2d_set_device(draw2d_t *d2d, DrawContext *draw);
/* All of them: with the device, not at a frame's first copy */
void draw2d_make_pipelines(draw2d_t *d2d);

/* False, and no pipeline, if that failed */
bool draw2d_create_pipeline(draw2d_t *d2d, Draw2DPipeline *pipeline, draw2d_generate_t generate, const void *user);
/* NULL where the GPU can't: one that writes depth without that being supported */
const Draw2DPipeline *draw2d_pipeline(draw2d_t *d2d, Draw2DShader shader);
/* Reads one format as another. The destination is to be scaled as told. */
const Draw2DPipeline *draw2d_reinterpret_pipeline(draw2d_t *d2d, GEBufferFormat from, GEBufferFormat to, float *scaleFactorX);

/* Looks a format up in a palette, which is to be bound as the second texture. The next draw has to be with it.
 * Never made here: NULL if it couldn't be */
const Draw2DPipeline *draw2d_palette_pipeline(draw2d_t *d2d, const DepalConfig *config);

/* tex is NULL if a source is bound already, which then is texW by texH. */
void draw2d_strip(draw2d_t *d2d, DrawTexture *tex, const Draw2DVertex *vertices, int count, bool linear, const Draw2DPipeline *pipeline, float texW, float texH, int scaleFactor);
void draw2d_blit(draw2d_t *d2d, const Draw2DPipeline *pipeline, float srcX1, float srcY1, float srcX2, float srcY2, float dstX1, float dstY1, float dstX2, float dstY2, float srcWidth, float srcHeight, float dstWidth, float dstHeight, bool linear, int scaleFactor);

/* For a triangle over all of the target: positions of two floats, no blending, and no tests if depthStencil is NULL.
 * The shaders are in the language of the context. */
DrawPipeline *draw_create_fullscreen_pipeline(DrawContext *draw, const char *tag, const char *vs, const char *fs, const UniformBufferDesc *uniforms, const DepthStencilStateDesc *depthStencil, int colorMask);
void draw_fullscreen(DrawContext *draw);

#ifdef __cplusplus
}
#endif
