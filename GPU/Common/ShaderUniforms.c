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

#include <retro_posix_source.h>

#include <retro_miscellaneous.h>

#include "Common/Data/Convert/SmallDataConvert.h"
#include "Common/Math/matrix.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Common/TransformCommon.h"
#include "GPU/Common/temporal_upscaler.h"
#include "GPU/Software/GEMath.h"

void shader_write_base_uniforms(shader_writer_t *p)
{
	shader_write(p, "  mat4 u_proj;\n"
		"  mat3x4 u_view;\n"
		"  mat3x4 u_world;\n"
		"  mat3x4 u_texmtx;\n"
		"  vec4 u_xywh;\n"
		"  vec3 u_vpScale; float u_NaN;\n"
		"  vec4 u_vpOffset;\n"
		"  vec2 u_rasterOffset; vec2 u_minZmaxZ;\n"
		"  vec4 u_uvscaleoffset;\n"
		"  vec4 u_matambientalpha;\n"
		"  uint pad0;\n"
		"  uint u_depal_mask_shift_off_fmt;\n"
		"  uint u_colorWriteMask;\n"
		"  float u_mipBias;\n"
		"  vec2 u_texNoAlphaMul; vec2 u_texclampoff;\n"
		"  vec2 u_fogcoef; float pad1; float pad2;\n"
		"  vec3 u_fogcolor;  uint u_alphacolorref;\n"
		"  vec3 u_texenv;    uint u_alphacolormask;\n");
	shader_write(p, "  vec4 u_texclamp;\n"
		"  vec3 u_blendFixA; float u_stencilReplaceValue;\n"
		"  vec3 u_blendFixB; float u_rotation;\n");
}

void shader_write_light_uniforms(shader_writer_t *p)
{
	shader_write(p, "  vec4 u_ambient;\n"
		"  vec3 u_matdiffuse;\n"
		"  vec4 u_matspecular;\n"
		"  vec3 u_matemissive;\n"
		"  uint u_lightControl;  // light ubershader control bits\n"
		"  vec3 u_lightpos[4];\n"
		"  vec3 u_lightdir[4];\n"
		"  vec3 u_lightatt[4];\n"
		"  vec4 u_lightangle_spotCoef[4];\n"
		"  vec3 u_lightambient[4];\n"
		"  vec3 u_lightdiffuse[4];\n"
		"  vec3 u_lightspecular[4];\n");
}

static INLINE float quiet_nan(void)
{
	const uint32_t bits = 0x7FC00000;
	float f;

	memcpy(&f, &bits, sizeof(f));
	return f;
}

void UpdateUVScaleOff(float *uvScaleOff)
{
	if (gstate_c.textureIsFramebuffer)
	{
		uvScaleOff[0] = (float)gstate_texture_width(0) / (float)gstate_c.curTextureWidth;
		uvScaleOff[1] = (float)gstate_texture_height(0) / (float)gstate_c.curTextureHeight;
	}
	else
	{
		uvScaleOff[0] = 1.0f;
		uvScaleOff[1] = 1.0f;
	}
	uvScaleOff[2] = 0.0f;
	uvScaleOff[3] = 0.0f;
}

void CalcTexClamp(float *texClamp, float *texClampOffset)
{
	const float invW = 1.0f / (float)gstate_c.curTextureWidth;
	const float invH = 1.0f / (float)gstate_c.curTextureHeight;
	int w = gstate_texture_width(0);
	int h = gstate_texture_height(0);

	if (gstate_c.textureIsVideo)
	{
		/* Only the video frame itself, whatever is in memory around it may be garbage. */
		w = MIN(w, 480);
		h = MIN(h, 272);
	}

	/* First wrap xy, then half texel xy (for clamp.) */
	texClamp[0] = (float)w * invW;
	texClamp[1] = (float)h * invH;
	texClamp[2] = invW * 0.5f;
	texClamp[3] = invH * 0.5f;
	texClampOffset[0] = gstate_c.curTextureXOffset * invW;
	texClampOffset[1] = gstate_c.curTextureYOffset * invH;
}

void BaseUpdateUniforms(UB_VS_FS_Base *ub, uint64_t dirtyUniforms, bool pixelMapped)
{
	if (dirtyUniforms & DIRTY_TEXENV)
		Uint8x3ToFloat3(ub->texEnvColor, gstate.texenvcolor);
	if (dirtyUniforms & DIRTY_ALPHACOLORREF)
		ub->alphaColorRef = gstate_color_test_ref() | ((gstate_alpha_test_ref() & gstate_alpha_test_mask()) << 24);
	if (dirtyUniforms & DIRTY_ALPHACOLORMASK)
		ub->colorTestMask = gstate_color_test_mask() | (gstate_alpha_test_mask() << 24);
	if (dirtyUniforms & DIRTY_FOGCOLOR)
		Uint8x3ToFloat3(ub->fogColor, gstate.fogcolor);
	if (dirtyUniforms & DIRTY_SHADERBLEND)
	{
		Uint8x3ToFloat3(ub->blendFixA, gstate_fix_a());
		Uint8x3ToFloat3(ub->blendFixB, gstate_fix_b());
	}
	if (dirtyUniforms & DIRTY_TEXCLAMP)
		CalcTexClamp(ub->texClamp, ub->texClampOffset);

	if (dirtyUniforms & DIRTY_MIPBIAS)
	{
		float mipBias = (float)gstate_tex_level_offset16() * (1.0 / 16.0f);

		ub->mipBias = (mipBias + 0.5f) / (float)(gstate_texture_max_level() + 1);
	}

	if (dirtyUniforms & DIRTY_PROJMATRIX)
	{
		memcpy(ub->proj, gstate.projMatrix, sizeof(ub->proj));
		ub->rotation = 0.0f;
	}

	if (dirtyUniforms & DIRTY_FRAMEBUFFER_DIM)
	{
		/* The temporal upscaler's jitter moves where everything lands by less than a pixel. */
		float jitterX, jitterY;
		tu_jitter(&jitterX, &jitterY);
		ub->xywh[0] = (float)gstate_c.curRTOffsetX + jitterX;
		ub->xywh[1] = (float)gstate_c.curRTOffsetY + jitterY;
		ub->xywh[2] = (float)(2.0 / gstate_c.curRTWidth); /* intentionally do double precision here. */
		ub->xywh[3] = (float)(2.0 / gstate_c.curRTHeight);

		ub->rotation = 0.0f;
	}

	if (dirtyUniforms & DIRTY_RASTER_OFFSET)
	{
		ub->rasterOffset[0] = gstate_offset_x();
		ub->rasterOffset[1] = gstate_offset_y();
		ub->minZmaxZ[0] = (float)gstate_depth_range_min();
		ub->minZmaxZ[1] = (float)gstate_depth_range_max();
		/* test sine wave */
	}

	if (dirtyUniforms & DIRTY_VIEWPORT_UNIFORMS)
	{
		v4f_store(ub->vpScale, v4f_from_f24(&gstate.viewportxscale));
		v4f_store(ub->vpOffset, v4f_from_f24(&gstate.viewportxcenter));
		ub->NaN = quiet_nan(); /* Used in the shader for range culling. */
	}

	/* Transform */
	if (dirtyUniforms & DIRTY_WORLDMATRIX)
	{
		/* TODO: We could change the shader to directly read these "malformed" matrices, but we'd
		 * be doing the matrix multiplication manually. */
		matrix_43_to_34_transposed(ub->world, gstate.worldMatrix);
	}
	if (dirtyUniforms & DIRTY_VIEWMATRIX)
		matrix_43_to_34_transposed(ub->view, gstate.viewMatrix);
	if (dirtyUniforms & DIRTY_TEXMATRIX)
		matrix_43_to_34_transposed(ub->tex, gstate.tgenMatrix);

	if (dirtyUniforms & DIRTY_FOGCOEF)
		read_fog_coef(ub->fogCoef);

	if (dirtyUniforms & DIRTY_TEX_ALPHA_MUL)
	{
		bool doTextureAlpha = gstate_is_texture_alpha_used();

		if (gstate_c.textureSolidAlpha && gstate_texture_function() != GE_TEXFUNC_REPLACE)
			doTextureAlpha = false;
		ub->texNoAlpha = doTextureAlpha ? 0.0f : 1.0f;
		ub->texMul = gstate_is_color_doubling_enabled() ? 2.0f : 1.0f;
	}

	if (dirtyUniforms & DIRTY_STENCILREPLACEVALUE)
		ub->stencilReplaceValue = (float)gstate_stencil_test_ref() * (1.0 / 255.0);

	/* Note - this one is not in lighting but in transformCommon as it has uses beyond lighting */
	if (dirtyUniforms & DIRTY_MATAMBIENTALPHA)
		Uint8x3ToFloat4_AlphaUint8(ub->matAmbient, gstate.materialambient, gstate_material_ambient_a());

	if (dirtyUniforms & DIRTY_COLORWRITEMASK)
		ub->colorWriteMask = ~((gstate.pmska << 24) | (gstate.pmskc & 0xFFFFFF));

	/* Texturing */
	if (dirtyUniforms & DIRTY_UVSCALEOFFSET)
		UpdateUVScaleOff(ub->uvScaleOffset);

	if (dirtyUniforms & DIRTY_DEPAL)
		ub->depal_mask_shift_off_fmt = PackDepalBits(pixelMapped);
}

uint32_t PackDepalBits(bool pixelMapped)
{
	const int indexMask = gstate_clut_index_mask();
	const int indexShift = gstate_clut_index_shift();
	const int indexOffset = gstate_clut_index_start_pos() >> 4;
	const int format = gstate_c.depalTextureFormat;
	uint32_t val = (uint32_t)indexMask | ((uint32_t)indexShift << 8) | ((uint32_t)indexOffset << 16) | ((uint32_t)format << 24);
	/* NOTE: This must follow similar logic to TextureCacheCommon::GetSamplingParams -
	 * maybe we can share it somehow.
	 * TODO: Handle replaced textures. */
	bool bilinear = gstate_is_magnify_filtering_enabled() && !pixelMapped;

	switch (g_Config.iTexFiltering)
	{
	case TEX_FILTER_FORCE_NEAREST:
		bilinear = false;
		break;
	case TEX_FILTER_FORCE_LINEAR:
		if (CanForceBilinear())
			bilinear = true;
		break;
	default:
		break;
	}
	if (bilinear)
	{
		/* Poke in a bilinear filter flag in the top bit. */
		val |= 0x80000000;
	}
	return val;
}

/* For "light ubershader" bits.
 * TODO: We pack these bits even when not using ubershader lighting. Maybe not bother. */
uint32_t PackLightControlBits(void)
{
	/* Bit organization
	 * Bottom 4 bits are enable bits for each light.
	 * Then, for each light, comes 2 bits for "comp" and 2 bits for "type".
	 * At the end, at bit 20, we put the three material update bits. */

	uint32_t lightControl = 0;
	int i;

	for (i = 0; i < 4; i++)
	{
		u32 computation;
		u32 type;

		if (gstate_is_light_chan_enabled(i))
			lightControl |= 1 << i;

		computation = (u32)gstate_light_computation(i); /* 2 bits */
		type = (u32)gstate_light_type(i); /* 2 bits */
		if (type == 3)
		{
			type = 0;
		} /* Don't want to handle this degenerate case in the shader. */
		lightControl |= computation << (4 + i * 4);
		lightControl |= type << (4 + i * 4 + 2);
	}

	/* Material update is 3 bits. */
	lightControl |= gstate_material_update() << 20;
	return lightControl;
}

void LightUpdateUniforms(UB_VS_Lights *ub, uint64_t dirtyUniforms)
{
	int i;
	/* Lighting */
	if (dirtyUniforms & DIRTY_AMBIENT)
		Uint8x3ToFloat4_AlphaUint8(ub->ambientColor, gstate.ambientcolor, gstate_ambient_a());
	if (dirtyUniforms & DIRTY_MATDIFFUSE)
		Uint8x3ToFloat4(ub->materialDiffuse, gstate.materialdiffuse);
	if (dirtyUniforms & DIRTY_MATSPECULAR)
	{
		const float coef = PSPLightExponent(getFloat24(gstate.materialspecularcoef));

		Uint8x3ToFloat3(ub->materialSpecular, gstate.materialspecular);
		ub->materialSpecular[3] = coef > 0.0f ? coef : 0.0f;
	}
	if (dirtyUniforms & DIRTY_MATEMISSIVE)
	{
		/* We're not touching the fourth f32 here, because we store an u32 of control bits in it. */
		Uint8x3ToFloat3(ub->materialEmissive, gstate.materialemissive);
	}
	if (dirtyUniforms & DIRTY_LIGHT_CONTROL)
		ub->lightControl = PackLightControlBits();
	for (i = 0; i < 4; i++)
	{
		if (dirtyUniforms & (DIRTY_LIGHT0 << i))
		{
			if (gstate_is_directional_light(i))
			{
				/* Prenormalize */
				ExpandFloat24x3ToFloat4AndNormalize(ub->lpos[i], &gstate.lpos[i * 3]);
			}
			else
			{
				ExpandFloat24x3ToFloat4(ub->lpos[i], &gstate.lpos[i * 3]);
			}
			/* ldir is only used for spotlights. Prenormalize it. */
			ExpandFloat24x3ToFloat4AndNormalize(ub->ldir[i], &gstate.ldir[i * 3]);
			ExpandFloat24x3ToFloat4(ub->latt[i], &gstate.latt[i * 3]);
			ub->lightAngle_SpotCoef[i][0] = getFloat24(gstate.lcutoff[i]);
			ub->lightAngle_SpotCoef[i][1] = PSPLightExponent(getFloat24(gstate.lconv[i]));
			ub->lightAngle_SpotCoef[i][2] = 0.0f;
			ub->lightAngle_SpotCoef[i][3] = 0.0f;
			Uint8x3ToFloat4(ub->lightAmbient[i], gstate.lcolor[i * 3]);
			Uint8x3ToFloat4(ub->lightDiffuse[i], gstate.lcolor[i * 3 + 1]);
			Uint8x3ToFloat4(ub->lightSpecular[i], gstate.lcolor[i * 3 + 2]);
		}
	}
}
