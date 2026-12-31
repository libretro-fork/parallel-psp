/* Copyright (c) 2014- PPSSPP Project. */

/* This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions. */

/* This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details. */

/* A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/ */

/* Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#pragma once

/* The shaders of copies, conversions and readbacks of framebuffers */

#include "Common/GPU/ShaderWriter.h"
#include "GPU/GPU.h"
#include "GPU/ge_constants.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Draw2DPipelineInfo {
	const char *tag;
	RasterChannel readChannel;
	RasterChannel writeChannel;
	const SamplerDef *samplers;
	int numSamplers;
} Draw2DPipelineInfo;

/* Enough for GenerateDraw2DVS, and the readback and stencil shaders below, in any language */
#define READBACK_SHADER_SIZE 4096

/* texSize, scaleFactor */
/* The last two are for palettes only (DepalettizeShaderCommon.h). */
#define DRAW2D_UNIFORMS 4
extern const UniformDef g_draw2Duniforms[DRAW2D_UNIFORMS];

void GenerateDraw2DVS(shader_writer_t *writer);
void GenerateDraw2DCopyColorFs(shader_writer_t *writer, Draw2DPipelineInfo *info);
void GenerateDraw2DCopyColorRect2LinFs(shader_writer_t *writer, Draw2DPipelineInfo *info);
void GenerateDraw2DCopyDepthFs(shader_writer_t *writer, Draw2DPipelineInfo *info);
void GenerateDraw2DEncodeDepthFs(shader_writer_t *writer, Draw2DPipelineInfo *info);
void GenerateDraw2D565ToDepthFs(shader_writer_t *writer, Draw2DPipelineInfo *info);
void GenerateDraw2D565ToDepthDeswizzleFs(shader_writer_t *writer, Draw2DPipelineInfo *info);
void GenerateReinterpretFragmentShader(shader_writer_t *writer, GEBufferFormat from, GEBufferFormat to, Draw2DPipelineInfo *info);

void GenerateDepthDownloadVs(shader_writer_t *writer);
void GenerateDepthDownloadFs(shader_writer_t *writer);

/* bugs is of GPU_BUG_x. useExport: the shader writes the stencil itself, instead of a draw for each bit. */
void GenerateStencilVs(char *buffer, const ShaderLanguageDesc *lang);
void GenerateStencilFs(char *buffer, const ShaderLanguageDesc *lang, uint32_t bugs, bool useExport);

#ifdef __cplusplus
}
#endif
