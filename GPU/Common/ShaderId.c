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

#include <stdio.h>
#include <string.h>
#include <compat/strl.h>

#include "Common/GPU/GPUBugs.h"
#include "GPU/ge_constants.h"
#include "GPU/GPU.h"
#include "GPU/GPUState.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/ShaderId.h"

static void describe_id(uint64_t id, char *buffer, size_t size)
{
	snprintf(buffer, size, "%08x:%08x ", (uint32_t)(id >> 32), (uint32_t)id);
}

static void add_format(char *buffer, size_t size, const char *format, int a, int b)
{
	size_t len = strlen(buffer);

	snprintf(buffer + len, size - len, format, a, b);
}

void DescribeVertexShaderID(VShaderID id, char *buffer, size_t size)
{
	static const char * const uvgModes[4] = { "UV ", "UVMtx ", "UVEnv ", "UVUnk " };
	int uvgMode;
	int ls0;
	int ls1;
	int i;

	describe_id(id, buffer, size);
	if (shader_id_bit(id, VS_BIT_IS_THROUGH))
		strlcat(buffer, "THR ", size);
	if (shader_id_bit(id, VS_BIT_USE_HW_TRANSFORM))
		strlcat(buffer, "HWX ", size);
	else
		strlcat(buffer, "SWX ", size);
	if (shader_id_bit(id, VS_BIT_HAS_NORMAL))
		strlcat(buffer, "N ", size);
	if (shader_id_bit(id, VS_BIT_HAS_TEXCOORD))
		strlcat(buffer, "T ", size);
	if (shader_id_bit(id, VS_BIT_HAS_COLOR))
		strlcat(buffer, "C ", size);
	if (shader_id_bit(id, VS_BIT_LMODE))
		strlcat(buffer, "LM ", size);
	if (shader_id_bit(id, VS_BIT_NORM_REVERSE))
		strlcat(buffer, "RevN ", size);
	if (shader_id_bit(id, VS_BIT_FLATSHADE))
		strlcat(buffer, "Flat ", size);
	if (shader_id_bits(id, VS_BIT_MATERIAL_UPDATE, 3))
	{
		strlcat(buffer, "MatUp:", size);
		add_format(buffer, size, "%d", shader_id_bits(id, VS_BIT_MATERIAL_UPDATE, 3), 0);
		strlcat(buffer, " ", size);
	}

	uvgMode = shader_id_bits(id, VS_BIT_UVGEN_MODE, 2);
	if (uvgMode)
		strlcat(buffer, uvgModes[uvgMode], size);
	if (uvgMode == GE_TEXMAP_TEXTURE_MATRIX)
	{
		int uvprojMode = shader_id_bits(id, VS_BIT_UVPROJ_MODE, 2);
		static const char * const uvprojModes[4] = { "TexProjPos ", "TexProjUV ", "TexProjNNrm ", "TexProjNrm " };

		strlcat(buffer, uvprojModes[uvprojMode], size);
	}

	ls0 = shader_id_bits(id, VS_BIT_LS0, 2);
	ls1 = shader_id_bits(id, VS_BIT_LS1, 2);

	if (shader_id_bit(id, VS_BIT_FS_MINMAX_DISCARD))
		strlcat(buffer, "FSMinMax ", size);
	if (shader_id_bit(id, VS_BIT_FS_DEPTH_CLAMP))
		strlcat(buffer, "FSDepthClamp ", size);

	/* Lights */
	if (shader_id_bit(id, VS_BIT_LIGHTING_ENABLE))
		strlcat(buffer, "Light: ", size);
	if (shader_id_bit(id, VS_BIT_LIGHT_UBERSHADER))
		strlcat(buffer, "LightUberShader ", size);
	for (i = 0; i < 4; i++)
	{
		bool enabled = shader_id_bit(id, VS_BIT_LIGHT0_ENABLE + i) && shader_id_bit(id, VS_BIT_LIGHTING_ENABLE);

		if (enabled || (uvgMode == GE_TEXMAP_ENVIRONMENT_MAP && (ls0 == i || ls1 == i)))
		{
			add_format(buffer, size, "%d: ", i, 0);
			add_format(buffer, size, "c:%d t:%d ", shader_id_bits(id, VS_BIT_LIGHT0_COMP + 4 * i, 2), shader_id_bits(id, VS_BIT_LIGHT0_TYPE + 4 * i, 2));
		}
	}

	if (shader_id_bit(id, VS_BIT_SIMPLE_STEREO))
		strlcat(buffer, "SimpleStereo ", size);
	if (shader_id_bit(id, VS_BIT_VERTEX_RANGE_CULLING))
		strlcat(buffer, "RangeCull ", size);
}

VShaderID ComputeVertexShaderID(u32 vertType, bool useHWTransform, ClipInfoFlags clipInfoFlags)
{
	const bool isModeThrough = (vertType & GE_VTYPE_THROUGH) != 0;
	bool doTexture = gstate_is_texture_map_enabled() && !gstate_is_mode_clear();
	bool doShadeMapping = doTexture && (gstate_uv_gen_mode() == GE_TEXMAP_ENVIRONMENT_MAP);
	bool doFlatShading = gstate_shade_mode() == GE_SHADE_FLAT && !gstate_is_mode_clear();

	bool vtypeHasColor = (vertType & GE_VTYPE_COL_MASK) != 0;
	bool vtypeHasNormal = (vertType & GE_VTYPE_NRM_MASK) != 0;
	bool vtypeHasTexcoord = (vertType & GE_VTYPE_TC_MASK) != 0;

	bool lmode = gstate_is_using_secondary_color() && gstate_is_lighting_enabled() && !isModeThrough && !gstate_is_mode_clear();
	VShaderID id;

	bool vertexRangeCulling = gstate_c_use(GPU_USE_VS_RANGE_CULLING) &&
		!isModeThrough && gstate_c.submitType == SUBMIT_DRAW; /* neither hw nor sw spline/bezier. See #11692 */

	id = 0;
	shader_id_set_bit(&id, VS_BIT_LMODE, lmode);
	shader_id_set_bit(&id, VS_BIT_IS_THROUGH, isModeThrough);
	shader_id_set_bit(&id, VS_BIT_VERTEX_RANGE_CULLING, vertexRangeCulling);

	if (!isModeThrough && gstate_c_use(GPU_USE_SINGLE_PASS_STEREO))
		shader_id_set_bit(&id, VS_BIT_SIMPLE_STEREO, true);

	if (doTexture)
	{
		/* UV generation mode. doShadeMapping is implicitly stored here. */
		shader_id_set_bits(&id, VS_BIT_UVGEN_MODE, 2, gstate_uv_gen_mode());
	}

	if (useHWTransform)
	{

		shader_id_set_bit(&id, VS_BIT_USE_HW_TRANSFORM, true);

		shader_id_set_bit(&id, VS_BIT_HAS_NORMAL, vtypeHasNormal);
		shader_id_set_bit(&id, VS_BIT_HAS_COLOR, vtypeHasColor);
		shader_id_set_bit(&id, VS_BIT_HAS_TEXCOORD, vtypeHasTexcoord);

		/* The next bits are used differently depending on UVgen mode */
		if (gstate_uv_gen_mode() == GE_TEXMAP_TEXTURE_MATRIX)
		{
			shader_id_set_bits(&id, VS_BIT_UVPROJ_MODE, 2, gstate_uv_proj_mode());
		}
		else if (doShadeMapping)
		{
			shader_id_set_bits(&id, VS_BIT_LS0, 2, gstate_uvls0());
			shader_id_set_bits(&id, VS_BIT_LS1, 2, gstate_uvls1());
		}

		if (doShadeMapping)
		{
			/* Shade mapping depends on the type of its lights and whether they do specular, even when
			 * they're off. The ubershader reads that from u_lightControl instead. */
			if (gstate_c_use(GPU_USE_LIGHT_UBERSHADER))
			{
				shader_id_set_bit(&id, VS_BIT_LIGHT_UBERSHADER, true);
			}
			else
			{
				int shadeLights[2];
				int i;

				shadeLights[0] = gstate_uvls0();
				shadeLights[1] = gstate_uvls1();
				for (i = 0; i < 2; i++)
				{
					const int l = shadeLights[i];

					shader_id_set_bits(&id, VS_BIT_LIGHT0_COMP + 4 * l, 2, gstate_light_computation(l));
					shader_id_set_bits(&id, VS_BIT_LIGHT0_TYPE + 4 * l, 2, gstate_light_type(l));
				}
			}
		}

		if (gstate_is_lighting_enabled())
		{
			/* doShadeMapping is stored as UVGenMode. */
			shader_id_set_bit(&id, VS_BIT_LIGHTING_ENABLE, true);
			if (gstate_c_use(GPU_USE_LIGHT_UBERSHADER))
			{
				shader_id_set_bit(&id, VS_BIT_LIGHT_UBERSHADER, true);
			}
			else
			{
				int i;

				shader_id_set_bits(&id, VS_BIT_MATERIAL_UPDATE, 3, gstate_material_update());
				/* Light bits */
				for (i = 0; i < 4; i++)
				{
					bool chanEnabled = gstate_is_light_chan_enabled(i) != 0;

					shader_id_set_bit(&id, VS_BIT_LIGHT0_ENABLE + i, chanEnabled);
					if (chanEnabled)
					{
						shader_id_set_bits(&id, VS_BIT_LIGHT0_COMP + 4 * i, 2, gstate_light_computation(i));
						shader_id_set_bits(&id, VS_BIT_LIGHT0_TYPE + 4 * i, 2, gstate_light_type(i));
					}
				}
			}
		}

		shader_id_set_bit(&id, VS_BIT_NORM_REVERSE, gstate_are_normals_reversed());
	}

	if (gstate_c_use(GPU_USE_FULL_PRECISION_IN_FRAGMENT))
	{
		if (clipInfoFlags & CLIP_INFO_DEPTH_CLAMP_FRAGMENT)
			shader_id_set_bit(&id, VS_BIT_FS_DEPTH_CLAMP, true);
		if (clipInfoFlags & CLIP_INFO_MIN_MAX_Z_DISCARD)
			shader_id_set_bit(&id, VS_BIT_FS_MINMAX_DISCARD, true);
	}

	shader_id_set_bit(&id, VS_BIT_FLATSHADE, doFlatShading);

	return id;
}

static const char * const alphaTestFuncs[] = { "NEVER", "ALWAYS", "==", "!=", "<", "<=", ">", ">=" };
static const char * const logicFuncs[] = {
	"CLEAR",
	"AND",
	"AND_REV",
	"COPY",
	"AND_INV",
	"NOOP",
	"XOR",
	"OR",
	"NOR",
	"EQUIV",
	"INVERTED",
	"OR_REV",
	"COPY_INV",
	"OR_INV",
	"NAND",
	"SET",
};

static bool MatrixNeedsProjection(const float m[12], GETexProjMapMode mode)
{
	/* For GE_PROJMAP_UV, we can ignore m[8] since it multiplies to zero. */
	return m[2] != 0.0f || m[5] != 0.0f || (m[8] != 0.0f && mode != GE_PROJMAP_UV) || m[11] != 1.0f;
}

void DescribeFragmentShaderID(FShaderID id, char *buffer, size_t size)
{
	int blendBits;
	int logicMode;
	ShaderDepalMode depalMode;

	describe_id(id, buffer, size);

	if (shader_id_bit(id, FS_BIT_CLEARMODE))
		strlcat(buffer, "Clear ", size);
	if (shader_id_bit(id, FS_BIT_DO_TEXTURE))
	{
		strlcat(buffer, shader_id_bit(id, FS_BIT_3D_TEXTURE) ? "Tex3D" : "Tex", size);
		switch (shader_id_bits(id, FS_BIT_TEXFUNC, 3))
		{
		case GE_TEXFUNC_ADD:
			strlcat(buffer, "(TFuncAdd) ", size);
			break;
		case GE_TEXFUNC_BLEND:
			strlcat(buffer, "(TFuncBlend) ", size);
			break;
		case GE_TEXFUNC_DECAL:
			strlcat(buffer, "(TFuncDecal) ", size);
			break;
		case GE_TEXFUNC_MODULATE:
			strlcat(buffer, "(TFuncMod) ", size);
			break;
		case GE_TEXFUNC_REPLACE:
			strlcat(buffer, "(TFuncRepl) ", size);
			break;
		default:
			strlcat(buffer, "(TFuncUnk) ", size);
			break;
		}
	}
	if (shader_id_bit(id, FS_BIT_LMODE))
		strlcat(buffer, "LM ", size);
	if (shader_id_bit(id, FS_BIT_ENABLE_FOG))
		strlcat(buffer, "Fog ", size);
	if (shader_id_bit(id, FS_BIT_FLATSHADE))
		strlcat(buffer, "Flat ", size);
	if (shader_id_bit(id, FS_BIT_DEPTH_TEST_NEVER))
		strlcat(buffer, "DepthNever ", size);
	if (shader_id_bit(id, FS_BIT_COLOR_WRITEMASK))
		strlcat(buffer, "WriteMask ", size);
	if (shader_id_bit(id, FS_BIT_SHADER_TEX_CLAMP))
	{
		strlcat(buffer, "TClamp", size);
		if (shader_id_bit(id, FS_BIT_CLAMP_S))
			strlcat(buffer, "S", size);
		if (shader_id_bit(id, FS_BIT_CLAMP_T))
			strlcat(buffer, "T", size);
		strlcat(buffer, " ", size);
	}
	blendBits = shader_id_bits(id, FS_BIT_REPLACE_BLEND, 3);
	if (blendBits)
	{
		switch (blendBits)
		{
		case REPLACE_BLEND_BLUE_TO_ALPHA:
		{
			strlcat(buffer, "BlueToAlpha_"
							"A:",
				size);
			add_format(buffer, size, "%d ", shader_id_bits(id, FS_BIT_BLENDFUNC_A, 4), 0);
		}
		break;
		default:
		{
			strlcat(buffer, "ReplaceBlend_", size);
			add_format(buffer, size, "%d ", shader_id_bits(id, FS_BIT_REPLACE_BLEND, 3), 0);
			strlcat(buffer, "A:", size);
			add_format(buffer, size, "%d ", shader_id_bits(id, FS_BIT_BLENDFUNC_A, 4), 0);
			strlcat(buffer, "_B:", size);
			add_format(buffer, size, "%d ", shader_id_bits(id, FS_BIT_BLENDFUNC_B, 4), 0);
			strlcat(buffer, "_Eq:", size);
			add_format(buffer, size, "%d ", shader_id_bits(id, FS_BIT_BLENDEQ, 3), 0);
		}
		break;
		}
	}

	switch (shader_id_bits(id, FS_BIT_STENCIL_TO_ALPHA, 2))
	{
	case REPLACE_ALPHA_NO:
		break;
	case REPLACE_ALPHA_YES:
		strlcat(buffer, "StenToAlpha ", size);
		break;
	case REPLACE_ALPHA_DUALSOURCE:
		strlcat(buffer, "StenToAlphaDual ", size);
		break;
	default:
		strlcat(buffer, "StenToAlphaUnknown ", size);
		break; /* bad */
	}

	if (shader_id_bits(id, FS_BIT_STENCIL_TO_ALPHA, 2) != REPLACE_ALPHA_NO)
	{
		switch (shader_id_bits(id, FS_BIT_REPLACE_ALPHA_WITH_STENCIL_TYPE, 4))
		{
		case STENCIL_VALUE_UNIFORM:
			strlcat(buffer, "StenUniform ", size);
			break;
		case STENCIL_VALUE_ZERO:
			strlcat(buffer, "Sten0 ", size);
			break;
		case STENCIL_VALUE_ONE:
			strlcat(buffer, "Sten1 ", size);
			break;
		case STENCIL_VALUE_KEEP:
			strlcat(buffer, "StenKeep ", size);
			break;
		case STENCIL_VALUE_INVERT:
			strlcat(buffer, "StenInv ", size);
			break;
		case STENCIL_VALUE_INCR_4BIT:
			strlcat(buffer, "StenIncr4 ", size);
			break;
		case STENCIL_VALUE_INCR_8BIT:
			strlcat(buffer, "StenIncr8 ", size);
			break;
		case STENCIL_VALUE_DECR_4BIT:
			strlcat(buffer, "StenDecr4 ", size);
			break;
		case STENCIL_VALUE_DECR_8BIT:
			strlcat(buffer, "StenDecr8 ", size);
			break;
		default:
			strlcat(buffer, "StenUnknown ", size);
			break;
		}
	}
	else if (shader_id_bit(id, FS_BIT_REPLACE_ALPHA_WITH_STENCIL_TYPE))
	{
		strlcat(buffer, "StenOff ", size);
	}

	if (shader_id_bit(id, FS_BIT_ALPHA_AGAINST_ZERO))
	{
		strlcat(buffer, "AlphaTest0 ", size);
		strlcat(buffer, alphaTestFuncs[shader_id_bits(id, FS_BIT_ALPHA_TEST_FUNC, 3)], size);
		strlcat(buffer, " ", size);
	}
	else if (shader_id_bit(id, FS_BIT_ALPHA_TEST))
	{
		strlcat(buffer, "AlphaTest ", size);
		strlcat(buffer, alphaTestFuncs[shader_id_bits(id, FS_BIT_ALPHA_TEST_FUNC, 3)], size);
		strlcat(buffer, " ", size);
	}
	if (shader_id_bit(id, FS_BIT_COLOR_AGAINST_ZERO))
	{
		strlcat(buffer, "ColorTest0 ", size);
		strlcat(buffer, alphaTestFuncs[shader_id_bits(id, FS_BIT_COLOR_TEST_FUNC, 2)], size);
		strlcat(buffer, " ", size);
	} /* first 4 match; */
	else if (shader_id_bit(id, FS_BIT_COLOR_TEST))
	{
		strlcat(buffer, "ColorTest ", size);
		strlcat(buffer, alphaTestFuncs[shader_id_bits(id, FS_BIT_COLOR_TEST_FUNC, 2)], size);
		strlcat(buffer, " ", size);
	} /* first 4 match */
	if (shader_id_bit(id, FS_BIT_TEST_DISCARD_TO_ZERO))
		strlcat(buffer, "TestDiscardToZero ", size);
	if (shader_id_bit(id, FS_BIT_NO_DEPTH_CANNOT_DISCARD_STENCIL))
		strlcat(buffer, "StencilDiscardWorkaround ", size);
	logicMode = shader_id_bits(id, FS_BIT_REPLACE_LOGIC_OP, 4);
	if ((logicMode != GE_LOGIC_COPY) && !shader_id_bit(id, FS_BIT_CLEARMODE))
	{
		strlcat(buffer, "RLogic(", size);
		strlcat(buffer, logicFuncs[logicMode], size);
		strlcat(buffer, ")", size);
	}
	if (shader_id_bit(id, FS_BIT_SAMPLE_ARRAY_TEXTURE))
		strlcat(buffer, "TexArray ", size);
	if (shader_id_bit(id, FS_BIT_STEREO))
		strlcat(buffer, "Stereo ", size);
	if (shader_id_bit(id, FS_BIT_USE_FRAMEBUFFER_FETCH))
		strlcat(buffer, "(fetch)", size);
	if (shader_id_bit(id, FS_BIT_MINMAX_DISCARD))
		strlcat(buffer, "FragMinMaxDiscard ", size);
	if (shader_id_bit(id, FS_BIT_DEPTH_CLAMP))
		strlcat(buffer, "FragDepthClamp ", size);

	depalMode = (ShaderDepalMode)shader_id_bits(id, FS_BIT_SHADER_DEPAL_MODE, 2);
	switch (depalMode)
	{
	case SHADER_DEPAL_OFF:
		break;
	case SHADER_DEPAL_NORMAL:
		strlcat(buffer, "Depal(", size);
		{
			const GEBufferFormat shaderDepalFormat = (GEBufferFormat)shader_id_bits(id, FS_BIT_SHADER_DEPAL_FORMAT, 3);

			{
				strlcat(buffer, GeBufferFormatToString(shaderDepalFormat), size);
				strlcat(buffer, ") ", size);
			}
			break;
		}
	case SHADER_DEPAL_SMOOTHED:
		strlcat(buffer, "SmoothDepal ", size);
		break;
	case SHADER_DEPAL_CLUT8_8888:
		strlcat(buffer, "CLUT8From8888Depal", size);
		break;
	}
}

bool FragmentIdNeedsFramebufferRead(FShaderID id)
{
	return shader_id_bit(id, FS_BIT_COLOR_WRITEMASK) ||
		shader_id_bits(id, FS_BIT_REPLACE_LOGIC_OP, 4) != GE_LOGIC_COPY ||
		(ReplaceBlendType)shader_id_bits(id, FS_BIT_REPLACE_BLEND, 3) == REPLACE_BLEND_READ_FRAMEBUFFER;
}

static INLINE u32 SanitizeBlendMode(GEBlendMode mode)
{
	if (mode > GE_BLENDMODE_ABSDIFF)
		return GE_BLENDMODE_MUL_AND_ADD; /* Not sure what the undefined modes are. */
	else
		return mode;
}

/* Here we must take all the bits of the gstate that determine what the fragment shader will
 * look like, and concatenate them together into an ID. */
FShaderID ComputeFragmentShaderID(const ComputedPipelineState *pipelineState, uint32_t bugs, ClipInfoFlags clipInfoFlags)
{
	FShaderID id = 0;
	bool isModeThrough = gstate_is_mode_through();

	/* NOTE: This check MUST be identical to the one in ComputeVertexShaderID, otherwise we might get mismatches between VS and FS and end up with no shader at all. */
	if (!isModeThrough)
	{
		if (gstate_c_use(GPU_USE_FULL_PRECISION_IN_FRAGMENT))
		{
			if (clipInfoFlags & CLIP_INFO_DEPTH_CLAMP_FRAGMENT)
				shader_id_set_bit(&id, FS_BIT_DEPTH_CLAMP, true);
			if (clipInfoFlags & CLIP_INFO_MIN_MAX_Z_DISCARD)
				shader_id_set_bit(&id, FS_BIT_MINMAX_DISCARD, true);
		}
	}

	if (gstate_is_mode_clear())
	{
		/* We only need one clear shader, so let's ignore the rest of the bits. */
		shader_id_set_bit(&id, FS_BIT_CLEARMODE, true);
	}
	else
	{
		bool lmode = gstate_is_using_secondary_color() && gstate_is_lighting_enabled() && !isModeThrough;
		bool enableFog = gstate_is_fog_enabled() && !isModeThrough;
		bool enableAlphaTest = gstate_is_alpha_test_enabled() && !IsAlphaTestTriviallyTrue();
		bool enableColorTest = gstate_is_color_test_enabled() && !IsColorTestTriviallyTrue();
		bool doTextureProjection = (gstate_uv_gen_mode() == GE_TEXMAP_TEXTURE_MATRIX && MatrixNeedsProjection(gstate.tgenMatrix, gstate_uv_proj_mode()));
		bool doFlatShading = gstate_shade_mode() == GE_SHADE_FLAT;

		ShaderDepalMode shaderDepalMode = gstate_c.shaderDepalMode;
		GEBufferFormat shaderDepalFormat = GE_FORMAT_565;
		bool colorWriteMask;
		ReplaceBlendType replaceBlend;
		GELogicOp replaceLogicOpType;
		SimulateLogicOpType simulateLogicOpType;
		ReplaceAlphaType stencilToAlpha;

		if (shaderDepalMode == SHADER_DEPAL_NORMAL)
			shaderDepalFormat = gstate_c.depalTextureFormat;

		colorWriteMask = pipelineState->maskState.applyFramebufferRead;
		replaceBlend = pipelineState->blendState.replaceBlend;
		replaceLogicOpType = pipelineState->logicState.applyFramebufferRead ? pipelineState->logicState.logicOp : GE_LOGIC_COPY;

		simulateLogicOpType = pipelineState->blendState.simulateLogicOpType;
		stencilToAlpha = pipelineState->blendState.replaceAlphaWithStencil;

		if (gstate_is_texture_map_enabled())
		{
			shader_id_set_bit(&id, FS_BIT_DO_TEXTURE, true);
			shader_id_set_bits(&id, FS_BIT_TEXFUNC, 3, gstate_texture_function());
			if (gstate_c.needShaderTexClamp)
			{
				/* 4 bits total. */
				shader_id_set_bit(&id, FS_BIT_SHADER_TEX_CLAMP, true);
				/* Video is always clamped, so it can't wrap around into the garbage outside the frame. */
				shader_id_set_bit(&id, FS_BIT_CLAMP_S, gstate_is_tex_coord_clamped_s() || gstate_c.textureIsVideo);
				shader_id_set_bit(&id, FS_BIT_CLAMP_T, gstate_is_tex_coord_clamped_t() || gstate_c.textureIsVideo);
			}
			shader_id_set_bits(&id, FS_BIT_SHADER_DEPAL_MODE, 2, (int)shaderDepalMode);
			shader_id_set_bits(&id, FS_BIT_SHADER_DEPAL_FORMAT, 3, (int)shaderDepalFormat);
			shader_id_set_bit(&id, FS_BIT_3D_TEXTURE, gstate_c.curTextureIs3D);
			/* All framebuffers are array textures in Vulkan now. */
			if (gstate_c.textureIsArray && gstate_c_use(GPU_USE_FRAMEBUFFER_ARRAYS))
				shader_id_set_bit(&id, FS_BIT_SAMPLE_ARRAY_TEXTURE, true);
			shader_id_set_bit(&id, FS_BIT_DO_TEXTURE_PROJ, doTextureProjection);
		}

		shader_id_set_bit(&id, FS_BIT_LMODE, lmode);

		if (enableAlphaTest)
		{
			/* 5 bits total. */
			shader_id_set_bit(&id, FS_BIT_ALPHA_TEST, true);
			shader_id_set_bits(&id, FS_BIT_ALPHA_TEST_FUNC, 3, gstate_alpha_test_function());
			shader_id_set_bit(&id, FS_BIT_ALPHA_AGAINST_ZERO, IsAlphaTestAgainstZero());
			shader_id_set_bit(&id, FS_BIT_TEST_DISCARD_TO_ZERO, !NeedsTestDiscard());
		}
		if (enableColorTest)
		{
			/* 4 bits total. */
			shader_id_set_bit(&id, FS_BIT_COLOR_TEST, true);
			shader_id_set_bits(&id, FS_BIT_COLOR_TEST_FUNC, 2, gstate_color_test_function());
			shader_id_set_bit(&id, FS_BIT_COLOR_AGAINST_ZERO, IsColorTestAgainstZero());
			/* This is also set in enableAlphaTest - color test is uncommon, but we can skip discard the same way. */
			shader_id_set_bit(&id, FS_BIT_TEST_DISCARD_TO_ZERO, !NeedsTestDiscard());
		}

		shader_id_set_bit(&id, FS_BIT_ENABLE_FOG, enableFog); /* TODO: Will be moved back to the ubershader. */

		/* 2 bits */
		shader_id_set_bits(&id, FS_BIT_STENCIL_TO_ALPHA, 2, stencilToAlpha);

		if (stencilToAlpha != REPLACE_ALPHA_NO)
		{
			/* 4 bits */
			shader_id_set_bits(&id, FS_BIT_REPLACE_ALPHA_WITH_STENCIL_TYPE, 4, ReplaceAlphaWithStencilType());
		}

		/* 2 bits. */
		shader_id_set_bits(&id, FS_BIT_SIMULATE_LOGIC_OP_TYPE, 2, simulateLogicOpType);

		/* 4 bits. Set to GE_LOGIC_COPY if not used, which does nothing in the shader generator. */
		shader_id_set_bits(&id, FS_BIT_REPLACE_LOGIC_OP, 4, (int)replaceLogicOpType);

		/* If replaceBlend == REPLACE_BLEND_STANDARD (or REPLACE_BLEND_NO) nothing is done, so we kill these bits. */
		if (replaceBlend == REPLACE_BLEND_BLUE_TO_ALPHA)
		{
			shader_id_set_bits(&id, FS_BIT_REPLACE_BLEND, 3, replaceBlend);
			shader_id_set_bits(&id, FS_BIT_BLENDFUNC_A, 4, gstate_blend_func_a());
		}
		else if (replaceBlend > REPLACE_BLEND_STANDARD)
		{
			/* 3 bits. */
			shader_id_set_bits(&id, FS_BIT_REPLACE_BLEND, 3, replaceBlend);
			/* 11 bits total. */
			shader_id_set_bits(&id, FS_BIT_BLENDEQ, 3, SanitizeBlendMode(gstate_blend_eq()));
			shader_id_set_bits(&id, FS_BIT_BLENDFUNC_A, 4, gstate_blend_func_a());
			shader_id_set_bits(&id, FS_BIT_BLENDFUNC_B, 4, gstate_blend_func_b());
		}
		shader_id_set_bit(&id, FS_BIT_FLATSHADE, doFlatShading);
		shader_id_set_bit(&id, FS_BIT_COLOR_WRITEMASK, colorWriteMask);

		/* Stereo support */
		if (gstate_c_use(GPU_USE_SINGLE_PASS_STEREO))
			shader_id_set_bit(&id, FS_BIT_STEREO, true);

		if ((bugs & GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_ADRENO) || (bugs & GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_MALI))
		{
			/* On Adreno, the workaround is safe, so we do simple checks. */
			bool stencilWithoutDepth = (!gstate_is_depth_test_enabled() || !gstate_is_depth_write_enabled()) && !IsStencilTestOutputDisabled();

			if (stencilWithoutDepth)
				shader_id_set_bit(&id, FS_BIT_NO_DEPTH_CANNOT_DISCARD_STENCIL, stencilWithoutDepth);
		}

		/* Forcibly disable NEVER + depth-write on Mali.
		 * TODO: Take this from computed depth test instead of directly from the gstate.
		 * That will take more refactoring though. */
		if ((bugs & GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_MALI) &&
			gstate_depth_test_function() == GE_COMP_NEVER && gstate_is_depth_test_enabled())
			shader_id_set_bit(&id, FS_BIT_DEPTH_TEST_NEVER, true);

		/* In case the USE flag changes (for example, in multisampling we might disable input attachments),
		 * we don't want to accidentally use the wrong cached shader here. So moved it to a bit. */
		if (FragmentIdNeedsFramebufferRead(id))
		{
			if (gstate_c_use(GPU_USE_FRAMEBUFFER_FETCH))
				shader_id_set_bit(&id, FS_BIT_USE_FRAMEBUFFER_FETCH, true);
		}
	}

	return id;
}
