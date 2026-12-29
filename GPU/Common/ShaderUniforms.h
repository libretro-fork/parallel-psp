/* Copyright (c) 2012- PPSSPP Project. */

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

#include "Common/CommonTypes.h"
#include "Common/GPU/ShaderWriter.h"
#include "GPU/Common/DirtyFlags.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Used by the "modern" backends that use uniform buffers. They can share this without issue. */

#define DIRTY_BASE_UNIFORMS \
	(DIRTY_WORLDMATRIX | DIRTY_FRAMEBUFFER_DIM | DIRTY_VIEWMATRIX | DIRTY_TEXMATRIX | DIRTY_ALPHACOLORREF | \
	DIRTY_PROJMATRIX | DIRTY_FOGCOLOR | DIRTY_FOGCOEF | DIRTY_TEXENV | DIRTY_TEX_ALPHA_MUL | DIRTY_STENCILREPLACEVALUE | \
	DIRTY_ALPHACOLORMASK | DIRTY_SHADERBLEND | DIRTY_COLORWRITEMASK | DIRTY_UVSCALEOFFSET | DIRTY_TEXCLAMP | DIRTY_MATAMBIENTALPHA | \
	DIRTY_DEPAL | DIRTY_VIEWPORT_UNIFORMS | DIRTY_RASTER_OFFSET)
#define DIRTY_LIGHT_UNIFORMS \
	(DIRTY_LIGHT_CONTROL | DIRTY_LIGHT0 | DIRTY_LIGHT1 | DIRTY_LIGHT2 | DIRTY_LIGHT3 | \
	DIRTY_MATDIFFUSE | DIRTY_MATSPECULAR | DIRTY_MATEMISSIVE | DIRTY_AMBIENT)

/* Currently 432 bytes.
 * Every line here is a 4-float. */
typedef struct UB_VS_FS_Base
{
	float proj[16];
	float view[12];
	float world[12];
	float tex[12];
	float xywh[4]; /* later, we could invert w and h here to avoid division. */
	float vpScale[3];
	float NaN;
	float vpOffset[3];
	float padding2;
	float rasterOffset[2];
	float minZmaxZ[2];
	float uvScaleOffset[4];
	float matAmbient[4];
	uint32_t padding3;
	uint32_t depal_mask_shift_off_fmt; /* 4 params packed into one. */
	uint32_t colorWriteMask;
	float mipBias;
	/* Fragment data */
	float texNoAlpha;
	float texMul;
	float texClampOffset[2]; /* this vec4 will hold ubershader stuff. We won't use integer flags in the fragment shader. */
	float fogCoef[2];
	float padding4[2];
	float fogColor[3];
	uint32_t alphaColorRef;
	float texEnvColor[3];
	uint32_t colorTestMask;
	float texClamp[4];
	float blendFixA[3];
	float stencilReplaceValue;
	float blendFixB[3];
	float rotation;
	/* VR stuff is to go here, later. For normal drawing, we can then get away
	 * with just uploading the first X bytes of the struct (up to and including fogCoef). */
} UB_VS_FS_Base;
typedef char UB_VS_FS_Base_size[sizeof(UB_VS_FS_Base) <= 432 ? 1 : -1];

/* 512 bytes. Would like to shrink more. Some colors only have 8-bit precision and we expand
 * them to float unnecessarily, could just as well expand in the shader. */
typedef struct UB_VS_Lights
{
	float ambientColor[4];
	float materialDiffuse[4];
	float materialSpecular[4];
	float materialEmissive[3];
	uint32_t lightControl;
	float lpos[4][4];
	float ldir[4][4];
	float latt[4][4];
	float lightAngle_SpotCoef[4][4]; /* TODO: Merge with lightSpotCoef, use .xy */
	float lightAmbient[4][4];
	float lightDiffuse[4][4];
	float lightSpecular[4][4];
} UB_VS_Lights;
typedef char UB_VS_Lights_size[sizeof(UB_VS_Lights) == 512 ? 1 : -1];

/* The same for the shaders */
void shader_write_base_uniforms(shader_writer_t *p);
void shader_write_light_uniforms(shader_writer_t *p);

void BaseUpdateUniforms(UB_VS_FS_Base *ub, uint64_t dirtyUniforms, bool pixelMapped);
void LightUpdateUniforms(UB_VS_Lights *ub, uint64_t dirtyUniforms);

uint32_t PackLightControlBits(void);
uint32_t PackDepalBits(bool pixelMapped);

/* Computes u_texclamp and u_texclampoff. Only meaningful when gstate_c.needShaderTexClamp is set. */
void CalcTexClamp(float *texClamp, float *texClampOffset);

void UpdateUVScaleOff(float *uvScaleOff);

#ifdef __cplusplus
}
#endif
