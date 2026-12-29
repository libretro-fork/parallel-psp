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

#include <string.h>

#include "Common/GPU/GPUBugs.h"
#include "Common/GPU/OpenGL/GLFeatures.h"
#include "Common/GPU/ShaderWriter.h"
#include "GPU/ge_constants.h"
#include "GPU/GPUState.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/ShaderBindings.h"
#include "GPU/Common/ShaderUniforms.h"
#include "GPU/Vulkan/SpecializedShaders.h"

static const SamplerDef samplersMono[3] = {
	{ 0, "tex", false },
	{ 1, "fbotex", true },
	{ 2, "pal", false },
};

static const SamplerDef samplersStereo[3] = {
	{ 0, "tex", true },
	{ 1, "fbotex", true },
	{ 2, "pal", false },
};

/* Clamps or wraps by the size (xy of u_texclamp) with half a texel (zw), then adds the offset. */
static void write_clamped_coord(shader_writer_t *p, const char *coord, bool clamped, const char *modulo, char size, char half)
{
	if (clamped)
		shader_writef(p, "(clamp(%s, u_texclamp.%c, u_texclamp.%c - u_texclamp.%c)", coord, half, size, half);
	else
		shader_writef(p, "(%s(%s, u_texclamp.%c)", modulo, coord, size);
	shader_writef(p, " + u_texclampoff.%c)", size);
}

const char *GenerateFragmentShader(FShaderID id, char *buffer, const ShaderLanguageDesc *compat, uint32_t bugs, uint64_t *uniformMask, uint32_t *fragmentShaderFlags, bool precompiledVulkan)
{
	bool useStereo;
	bool highpFog;
	bool highpTexcoord;
	bool enableFragmentTestCache;
	bool fsMinmaxDiscard;
	bool fsDepthClamp;
	bool texture3D;
	bool arrayTexture;
	bool forceDepthWritesOff;
	bool useDiscardStencilBugWorkaround;
	ReplaceAlphaType stencilToAlpha;
	const char *extensions[8] = { NULL };
	int numExtensions;
	uint32_t flags;
	shader_writer_t writer;
	shader_writer_t *p;
	bool specialized;
	bool lmode;
	bool doTexture;
	bool enableFog;
	bool enableAlphaTest;
	bool alphaTestAgainstZero;
	bool testForceToZero;
	bool enableColorTest;
	bool colorTestAgainstZero;
	bool doTextureProjection;
	bool flatBug;
	bool doFlatShading;
	ShaderDepalMode shaderDepalMode;
	GEBufferFormat shaderDepalFmt;
	bool colorWriteMask;
	GEComparison alphaTestFunc;
	GEComparison colorTestFunc;
	bool needShaderTexClamp;
	GETexFunc texFunc;
	ReplaceBlendType replaceBlend;
	bool blueToAlpha;
	bool isModeClear;
	const char *shading;
	GEBlendSrcFactor replaceBlendFuncA;
	GEBlendDstFactor replaceBlendFuncB;
	GEBlendMode replaceBlendEq;
	StencilValueType replaceAlphaWithStencilType;
	GELogicOp replaceLogicOpType;
	bool replaceLogicOp;
	bool needFramebufferRead;
	bool fetchFramebuffer;
	bool readFramebufferTex;
	bool needFragCoord;
	bool writeDepth;
	SimulateLogicOpType simulateLogicOpType;
	bool hasPackUnorm4x8;
	const char *packSuffix;
	const char *replacedAlpha;

	*uniformMask = 0;
	*fragmentShaderFlags = 0;

	useStereo = shader_id_bit(id, FS_BIT_STEREO);
	highpFog = false;
	highpTexcoord = false;
	enableFragmentTestCache = gstate_c_use(GPU_USE_FRAGMENT_TEST_CACHE);

	fsMinmaxDiscard = shader_id_bit(id, FS_BIT_MINMAX_DISCARD);
	fsDepthClamp = shader_id_bit(id, FS_BIT_DEPTH_CLAMP);

	if (compat->gles)
	{
		/* PowerVR needs highp to do the fog in MHU correctly.
		 * Others don't, and some can't handle highp in the fragment shader. */
		highpFog = (gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_BAD) ? true : false;
		highpTexcoord = highpFog;
	}

	texture3D = shader_id_bit(id, FS_BIT_3D_TEXTURE);
	arrayTexture = shader_id_bit(id, FS_BIT_SAMPLE_ARRAY_TEXTURE);
	forceDepthWritesOff = shader_id_bit(id, FS_BIT_DEPTH_TEST_NEVER);
	useDiscardStencilBugWorkaround = shader_id_bit(id, FS_BIT_NO_DEPTH_CANNOT_DISCARD_STENCIL) && !forceDepthWritesOff;

	stencilToAlpha = (ReplaceAlphaType)shader_id_bits(id, FS_BIT_STENCIL_TO_ALPHA, 2);

	numExtensions = 0;
	if (ShaderLanguageIsOpenGL(compat->shaderLanguage))
	{
		if (stencilToAlpha == REPLACE_ALPHA_DUALSOURCE && gl_extensions.EXT_blend_func_extended)
			extensions[numExtensions++] = "#extension GL_EXT_blend_func_extended : require";
		if (gl_extensions.EXT_gpu_shader4)
			extensions[numExtensions++] = "#extension GL_EXT_gpu_shader4 : enable";
		if (compat->framebufferFetchExtension)
			extensions[numExtensions++] = compat->framebufferFetchExtension;
		if (gl_extensions.OES_texture_3D && texture3D)
			extensions[numExtensions++] = "#extension GL_OES_texture_3D: enable";
		if (useDiscardStencilBugWorkaround)
		{
			/* The only use of layout (depth_...) */
			extensions[numExtensions++] = "#extension GL_ARB_conservative_depth : enable\n";
		}
	}

	flags = useStereo ? SHADER_WRITER_FS_AUTO_STEREO : 0;
	p = &writer;
	/* What a specialized shader replaces is not written. */
	specialized = precompiledVulkan && compat->shaderLanguage == GLSL_VULKAN;
	shader_writer_init(p, specialized ? NULL : buffer, compat, SHADER_STAGE_FRAGMENT, extensions, numExtensions, flags);
	if (!specialized)
	{
		char description[512];

		DescribeFragmentShaderID(id, description, sizeof(description));
		shader_writef(p, "// %%%s\n", description);
	}

	p->samplers = arrayTexture ? samplersStereo : samplersMono;
	p->numSamplers = 3;

	lmode = shader_id_bit(id, FS_BIT_LMODE);
	doTexture = shader_id_bit(id, FS_BIT_DO_TEXTURE);
	enableFog = shader_id_bit(id, FS_BIT_ENABLE_FOG);
	enableAlphaTest = shader_id_bit(id, FS_BIT_ALPHA_TEST);

	alphaTestAgainstZero = shader_id_bit(id, FS_BIT_ALPHA_AGAINST_ZERO);
	testForceToZero = shader_id_bit(id, FS_BIT_TEST_DISCARD_TO_ZERO);
	enableColorTest = shader_id_bit(id, FS_BIT_COLOR_TEST);
	colorTestAgainstZero = shader_id_bit(id, FS_BIT_COLOR_AGAINST_ZERO);
	doTextureProjection = shader_id_bit(id, FS_BIT_DO_TEXTURE_PROJ);

	if (texture3D && arrayTexture)
		return "Invalid combination of 3D texture and array texture, shouldn't happen";
	if (compat->shaderLanguage != GLSL_VULKAN && arrayTexture)
		return "We only do array textures for framebuffers in Vulkan.";

	flatBug = (bugs & GPU_BUG_BROKEN_FLAT_IN_SHADER);

	doFlatShading = shader_id_bit(id, FS_BIT_FLATSHADE) && !flatBug;
	if (doFlatShading)
		*fragmentShaderFlags |= FRAGMENT_SHADER_USES_FLAT_SHADING;

	shaderDepalMode = (ShaderDepalMode)shader_id_bits(id, FS_BIT_SHADER_DEPAL_MODE, 2);
	shaderDepalFmt = (GEBufferFormat)(shader_id_bits(id, FS_BIT_SHADER_DEPAL_FORMAT, 3));
	if (texture3D)
		shaderDepalMode = SHADER_DEPAL_OFF;
	if (!compat->bitwiseOps && shaderDepalMode != SHADER_DEPAL_OFF)
		return "depal requires bitwise ops";
	colorWriteMask = shader_id_bit(id, FS_BIT_COLOR_WRITEMASK) && compat->bitwiseOps;

	alphaTestFunc = (GEComparison)shader_id_bits(id, FS_BIT_ALPHA_TEST_FUNC, 3);
	colorTestFunc = (GEComparison)shader_id_bits(id, FS_BIT_COLOR_TEST_FUNC, 2);
	needShaderTexClamp = shader_id_bit(id, FS_BIT_SHADER_TEX_CLAMP);

	texFunc = (GETexFunc)shader_id_bits(id, FS_BIT_TEXFUNC, 3);

	replaceBlend = (ReplaceBlendType)shader_id_bits(id, FS_BIT_REPLACE_BLEND, 3);

	blueToAlpha = replaceBlend == REPLACE_BLEND_BLUE_TO_ALPHA;

	isModeClear = shader_id_bit(id, FS_BIT_CLEARMODE);

	shading = "";
	if (compat->glslES30 || compat->shaderLanguage == GLSL_VULKAN)
		shading = doFlatShading ? "flat" : "";

	replaceBlendFuncA = (GEBlendSrcFactor)shader_id_bits(id, FS_BIT_BLENDFUNC_A, 4);
	replaceBlendFuncB = (GEBlendDstFactor)shader_id_bits(id, FS_BIT_BLENDFUNC_B, 4);
	replaceBlendEq = (GEBlendMode)shader_id_bits(id, FS_BIT_BLENDEQ, 3);
	replaceAlphaWithStencilType = (StencilValueType)shader_id_bits(id, FS_BIT_REPLACE_ALPHA_WITH_STENCIL_TYPE, 4);

	/* Distinct from the logic op simulation support. */
	replaceLogicOpType = isModeClear ? GE_LOGIC_COPY : (GELogicOp)shader_id_bits(id, FS_BIT_REPLACE_LOGIC_OP, 4);
	replaceLogicOp = replaceLogicOpType != GE_LOGIC_COPY && compat->bitwiseOps;

	needFramebufferRead = replaceBlend == REPLACE_BLEND_READ_FRAMEBUFFER || colorWriteMask || replaceLogicOp;

	fetchFramebuffer = needFramebufferRead && shader_id_bit(id, FS_BIT_USE_FRAMEBUFFER_FETCH);
	readFramebufferTex = needFramebufferRead && !shader_id_bit(id, FS_BIT_USE_FRAMEBUFFER_FETCH);

	if (fetchFramebuffer && (compat->shaderLanguage != GLSL_3xx || !compat->lastFragData))
		return "framebuffer fetch requires GLSL 3xx";

	needFragCoord = readFramebufferTex || gstate_c_use(GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT);
	writeDepth = (gstate_c_use(GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT) || fsDepthClamp) && !forceDepthWritesOff;

	/* TODO: We could have a separate mechanism to support more ops using the shader blending mechanism,
	 * on hardware that can do proper bit math in fragment shaders. */
	simulateLogicOpType = (SimulateLogicOpType)shader_id_bits(id, FS_BIT_SIMULATE_LOGIC_OP_TYPE, 2);

	if (shaderDepalMode != SHADER_DEPAL_OFF && !doTexture)
		return "depal requires a texture";

	if (compat->shaderLanguage == GLSL_VULKAN)
	{
		if (useDiscardStencilBugWorkaround && !writeDepth)
			shader_write(p, "layout (depth_unchanged) out float gl_FragDepth;\n");

		shader_writef(p, "layout (std140, set = 0, binding = %d) uniform baseUBO {\n", DRAW_BINDING_DYNUBO_BASE);
		shader_write_base_uniforms(p);
		shader_write(p, "};\n");
		if (doTexture)
			shader_writef(p, "layout (set = 0, binding = %d) uniform %s%s tex;\n", DRAW_BINDING_TEXTURE, texture3D ? "sampler3D" : "sampler2D", arrayTexture ? "Array" : "");

		if (readFramebufferTex)
		{
			/* The framebuffer texture is always bound as an array. */
			shader_writef(p, "layout (set = 0, binding = %d) uniform sampler2DArray fbotex;\n", DRAW_BINDING_2ND_TEXTURE);
		}

		if (shaderDepalMode != SHADER_DEPAL_OFF)
			shader_writef(p, "layout (set = 0, binding = %d) uniform sampler2D pal;\n", DRAW_BINDING_DEPAL_TEXTURE);

		/* Note: the precision qualifiers must match the vertex shader! */
		shader_writef(p, "layout (location = 1) %s in lowp vec4 v_color0;\n", shading);
		if (lmode)
			shader_writef(p, "layout (location = 2) %s in lowp vec3 v_color1;\n", shading);
		shader_write(p, "layout (location = 3) in highp float v_fogdepth;\n");
		if (doTexture)
			shader_write(p, "layout (location = 0) in highp vec3 v_texcoord;\n");
		if (fsMinmaxDiscard || fsDepthClamp)
			shader_write(p, "layout (location = 4) in highp vec2 v_zw;\n");

		if (enableAlphaTest && !alphaTestAgainstZero)
			shader_write(p, "int roundAndScaleTo255i(in highp float x) { return int(floor(x * 255.0 + 0.5)); }\n");
		if (enableColorTest && !colorTestAgainstZero)
			shader_write(p, "uint roundAndScaleTo8x4(in highp vec3 x) { uvec3 u = uvec3(floor(x * 255.0 + 0.5)); return u.r | (u.g << 8) | (u.b << 16); }\n");

		shader_write(p, "layout (location = 0, index = 0) out vec4 fragColor0;\n");
		if (stencilToAlpha == REPLACE_ALPHA_DUALSOURCE)
			shader_write(p, "layout (location = 0, index = 1) out vec4 fragColor1;\n");
	}
	else if (compat->shaderLanguage == HLSL_D3D11)
	{
		const char *colorInterpolation;

		shader_write(p, "SamplerState texSamp : register(s0);\n");
		if (texture3D)
			shader_write(p, "Texture3D<vec4> tex : register(t0);\n");
		else
			shader_write(p, "Texture2D<vec4> tex : register(t0);\n");
		if (readFramebufferTex)
		{
			/* No sampler required, we Load */
			shader_write(p, "Texture2D<vec4> fbotex : register(t1);\n");
		}

		if (shaderDepalMode != SHADER_DEPAL_OFF)
		{
			shader_write(p, "SamplerState palSamp : register(s3);\n");
			shader_write(p, "Texture2D<vec4> pal : register(t3);\n");
			shader_write(p, "float2 textureSize(Texture2D<float4> tex, int mip) { float2 size; tex.GetDimensions(size.x, size.y); return size; }\n");
		}

		shader_write(p, "cbuffer base : register(b0) {\n");
		shader_write_base_uniforms(p);
		shader_write(p, "};\n");

		if (enableAlphaTest)
			shader_write(p, "int roundAndScaleTo255i(float x) { return int(floor(x * 255.0f + 0.5f)); }\n");
		if (enableColorTest)
			shader_write(p, "uint roundAndScaleTo8x4(float3 x) { uvec3 u = (floor(x * 255.0f + 0.5f)); return u.r | (u.g << 8) | (u.b << 16); }\n");

		shader_write(p, "struct PS_IN {\n");
		/* If we always have a texcoord in the VS, we always need it in the PS too for the structs to match. */
		shader_write(p, "  vec3 v_texcoord: TEXCOORD0;\n");
		colorInterpolation = doFlatShading ? "nointerpolation " : "";
		shader_writef(p, "  %svec4 v_color0: COLOR0;\n", colorInterpolation);
		if (lmode)
			shader_write(p, "  vec3 v_color1: COLOR1;\n");
		shader_write(p, "  float v_fogdepth: TEXCOORD1;\n");
		if (needFragCoord)
			shader_write(p, "  vec4 pixelPos : SV_POSITION;\n");
		if (fsMinmaxDiscard || fsDepthClamp)
			shader_write(p, "  vec2 v_zw : TEXCOORD2;\n");
		shader_write(p, "};\n");

		shader_write(p, "struct PS_OUT {\n");
		if (stencilToAlpha == REPLACE_ALPHA_DUALSOURCE)
		{
			shader_write(p, "  vec4 target : SV_Target0;\n");
			shader_write(p, "  vec4 target1 : SV_Target1;\n");
		}
		else
		{
			shader_write(p, "  vec4 target : SV_Target;\n");
		}
		if (writeDepth)
			shader_write(p, "  float depth : SV_Depth;\n");
		shader_write(p, "};\n");
	}
	else if (ShaderLanguageIsOpenGL(compat->shaderLanguage))
	{
		if ((shaderDepalMode != SHADER_DEPAL_OFF || colorWriteMask) && gl_extensions.IsGLES)
			shader_write(p, "precision highp int;\n");

		if (doTexture)
		{
			if (texture3D)
			{
				/* For whatever reason, a precision specifier is required here. */
				shader_write(p, "uniform lowp sampler3D tex;\n");
			}
			else
			{
				shader_write(p, "uniform sampler2D tex;\n");
			}
			*uniformMask |= DIRTY_TEX_ALPHA_MUL;
			shader_write(p, "uniform vec2 u_texNoAlphaMul;\n");
		}

		if (readFramebufferTex)
		{
			if (!compat->texelFetch)
				shader_write(p, "uniform vec2 u_fbotexSize;\n");
			shader_write(p, "uniform sampler2D fbotex;\n");
		}

		if (!isModeClear && replaceBlend > REPLACE_BLEND_STANDARD)
		{
			*uniformMask |= DIRTY_SHADERBLEND;
			if (replaceBlendFuncA >= GE_SRCBLEND_FIXA)
				shader_write(p, "uniform vec3 u_blendFixA;\n");
			if (replaceBlendFuncB >= GE_DSTBLEND_FIXB)
				shader_write(p, "uniform vec3 u_blendFixB;\n");
		}

		if (needShaderTexClamp && doTexture)
		{
			*uniformMask |= DIRTY_TEXCLAMP;
			shader_write(p, "uniform vec4 u_texclamp;\n");
			shader_write(p, "uniform vec2 u_texclampoff;\n");
		}

		/* TODO: Can get rid of some of this in the != 0 cases. */
		if (enableAlphaTest || enableColorTest)
		{
			if (enableFragmentTestCache)
			{
				shader_write(p, "uniform sampler2D testtex;\n");
			}
			else
			{
				*uniformMask |= DIRTY_ALPHACOLORREF;
				if (compat->bitwiseOps)
					shader_write(p, "uniform uint u_alphacolorref;\n");
				else
					shader_write(p, "uniform vec4 u_alphacolorref;\n");
				if (compat->bitwiseOps && ((enableColorTest && !colorTestAgainstZero) || (enableAlphaTest && !alphaTestAgainstZero)))
				{
					*uniformMask |= DIRTY_ALPHACOLORMASK;
					shader_write(p, "uniform uint u_alphacolormask;\n");
				}
			}
		}

		if (shaderDepalMode != SHADER_DEPAL_OFF)
		{
			shader_write(p, "uniform sampler2D pal;\n");
			shader_write(p, "uniform uint u_depal_mask_shift_off_fmt;\n");
			*uniformMask |= DIRTY_DEPAL;
		}

		if (colorWriteMask)
		{
			shader_write(p, "uniform uint u_colorWriteMask;\n");
			*uniformMask |= DIRTY_COLORWRITEMASK;
		}

		if (stencilToAlpha && replaceAlphaWithStencilType == STENCIL_VALUE_UNIFORM)
		{
			*uniformMask |= DIRTY_STENCILREPLACEVALUE;
			shader_write(p, "uniform float u_stencilReplaceValue;\n");
		}
		if (doTexture && texFunc == GE_TEXFUNC_BLEND)
		{
			*uniformMask |= DIRTY_TEXENV;
			shader_write(p, "uniform vec3 u_texenv;\n");
		}

		if (texture3D)
		{
			*uniformMask |= DIRTY_MIPBIAS;
			shader_write(p, "uniform float u_mipBias;\n");
		}

		if (fsMinmaxDiscard)
		{
			*uniformMask |= DIRTY_RASTER_OFFSET; /* they're updated together */
			shader_write(p, "uniform vec2 u_minZmaxZ;\n");
		}

		/* Varyings */

		shader_writef(p, "%s %s lowp vec4 v_color0;\n", shading, compat->varying_fs);
		if (lmode)
			shader_writef(p, "%s %s lowp vec3 v_color1;\n", shading, compat->varying_fs);
		if (enableFog)
		{
			*uniformMask |= DIRTY_FOGCOLOR;
			shader_write(p, "uniform vec3 u_fogcolor;\n");
		}
		shader_writef(p, "%s %s float v_fogdepth;\n", compat->varying_fs, highpFog ? "highp" : "mediump");
		if (doTexture)
			shader_writef(p, "%s %s vec3 v_texcoord;\n", compat->varying_fs, highpTexcoord ? "highp" : "mediump");
		if (fsMinmaxDiscard || fsDepthClamp)
			shader_writef(p, "%s highp vec2 v_zw;\n", compat->varying_fs);

		if (!enableFragmentTestCache)
		{
			if (enableAlphaTest && !alphaTestAgainstZero)
			{
				if (compat->bitwiseOps)
					shader_write(p, "int roundAndScaleTo255i(in float x) { return int(floor(x * 255.0 + 0.5)); }\n");
				else if (gl_extensions.gpuVendor == GPU_VENDOR_IMGTEC)
					shader_write(p, "float roundTo255thf(in mediump float x) { mediump float y = x + (0.5/255.0); return y - fract(y * 255.0) * (1.0 / 255.0); }\n");
				else
					shader_write(p, "float roundAndScaleTo255f(in float x) { return floor(x * 255.0 + 0.5); }\n");
			}
			if (enableColorTest && !colorTestAgainstZero)
			{
				if (compat->bitwiseOps)
					shader_write(p, "uint roundAndScaleTo8x4(in vec3 x) { uvec3 u = uvec3(floor(x * 255.92)); return u.r | (u.g << 0x8u) | (u.b << 0x10u); }\n");
				else if (gl_extensions.gpuVendor == GPU_VENDOR_IMGTEC)
					shader_write(p, "vec3 roundTo255thv(in vec3 x) { vec3 y = x + (0.5/255.0); return y - fract(y * 255.0) * (1.0 / 255.0); }\n");
				else
					shader_write(p, "vec3 roundAndScaleTo255v(in vec3 x) { return floor(x * 255.0 + 0.5); }\n");
			}
		}

		if (!strcmp(compat->fragColor0, "fragColor0"))
		{
			const char *qualifierColor0 = "out";

			if (fetchFramebuffer && compat->lastFragData && !strcmp(compat->lastFragData, compat->fragColor0))
				qualifierColor0 = "inout";
			/* Output the output color definitions. */
			if (stencilToAlpha == REPLACE_ALPHA_DUALSOURCE)
			{
				shader_writef(p, "%s vec4 fragColor0;\n", qualifierColor0);
				shader_write(p, "out vec4 fragColor1;\n");
			}
			else
			{
				shader_writef(p, "%s vec4 fragColor0;\n", qualifierColor0);
			}
		}
	}

	hasPackUnorm4x8 = false;
	if (compat->shaderLanguage == GLSL_VULKAN)
	{
		hasPackUnorm4x8 = true;
	}
	else if (ShaderLanguageIsOpenGL(compat->shaderLanguage))
	{
		if (compat->gles)
			hasPackUnorm4x8 = compat->glslVersionNumber >= 310;
		else
			hasPackUnorm4x8 = compat->glslVersionNumber >= 400;
	}

	packSuffix = "";
	if (!hasPackUnorm4x8)
		packSuffix = "R";

	/* Provide implementations of packUnorm4x8 and unpackUnorm4x8 if not available. */
	if ((colorWriteMask || replaceLogicOp) && !hasPackUnorm4x8)
	{
		shader_writef(p, "uint packUnorm4x8%s(%svec4 v) {\n", packSuffix, compat->shaderLanguage == GLSL_VULKAN ? "highp " : "");
		shader_write(p, "  highp vec4 f = clamp(v, 0.0, 1.0);\n");
		shader_write(p, "  uvec4 u = uvec4(floor(255.0 * f + 0.5));\n");
		shader_write(p, "  return u.x | (u.y << 0x8u) | (u.z << 0x10u) | (u.w << 0x18u);\n");
		shader_write(p, "}\n");

		shader_writef(p, "vec4 unpackUnorm4x8%s(highp uint x) {\n", packSuffix);
		shader_write(p, "  highp uvec4 u = uvec4(x & 0xFFu, (x >> 0x8u) & 0xFFu, (x >> 0x10u) & 0xFFu, (x >> 0x18u) & 0xFFu);\n");
		shader_write(p, "  highp vec4 f = vec4(u);\n");
		shader_write(p, "  return f * (1.0 / 255.0);\n");
		shader_write(p, "}\n");
	}

	/* PowerVR needs a custom modulo function. For some reason, this has far higher precision than the builtin one. */
	if ((gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_BAD) && needShaderTexClamp)
		shader_write(p, "float mymod(float a, float b) { return a - b * floor(a / b); }\n");

	if (compat->shaderLanguage == HLSL_D3D11)
	{
		shader_write(p, "PS_OUT main( PS_IN In ) {\n");
		shader_write(p, "  PS_OUT outfragment;\n");
		if (needFragCoord)
			shader_write(p, "  vec4 gl_FragCoord = In.pixelPos;\n");
		if (writeDepth)
			shader_write(p, "  float gl_FragDepth;\n");
	}
	else
	{
		shader_write(p, "void main() {\n");
	}

	if (compat->shaderLanguage == HLSL_D3D11)
	{
		shader_write(p, "  vec4 v_color0 = In.v_color0;\n");
		if (lmode)
			shader_write(p, "  vec3 v_color1 = In.v_color1;\n");
		if (enableFog)
			shader_write(p, "  float v_fogdepth = In.v_fogdepth;\n");
		if (doTexture)
			shader_write(p, "  vec3 v_texcoord = In.v_texcoord;\n");
		if (fsMinmaxDiscard || fsDepthClamp)
			shader_write(p, "  vec2 v_zw = In.v_zw;\n");
	}

	/* Two things read from the old framebuffer - shader replacement blending and bit-level masking. */
	if (readFramebufferTex)
	{
		if (compat->shaderLanguage == HLSL_D3D11)
			shader_write(p, "  vec4 destColor = fbotex.Load(int3((int)gl_FragCoord.x, (int)gl_FragCoord.y, 0));\n");
		else if (compat->shaderLanguage == GLSL_VULKAN)
			shader_writef(p, "  lowp vec4 destColor = %s(fbotex, ivec3(gl_FragCoord.x, gl_FragCoord.y, %s), 0);\n", compat->texelFetch, useStereo ? "float(gl_ViewIndex)" : "0");
		else if (!compat->texelFetch)
			shader_writef(p, "  lowp vec4 destColor = %s(fbotex, gl_FragCoord.xy * u_fbotexSize.xy);\n", compat->texture);
		else
			shader_writef(p, "  lowp vec4 destColor = %s(fbotex, ivec2(gl_FragCoord.x, gl_FragCoord.y), 0);\n", compat->texelFetch);
	}
	else if (fetchFramebuffer)
	{
		/* If we have EXT_shader_framebuffer_fetch / ARM_shader_framebuffer_fetch, we skip the blit.
		 * We can just read the prev value more directly. */
		if (compat->shaderLanguage == GLSL_3xx)
		{
			shader_writef(p, "  lowp vec4 destColor = %s;\n", compat->lastFragData);
		}
		else if (compat->shaderLanguage == GLSL_VULKAN)
		{
			shader_write(p, "  lowp vec4 destColor = subpassLoad(inputColor);\n");
		}
		else
		{
		}
	}

	if (isModeClear)
	{
		/* Clear mode does not allow any fancy shading. */
		shader_write(p, "  vec4 v = v_color0;\n");
	}
	else
	{
		const char *secondary = "";
		const char *alphaTestXCoord;
		const char *discardStatement;
		/* Secondary color for specular on top of texture */
		if (lmode)
		{
			shader_write(p, "  vec4 s = vec4(v_color1, 0.0);\n");
			secondary = " + s";
		}

		if (doTexture)
		{
			const char *texcoord = "v_texcoord";
			/* TODO: Not sure the right way to do this for projection.
			 * This path destroys resolution on older PowerVR no matter what I do if projection is needed,
			 * so we disable it on SGX 540 and lesser, and live with the consequences. */
			bool terriblePrecision = (gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_TERRIBLE) != 0;
			bool clampDisabled = doTextureProjection && terriblePrecision;
			/* Also with terrible precision we can't do wrapping without destroying the image. See #9189 */
			if (terriblePrecision && (!shader_id_bit(id, FS_BIT_CLAMP_S) || !shader_id_bit(id, FS_BIT_CLAMP_T)))
				clampDisabled = true;
			if (needShaderTexClamp && !clampDisabled)
			{
				/* We may be clamping inside a larger surface (tex = 64x64, buffer=480x272).
				 * We may also be wrapping in such a surface, or either one in a too-small surface.
				 * Obviously, clamping to a smaller surface won't work.  But better to clamp to something. */
				const char *modulo = (gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_BAD) ? "mymod" : "mod";

				shader_write(p, "  vec2 fixedcoord = vec2(");
				write_clamped_coord(p, doTextureProjection ? "(v_texcoord.x / v_texcoord.z)" : "v_texcoord.x", shader_id_bit(id, FS_BIT_CLAMP_S), modulo, 'x', 'z');
				shader_write(p, ", ");
				write_clamped_coord(p, doTextureProjection ? "(v_texcoord.y / v_texcoord.z)" : "v_texcoord.y", shader_id_bit(id, FS_BIT_CLAMP_T), modulo, 'y', 'w');
				shader_write(p, ");\n");
				texcoord = "fixedcoord";
				/* We already projected it. */
				doTextureProjection = false;
			}

			switch (shaderDepalMode)
			{
			case SHADER_DEPAL_OFF:
				if (compat->shaderLanguage == HLSL_D3D11)
				{
					if (texture3D)
						if (doTextureProjection)
							shader_write(p, "  vec4 t = tex.Sample(texSamp, vec3(v_texcoord.xy / v_texcoord.z, u_mipBias));\n");
						else
							shader_writef(p, "  vec4 t = tex.Sample(texSamp, vec3(%s.xy, u_mipBias));\n", texcoord);
					else if (doTextureProjection)
						shader_write(p, "  vec4 t = tex.Sample(texSamp, v_texcoord.xy / v_texcoord.z);\n");
					else
						shader_writef(p, "  vec4 t = tex.Sample(texSamp, %s.xy);\n", texcoord);
				}
				else
				{
					/* Note that here we're relying on the filter to be linear. We would have to otherwise to do two samples and manually filter in Z.
					 * Let's add that if we run into a case... */
					if (texture3D)
					{
						if (doTextureProjection)
							shader_writef(p, "  vec4 t = %sProj(tex, vec4(%s.xy, u_mipBias, %s.z));\n", compat->texture3D, texcoord, texcoord);
						else
							shader_writef(p, "  vec4 t = %s(tex, vec3(%s.xy, u_mipBias));\n", compat->texture3D, texcoord);
					}
					else if (arrayTexture)
					{

						/* Used for stereo rendering. */
						const char *arrayIndex = useStereo ? "float(gl_ViewIndex)" : "0.0";

						if (doTextureProjection)
						{
							/* There's no textureProj for array textures, so we need to emulate it.
							 * Should be fine on any Vulkan-compatible hardware. */
							shader_writef(p, "  vec2 uv_proj = (%s.xy) / (%s.z);\n", texcoord, texcoord);
							shader_writef(p, "  vec4 t = %s(tex, vec3(uv_proj, %s));\n", compat->texture, arrayIndex);
						}
						else
						{
							shader_writef(p, "  vec4 t = %s(tex, vec3(%s.xy, %s));\n", compat->texture, texcoord, arrayIndex);
						}
					}
					else
					{
						if (doTextureProjection)
							shader_writef(p, "  vec4 t = %sProj(tex, %s);\n", compat->texture, texcoord);
						else
							shader_writef(p, "  vec4 t = %s(tex, %s.xy);\n", compat->texture, texcoord);
					}
				}
				break;
			case SHADER_DEPAL_SMOOTHED:
				/* Specific mode for Test Drive. Fixes the banding. */
				if (doTextureProjection)
				{
					/* We don't use textureProj because we need better control and it's probably not much of a savings anyway.
					 * However it is good for precision on older hardware like PowerVR. */
					shader_writef(p, "  vec2 uv = %s.xy/%s.z;\n  vec2 uv_round;\n", texcoord, texcoord);
				}
				else
				{
					shader_writef(p, "  vec2 uv = %s.xy;\n  vec2 uv_round;\n", texcoord);
				}
				/* Restrictions on this are checked before setting the smoothed flag.
				 * Only RGB565 and RGBA5551 are supported, and only the specific shifts hitting the
				 * channels directly.
				 * Also, since we know the CLUT is smooth, we do not need to do the bilinear filter manually, we can just
				 * lookup with the filtered value once. */
				shader_write(p, "  vec4 t = ");
				shader_write_sample(p, "tex", "uv");
				shader_write(p, ";\n");
				shader_write(p, "  uint depalShift = (u_depal_mask_shift_off_fmt >> 0x8u) & 0xFFu;\n");
				shader_write(p, "  uint depalOffset = ((u_depal_mask_shift_off_fmt >> 0x10u) & 0xFFu) << 0x4u;\n");
				shader_write(p, "  uint depalFmt = (u_depal_mask_shift_off_fmt >> 0x18u) & 0x3u;\n");
				shader_write(p, "  float index0 = t.r;\n");
				shader_write(p, "  float factor = 31.0 / 256.0;\n");
				shader_write(p, "  if (depalFmt == 0x0u) {\n"); /* yes, different versions of Test Drive use different formats. Could do compile time by adding more compat flags but meh. */
				shader_write(p, "    if (depalShift == 0x5u) { index0 = t.g; factor = 63.0 / 256.0; }\n");
				shader_write(p, "    else if (depalShift == 0xBu) { index0 = t.b; }\n");
				shader_write(p, "  } else {\n");
				shader_write(p, "    if (depalShift == 0x5u) { index0 = t.g; }\n");
				shader_write(p, "    else if (depalShift == 0xAu) { index0 = t.b; }\n");
				shader_write(p, "  }\n");
				shader_write(p, "  float offset = float(depalOffset) / 256.0;\n");
				shader_write(p, "  t = ");
				shader_write_sample(p, "pal", "vec2((index0 * factor + offset) * 0.5 + 0.5 / 512.0, 0.0)");
				shader_write(p, ";\n"); /* 0.5 for 512-entry CLUT. */
				break;
			case SHADER_DEPAL_NORMAL:
				if (doTextureProjection)
				{
					/* We don't use textureProj because we need better control and it's probably not much of a savings anyway.
					 * However it is good for precision on older hardware like PowerVR. */
					shader_writef(p, "  vec2 uv = %s.xy/%s.z;\n  vec2 uv_round;\n", texcoord, texcoord);
				}
				else
				{
					shader_writef(p, "  vec2 uv = %s.xy;\n  vec2 uv_round;\n", texcoord);
				}
				shader_write(p, "  vec2 tsize = vec2(textureSize(tex, 0).xy);\n");
				shader_write(p, "  vec2 fraction;\n");
				shader_write(p, "  bool bilinear = (u_depal_mask_shift_off_fmt >> 0x1Fu) != 0x0u;\n");
				shader_write(p, "  if (bilinear) {\n");
				shader_write(p, "    uv_round = uv * tsize - vec2(0.5, 0.5);\n");
				shader_write(p, "    fraction = fract(uv_round);\n");
				shader_write(p, "    uv_round = (uv_round - fraction + vec2(0.5, 0.5)) / tsize;\n"); /* We want to take our four point samples at pixel centers. */
				shader_write(p, "  } else {\n");
				shader_write(p, "    uv_round = uv;\n");
				shader_write(p, "  }\n");

				/* TODO: Use fetch here when possible. */
				shader_write(p, "  highp vec4 t = ");
				shader_write_sample(p, "tex", "uv_round");
				shader_write(p, ";\n");
				shader_write(p, "  highp vec4 t1 = ");
				shader_write_sample_offset(p, "tex", "uv_round", 1, 0);
				shader_write(p, ";\n");
				shader_write(p, "  highp vec4 t2 = ");
				shader_write_sample_offset(p, "tex", "uv_round", 0, 1);
				shader_write(p, ";\n");
				shader_write(p, "  highp vec4 t3 = ");
				shader_write_sample_offset(p, "tex", "uv_round", 1, 1);
				shader_write(p, ";\n");

				shader_write(p, "  uint depalMask = (u_depal_mask_shift_off_fmt & 0xFFu);\n");
				shader_write(p, "  uint depalShift = (u_depal_mask_shift_off_fmt >> 0x8u) & 0xFFu;\n");
				shader_write(p, "  uint depalOffset = ((u_depal_mask_shift_off_fmt >> 0x10u) & 0xFFu) << 0x4u;\n");
				shader_write(p, "  uint depalFmt = (u_depal_mask_shift_off_fmt >> 0x18u) & 0x3u;\n");
				shader_write(p, "  uvec4 col; uint index0; uint index1; uint index2; uint index3;\n");

				switch (shaderDepalFmt)
				{
				case GE_FORMAT_565:
					shader_write(p, "  col = uvec4(t.rgb * vec3(31.99, 63.99, 31.99), 0);\n");
					shader_write(p, "  index0 = (col.b << 0xBu) | (col.g << 0x5u) | (col.r);\n");
					shader_write(p, "  if (bilinear) {\n");
					shader_write(p, "    col = uvec4(t1.rgb * vec3(31.99, 63.99, 31.99), 0);\n");
					shader_write(p, "    index1 = (col.b << 0xBu) | (col.g << 0x5u) | (col.r);\n");
					shader_write(p, "    col = uvec4(t2.rgb * vec3(31.99, 63.99, 31.99), 0);\n");
					shader_write(p, "    index2 = (col.b << 0xBu) | (col.g << 0x5u) | (col.r);\n");
					shader_write(p, "    col = uvec4(t3.rgb * vec3(31.99, 63.99, 31.99), 0);\n");
					shader_write(p, "    index3 = (col.b << 0xBu) | (col.g << 0x5u) | (col.r);\n");
					shader_write(p, "  }\n");
					break;
				case GE_FORMAT_5551:
					shader_write(p, "  col = uvec4(t.rgba * vec4(31.99, 31.99, 31.99, 1.0));\n");
					shader_write(p, "  index0 = (col.a << 0xFu) | (col.b << 0xAu) | (col.g << 0x5u) | (col.r);\n");
					shader_write(p, "  if (bilinear) {\n");
					shader_write(p, "    col = uvec4(t1.rgba * vec4(31.99, 31.99, 31.99, 1.0));\n");
					shader_write(p, "    index1 = (col.a << 0xFu) | (col.b << 0xAu) | (col.g << 0x5u) | (col.r);\n");
					shader_write(p, "    col = uvec4(t2.rgba * vec4(31.99, 31.99, 31.99, 1.0));\n");
					shader_write(p, "    index2 = (col.a << 0xFu) | (col.b << 0xAu) | (col.g << 0x5u) | (col.r);\n");
					shader_write(p, "    col = uvec4(t3.rgba * vec4(31.99, 31.99, 31.99, 1.0));\n");
					shader_write(p, "    index3 = (col.a << 0xFu) | (col.b << 0xAu) | (col.g << 0x5u) | (col.r);\n");
					shader_write(p, "  }\n");
					break;
				case GE_FORMAT_4444:
					shader_write(p, "  col = uvec4(t.rgba * 15.99);\n");
					shader_write(p, "  index0 = (col.a << 0xCu) | (col.b << 0x8u) | (col.g << 0x4u) | (col.r);\n");
					shader_write(p, "  if (bilinear) {\n");
					shader_write(p, "    col = uvec4(t1.rgba * 15.99);\n");
					shader_write(p, "    index1 = (col.a << 0xCu) | (col.b << 0x8u) | (col.g << 0x4u) | (col.r);\n");
					shader_write(p, "    col = uvec4(t2.rgba * 15.99);\n");
					shader_write(p, "    index2 = (col.a << 0xCu) | (col.b << 0x8u) | (col.g << 0x4u) | (col.r);\n");
					shader_write(p, "    col = uvec4(t3.rgba * 15.99);\n");
					shader_write(p, "    index3 = (col.a << 0xCu) | (col.b << 0x8u) | (col.g << 0x4u) | (col.r);\n");
					shader_write(p, "  }\n");
					break;
				case GE_FORMAT_8888:
					shader_write(p, "  col = uvec4(t.rgba * 255.99);\n");
					shader_write(p, "  index0 = (col.a << 0x18u) | (col.b << 0x10u) | (col.g << 0x8u) | (col.r);\n");
					shader_write(p, "  if (bilinear) {\n");
					shader_write(p, "    col = uvec4(t1.rgba * 255.99);\n");
					shader_write(p, "    index1 = (col.a << 0x18u) | (col.b << 0x10u) | (col.g << 0x8u) | (col.r);\n");
					shader_write(p, "    col = uvec4(t2.rgba * 255.99);\n");
					shader_write(p, "    index2 = (col.a << 0x18u) | (col.b << 0x10u) | (col.g << 0x8u) | (col.r);\n");
					shader_write(p, "    col = uvec4(t3.rgba * 255.99);\n");
					shader_write(p, "    index3 = (col.a << 0x18u) | (col.b << 0x10u) | (col.g << 0x8u) | (col.r);\n");
					shader_write(p, "  }\n");
					break;
				case GE_FORMAT_CLUT8:
					shader_write(p, "  index0 = uint(t.r * 255.99);\n");
					shader_write(p, "  if (bilinear) {\n");
					shader_write(p, "    index1 = uint(t1.r * 255.99);\n");
					shader_write(p, "    index2 = uint(t2.r * 255.99);\n");
					shader_write(p, "    index3 = uint(t3.r * 255.99);\n");
					shader_write(p, "  }\n");
					break;
				case GE_FORMAT_DEPTH16:
					shader_write(p, "  index0 = uint(t.r * 65535.99);\n");
					shader_write(p, "  if (bilinear) {\n");
					shader_write(p, "    index1 = uint(t1.r * 65535.99);\n");
					shader_write(p, "    index2 = uint(t2.r * 65535.99);\n");
					shader_write(p, "    index3 = uint(t3.r * 65535.99);\n");
					shader_write(p, "  }\n");
					break;
				default:
					/* Invalid, but the unit test can produce this inadvertently. */
					shader_write(p, "  index0 = 0u;\n");
					shader_write(p, "  index1 = 0u;\n");
					shader_write(p, "  index2 = 0u;\n");
					shader_write(p, "  index3 = 0u;\n");
					break;
				}
				shader_write(p, "  index0 = ((index0 >> depalShift) & depalMask) | depalOffset;\n");
				shader_write(p, "  t = ");
				shader_write_load(p, "pal", "ivec2(index0, 0)", 0);
				shader_write(p, ";\n");
				/* Compare final palette entries, never a mapped index with raw texels. */
				shader_write(p, "  if (bilinear) {\n");
				shader_write(p, "    index1 = ((index1 >> depalShift) & depalMask) | depalOffset;\n");
				shader_write(p, "    index2 = ((index2 >> depalShift) & depalMask) | depalOffset;\n");
				shader_write(p, "    index3 = ((index3 >> depalShift) & depalMask) | depalOffset;\n");
				shader_write(p, "  }\n");
				shader_write(p, "  if (bilinear && !(index0 == index1 && index1 == index2 && index2 == index3)) {\n");
				shader_write(p, "    t1 = ");
				shader_write_load(p, "pal", "ivec2(index1, 0)", 0);
				shader_write(p, ";\n");
				shader_write(p, "    t2 = ");
				shader_write_load(p, "pal", "ivec2(index2, 0)", 0);
				shader_write(p, ";\n");
				shader_write(p, "    t3 = ");
				shader_write_load(p, "pal", "ivec2(index3, 0)", 0);
				shader_write(p, ";\n");
				shader_write(p, "    t = mix(t, t1, fraction.x);\n");
				shader_write(p, "    t2 = mix(t2, t3, fraction.x);\n");
				shader_write(p, "    t = mix(t, t2, fraction.y);\n");
				shader_write(p, "  }\n");
				break;
			case SHADER_DEPAL_CLUT8_8888:
				if (doTextureProjection)
				{
					/* We don't use textureProj because we need better control and it's probably not much of a savings anyway.
					 * However it is good for precision on older hardware like PowerVR. */
					shader_writef(p, "  vec2 uv = %s.xy/%s.z;\n  vec2 uv_round;\n", texcoord, texcoord);
				}
				else
				{
					shader_writef(p, "  vec2 uv = %s.xy;\n  vec2 uv_round;\n", texcoord);
				}
				shader_write(p, "  vec2 tsize = vec2(textureSize(tex, 0).xy);\n");
				shader_write(p, "  uv_round = floor(uv * tsize);\n");
				shader_write(p, "  int component = int(uv_round.x) & 3;\n");
				shader_write(p, "  uv_round.x *= 0.25;\n");
				shader_write(p, "  uv_round /= tsize;\n");
				shader_write(p, "  vec4 t = ");
				shader_write_sample(p, "tex", "uv_round");
				shader_write(p, ";\n");
				shader_write(p, "  int index;\n");
				shader_write(p, "  switch (component) {\n");
				shader_write(p, "  case 0: index = int(t.x * 255.99); break;\n");
				shader_write(p, "  case 1: index = int(t.y * 255.99); break;\n");
				shader_write(p, "  case 2: index = int(t.z * 255.99); break;\n");
				shader_write(p, "  case 3: index = int(t.w * 255.99); break;\n");
				shader_write(p, "  }\n");
				shader_write(p, "  t = ");
				shader_write_load(p, "pal", "ivec2(index, 0)", 0);
				shader_write(p, ";\n");
				break;
			}

			shader_write(p, "  vec4 p = v_color0;\n");

			if (texFunc != GE_TEXFUNC_REPLACE)
				shader_write(p, "  t.a = max(t.a, u_texNoAlphaMul.x);\n");

			switch (texFunc)
			{
			case GE_TEXFUNC_MODULATE:
				shader_writef(p, "  vec4 v = p * t%s;\n", secondary);
				break;
			case GE_TEXFUNC_DECAL:
				shader_writef(p, "  vec4 v = vec4(mix(p.rgb, t.rgb, t.a), p.a)%s;\n", secondary);
				break;
			case GE_TEXFUNC_BLEND:
				shader_writef(p, "  vec4 v = vec4(mix(p.rgb, u_texenv.rgb, t.rgb), p.a * t.a)%s;\n", secondary);
				break;
			case GE_TEXFUNC_REPLACE:
				shader_write(p, "  vec4 r = t;\n");
				shader_write(p, "  r.a = mix(r.a, p.a, u_texNoAlphaMul.x);\n");
				shader_writef(p, "  vec4 v = r%s;\n", secondary);
				break;
			case GE_TEXFUNC_ADD:
			case GE_TEXFUNC_UNKNOWN1:
			case GE_TEXFUNC_UNKNOWN2:
			case GE_TEXFUNC_UNKNOWN3:
				shader_writef(p, "  vec4 v = vec4(p.rgb + t.rgb, p.a * t.a)%s;\n", secondary);
				break;
			default:
				/* Doesn't happen */
				shader_writef(p, "  vec4 v = p%s;\n", secondary);
				break;
				break;
			}

			/* This happens before fog is applied. */
			*uniformMask |= DIRTY_TEX_ALPHA_MUL;

			/* We only need a clamp if the color will be further processed directly in the shader.
			 * Otherwise the hardware color conversion will clamp for us (unless we start using FP formats for fake HDR but then we probably don't want the clamp...) */
			if (enableFog || enableColorTest || replaceBlend != REPLACE_BLEND_NO || simulateLogicOpType != LOGICOPTYPE_NORMAL || colorWriteMask || blueToAlpha)
				shader_write(p, "  v.rgb = clamp(v.rgb * u_texNoAlphaMul.y, 0.0, 1.0);\n");
			else
				shader_write(p, "  v.rgb *= u_texNoAlphaMul.y;\n");
		}
		else
		{
			/* No texture mapping */
			shader_writef(p, "  vec4 v = v_color0%s;\n", secondary);
		}

		if (enableFog)
		{
			shader_write(p, "  float fogCoef = clamp(v_fogdepth, 0.0, 1.0);\n");
			shader_write(p, "  v.rgb = mix(u_fogcolor, v.rgb, fogCoef);\n");
		}

		/* Texture access is at half texels [0.5/256, 255.5/256], but colors are normalized [0, 255].
		 * So we have to scale to account for the difference. */
		alphaTestXCoord = "0";
		if (enableFragmentTestCache)
		{
			if (enableColorTest && !colorTestAgainstZero)
			{
				shader_writef(p, "  vec4 vScale256 = v * %f + %f;\n", 255.0 / 256.0, 0.5 / 256.0);
				alphaTestXCoord = "vScale256.a";
			}
			else if (enableAlphaTest && !alphaTestAgainstZero)
			{
				alphaTestXCoord = "v.a * 0.996094 + 0.001953";
			}
		}

		discardStatement = testForceToZero ? "v.a = 0.0;" : "DISCARD;";
		if (enableAlphaTest)
		{
			*fragmentShaderFlags |= FRAGMENT_SHADER_USES_DISCARD;

			if (alphaTestAgainstZero)
			{
				/* When testing against 0 (extremely common), we can avoid some math.
				 * 0.002 is approximately half of 1.0 / 255.0. */
				if (alphaTestFunc == GE_COMP_NOTEQUAL || alphaTestFunc == GE_COMP_GREATER)
				{
					shader_writef(p, "  if (v.a < 0.002) %s\n", discardStatement);
				}
				else if (alphaTestFunc != GE_COMP_NEVER)
				{
					/* Anything else is a test for == 0.  Happens sometimes, actually... */
					shader_writef(p, "  if (v.a > 0.002) %s\n", discardStatement);
				}
				else
				{
					/* NEVER has been logged as used by games, although it makes little sense - statically failing.
					 * Maybe we could discard the drawcall, but it's pretty rare.  Let's just statically discard here. */
					shader_writef(p, "  %s\n", discardStatement);
				}
			}
			else if (enableFragmentTestCache)
			{
				shader_writef(p, "  float aResult = %s(testtex, vec2(%s, 0)).a;\n", compat->texture, alphaTestXCoord);
				shader_writef(p, "  if (aResult < 0.5) %s\n", discardStatement);
			}
			else
			{
				static const char * const alphaTestFuncs[] = { "#", "#", " != ", " == ", " >= ", " > ", " <= ", " < " };
				if (alphaTestFuncs[alphaTestFunc][0] != '#')
				{
					if (compat->bitwiseOps)
					{
						shader_writef(p, "  if ((roundAndScaleTo255i(v.a) & int(u_alphacolormask >> 0x18u)) %s int(u_alphacolorref >> 0x18u)) %s\n", alphaTestFuncs[alphaTestFunc], discardStatement);
					}
					else if (gl_extensions.gpuVendor == GPU_VENDOR_IMGTEC)
					{
						/* Work around bad PVR driver problem where equality check + discard just doesn't work. */
						if (alphaTestFunc != GE_COMP_NOTEQUAL)
							shader_writef(p, "  if (roundTo255thf(v.a) %s u_alphacolorref.a) %s\n", alphaTestFuncs[alphaTestFunc], discardStatement);
					}
					else
					{
						shader_writef(p, "  if (roundAndScaleTo255f(v.a) %s u_alphacolorref.a) %s\n", alphaTestFuncs[alphaTestFunc], discardStatement);
					}
				}
				else
				{
					/* This means NEVER.  See above. */
					shader_writef(p, "  %s\n", discardStatement);
				}
			}
		}

		if (enableColorTest)
		{
			*fragmentShaderFlags |= FRAGMENT_SHADER_USES_DISCARD;

			if (colorTestAgainstZero)
			{
				/* When testing against 0 (common), we can avoid some math.
				 * 0.002 is approximately half of 1.0 / 255.0. */
				if (colorTestFunc == GE_COMP_NOTEQUAL)
				{
					if (compat->shaderLanguage == GLSL_VULKAN)
					{
						/* Old workaround for Adreno driver bug. We could make this the main path actually
						 * since the math is roughly equivalent given the non-negative inputs. */
						shader_writef(p, "  if (v.r + v.g + v.b < 0.002) %s\n", discardStatement);
					}
					else
					{
						shader_writef(p, "  if (v.r < 0.002 && v.g < 0.002 && v.b < 0.002) %s\n", discardStatement);
					}
				}
				else if (colorTestFunc != GE_COMP_NEVER)
				{
					if (compat->shaderLanguage == GLSL_VULKAN)
					{
						/* See the GE_COMP_NOTEQUAL case. */
						shader_writef(p, "  if (v.r + v.g + v.b > 0.002) %s\n", discardStatement);
					}
					else
					{
						/* Anything else is a test for == 0. */
						shader_writef(p, "  if (v.r > 0.002 || v.g > 0.002 || v.b > 0.002) %s\n", discardStatement);
					}
				}
				else
				{
					/* NEVER has been logged as used by games, although it makes little sense - statically failing.
					 * Maybe we could discard the drawcall, but it's pretty rare.  Let's just statically discard here. */
					shader_writef(p, "  %s\n", discardStatement);
				}
			}
			else if (enableFragmentTestCache)
			{
				shader_writef(p, "  float rResult = %s(testtex, vec2(vScale256.r, 0)).r;\n", compat->texture);
				shader_writef(p, "  float gResult = %s(testtex, vec2(vScale256.g, 0)).g;\n", compat->texture);
				shader_writef(p, "  float bResult = %s(testtex, vec2(vScale256.b, 0)).b;\n", compat->texture);
				if (colorTestFunc == GE_COMP_EQUAL)
				{
					/* Equal means all parts must be equal (so discard if any is not.) */
					shader_writef(p, "  if (rResult < 0.5 || gResult < 0.5 || bResult < 0.5) %s\n", discardStatement);
				}
				else
				{
					/* Not equal means any part must be not equal. */
					shader_writef(p, "  if (rResult < 0.5 && gResult < 0.5 && bResult < 0.5) %s\n", discardStatement);
				}
			}
			else
			{
				const char *test;
				static const char * const colorTestFuncs[] = { "#", "#", " != ", " == " };
				test = colorTestFuncs[colorTestFunc];
				if (test[0] != '#')
				{
					/* TODO: Unify these paths better. */
					if (compat->bitwiseOps)
					{
						shader_write(p, "  uint v_uint = roundAndScaleTo8x4(v.rgb);\n");
						shader_write(p, "  uint v_masked = v_uint & u_alphacolormask;\n");
						shader_write(p, "  uint colorTestRef = (u_alphacolorref & u_alphacolormask) & 0xFFFFFFu;\n");
						shader_writef(p, "  if (v_masked %s colorTestRef) %s\n", test, discardStatement);
					}
					else if (gl_extensions.gpuVendor == GPU_VENDOR_IMGTEC)
					{
						shader_writef(p, "  if (roundTo255thv(v.rgb) %s u_alphacolorref.rgb) %s\n", test, discardStatement);
					}
					else
					{
						shader_writef(p, "  if (roundAndScaleTo255v(v.rgb) %s u_alphacolorref.rgb) %s\n", test, discardStatement);
					}
				}
				else
				{
					shader_writef(p, "  %s\n", discardStatement);
				}
			}
		}

		if (replaceBlend == REPLACE_BLEND_2X_SRC)
			shader_write(p, "  v.rgb = v.rgb * 2.0;\n");

		/* In some cases we need to replicate the first half of the blend equation here.
		 * In case of blue-to-alpha, it's since we overwrite alpha with blue before the actual blend equation runs. */
		if (replaceBlend == REPLACE_BLEND_PRE_SRC || replaceBlend == REPLACE_BLEND_PRE_SRC_2X_ALPHA || replaceBlend == REPLACE_BLEND_BLUE_TO_ALPHA)
		{
			const char *srcFactor = "ERROR";

			switch (replaceBlendFuncA)
			{
			case GE_SRCBLEND_DSTCOLOR:
				srcFactor = "ERROR";
				break;
			case GE_SRCBLEND_INVDSTCOLOR:
				srcFactor = "ERROR";
				break;
			case GE_SRCBLEND_SRCALPHA:
				srcFactor = "splat3(v.a)";
				break;
			case GE_SRCBLEND_INVSRCALPHA:
				srcFactor = "splat3(1.0 - v.a)";
				break;
			case GE_SRCBLEND_DSTALPHA:
				srcFactor = "ERROR";
				break;
			case GE_SRCBLEND_INVDSTALPHA:
				srcFactor = "ERROR";
				break;
			case GE_SRCBLEND_DOUBLESRCALPHA:
				srcFactor = "splat3(v.a * 2.0)";
				break;
			case GE_SRCBLEND_DOUBLEINVSRCALPHA:
				srcFactor = "splat3(1.0 - v.a * 2.0)";
				break;
			/* PRE_SRC for REPLACE_BLEND_PRE_SRC_2X_ALPHA means "double the src."
			 * It's close to the same, but clamping can still be an issue. */
			case GE_SRCBLEND_DOUBLEDSTALPHA:
				srcFactor = "splat3(2.0)";
				break;
			case GE_SRCBLEND_DOUBLEINVDSTALPHA:
				srcFactor = "ERROR";
				break;
			case GE_SRCBLEND_FIXA:
				srcFactor = "u_blendFixA";
				break;
			default:
				srcFactor = "u_blendFixA";
				break;
			}

			if (!strcmp(srcFactor, "ERROR"))
				return "Bad replaceblend src factor";

			shader_writef(p, "  v.rgb = v.rgb * %s;\n", srcFactor);
		}

		if (replaceBlend == REPLACE_BLEND_READ_FRAMEBUFFER)
		{
			const char *srcFactor = NULL;
			const char *dstFactor = NULL;

			switch (replaceBlendFuncA)
			{
			case GE_SRCBLEND_DSTCOLOR:
				srcFactor = "destColor.rgb";
				break;
			case GE_SRCBLEND_INVDSTCOLOR:
				srcFactor = "(splat3(1.0) - destColor.rgb)";
				break;
			case GE_SRCBLEND_SRCALPHA:
				srcFactor = "v.aaa";
				break;
			case GE_SRCBLEND_INVSRCALPHA:
				srcFactor = "splat3(1.0 - v.a)";
				break;
			case GE_SRCBLEND_DSTALPHA:
				srcFactor = "destColor.aaa";
				break;
			case GE_SRCBLEND_INVDSTALPHA:
				srcFactor = "(splat3(1.0) - destColor.aaa)";
				break;
			case GE_SRCBLEND_DOUBLESRCALPHA:
				srcFactor = "v.aaa * 2.0";
				break;
			case GE_SRCBLEND_DOUBLEINVSRCALPHA:
				srcFactor = "(splat3(1.0) - v.aaa * 2.0)";
				break;
			case GE_SRCBLEND_DOUBLEDSTALPHA:
				srcFactor = "destColor.aaa * 2.0";
				break;
			case GE_SRCBLEND_DOUBLEINVDSTALPHA:
				srcFactor = "(splat3(1.0) - destColor.aaa * 2.0)";
				break;
			case GE_SRCBLEND_FIXA:
				srcFactor = "u_blendFixA";
				break;
			default:
				srcFactor = "u_blendFixA";
				break;
			}
			switch (replaceBlendFuncB)
			{
			case GE_DSTBLEND_SRCCOLOR:
				dstFactor = "v.rgb";
				break;
			case GE_DSTBLEND_INVSRCCOLOR:
				dstFactor = "(splat3(1.0) - v.rgb)";
				break;
			case GE_DSTBLEND_SRCALPHA:
				dstFactor = "v.aaa";
				break;
			case GE_DSTBLEND_INVSRCALPHA:
				dstFactor = "(splat3(1.0) - v.aaa)";
				break;
			case GE_DSTBLEND_DSTALPHA:
				dstFactor = "destColor.aaa";
				break;
			case GE_DSTBLEND_INVDSTALPHA:
				dstFactor = "(splat3(1.0) - destColor.aaa)";
				break;
			case GE_DSTBLEND_DOUBLESRCALPHA:
				dstFactor = "v.aaa * 2.0";
				break;
			case GE_DSTBLEND_DOUBLEINVSRCALPHA:
				dstFactor = "(splat3(1.0) - v.aaa * 2.0)";
				break;
			case GE_DSTBLEND_DOUBLEDSTALPHA:
				dstFactor = "destColor.aaa * 2.0";
				break;
			case GE_DSTBLEND_DOUBLEINVDSTALPHA:
				dstFactor = "(splat3(1.0) - destColor.aaa * 2.0)";
				break;
			case GE_DSTBLEND_FIXB:
				dstFactor = "u_blendFixB";
				break;
			default:
				dstFactor = "u_blendFixB";
				break;
			}

			switch (replaceBlendEq)
			{
			case GE_BLENDMODE_MUL_AND_ADD:
				shader_writef(p, "  v.rgb = v.rgb * %s + destColor.rgb * %s;\n", srcFactor, dstFactor);
				break;
			case GE_BLENDMODE_MUL_AND_SUBTRACT:
				shader_writef(p, "  v.rgb = v.rgb * %s - destColor.rgb * %s;\n", srcFactor, dstFactor);
				break;
			case GE_BLENDMODE_MUL_AND_SUBTRACT_REVERSE:
				shader_writef(p, "  v.rgb = destColor.rgb * %s - v.rgb * %s;\n", dstFactor, srcFactor);
				break;
			case GE_BLENDMODE_MIN:
				shader_write(p, "  v.rgb = min(v.rgb, destColor.rgb);\n");
				break;
			case GE_BLENDMODE_MAX:
				shader_write(p, "  v.rgb = max(v.rgb, destColor.rgb);\n");
				break;
			case GE_BLENDMODE_ABSDIFF:
				shader_write(p, "  v.rgb = abs(v.rgb - destColor.rgb);\n");
				break;
			default:
				return "Bad replace blend eq";
			}
		}

		if (replaceBlend == REPLACE_BLEND_2X_ALPHA || replaceBlend == REPLACE_BLEND_PRE_SRC_2X_ALPHA)
			shader_write(p, "  v.a *= 2.0;\n");
	}

	replacedAlpha = "0.0";
	if (stencilToAlpha != REPLACE_ALPHA_NO)
	{
		switch (replaceAlphaWithStencilType)
		{
		case STENCIL_VALUE_UNIFORM:
			replacedAlpha = "u_stencilReplaceValue";
			break;

		case STENCIL_VALUE_ZERO:
			replacedAlpha = "0.0";
			break;

		case STENCIL_VALUE_ONE:
		case STENCIL_VALUE_INVERT:
			/* In invert, we subtract by one, but we want to output one here. */
			replacedAlpha = "1.0";
			break;

		case STENCIL_VALUE_INCR_4BIT:
		case STENCIL_VALUE_DECR_4BIT:
			/* We're adding/subtracting, just by the smallest value in 4-bit.
			 * We have to set the blend mode to match elsewhere. */
			replacedAlpha = "0.066667"; /* 1 / 15 */
			break;

		case STENCIL_VALUE_INCR_8BIT:
		case STENCIL_VALUE_DECR_8BIT:
			/* We're adding/subtracting, just by the smallest value in 8-bit.
			 * We have to set the blend mode to match elsewhere. */
			replacedAlpha = "0.003922"; /* 1 / 255 */
			break;

		case STENCIL_VALUE_KEEP:
			/* Do nothing. We'll mask out the alpha using color mask (could also be done with a blend mode). */
			break;
		}
	}

	switch (stencilToAlpha)
	{
	case REPLACE_ALPHA_DUALSOURCE:
		shader_writef(p, "  %s = vec4(v.rgb, %s);\n", compat->fragColor0, replacedAlpha);
		shader_writef(p, "  %s = vec4(0.0, 0.0, 0.0, v.a);\n", compat->fragColor1);
		break;

	case REPLACE_ALPHA_YES:
		shader_writef(p, "  %s = vec4(v.rgb, %s);\n", compat->fragColor0, replacedAlpha);
		break;

	case REPLACE_ALPHA_NO:
		shader_writef(p, "  %s = v;\n", compat->fragColor0);
		break;

	default:
		return "Bad stencil-to-alpha type, corrupt ID?";
	}

	switch (simulateLogicOpType)
	{
	case LOGICOPTYPE_ONE:
		shader_writef(p, "  %s.rgb = splat3(1.0);\n", compat->fragColor0);
		break;
	case LOGICOPTYPE_INVERT:
		shader_writef(p, "  %s.rgb = splat3(1.0) - %s.rgb;\n", compat->fragColor0, compat->fragColor0);
		break;
	case LOGICOPTYPE_NORMAL:
		break;

	default:
		return "Bad logic op type, corrupt ID?";
	}

	/* Final color computed - apply logic ops and bitwise color write mask, through shader blending, if specified. */
	if (colorWriteMask || replaceLogicOp)
	{
		shader_writef(p, "  highp uint v32 = packUnorm4x8%s(%s);\n", packSuffix, compat->fragColor0);
		shader_writef(p, "  highp uint d32 = packUnorm4x8%s(destColor);\n", packSuffix);

		/* v32 is both the "s" to the logical operation, and the value that we'll merge to the destination with masking later.
		 * d32 is the "d" to the logical operation.
		 * NOTE: Alpha of v32 needs to be preserved. Same equations as in the software renderer. */
		switch (replaceLogicOpType)
		{
		case GE_LOGIC_CLEAR:
			shader_write(p, "  v32 &= 0xFF000000u;\n");
			break;
		case GE_LOGIC_AND:
			shader_write(p, "  v32 = v32 & (d32 | 0xFF000000u);\n");
			break;
		case GE_LOGIC_AND_REVERSE:
			shader_write(p, "  v32 = v32 & (~d32 | 0xFF000000u);\n");
			break;
		case GE_LOGIC_COPY:
			break; /* source to dest, do nothing. Will be set to this, if not used. */
		case GE_LOGIC_AND_INVERTED:
			shader_write(p, "  v32 = (~v32 & (d32 & 0x00FFFFFFu)) | (v32 & 0xFF000000u);\n");
			break;
		case GE_LOGIC_NOOP:
			shader_write(p, "  v32 = (d32 & 0x00FFFFFFu) | (v32 & 0xFF000000u);\n");
			break;
		case GE_LOGIC_XOR:
			shader_write(p, "  v32 = v32 ^ (d32 & 0x00FFFFFFu);\n");
			break;
		case GE_LOGIC_OR:
			shader_write(p, "  v32 = v32 | (d32 & 0x00FFFFFFu);\n");
			break;
		case GE_LOGIC_NOR:
			shader_write(p, "  v32 = (~(v32 | d32) & 0x00FFFFFFu) | (v32 & 0xFF000000u);\n");
			break;
		case GE_LOGIC_EQUIV:
			shader_write(p, "  v32 = (~(v32 ^ d32) & 0x00FFFFFFu) | (v32 & 0xFF000000u);\n");
			break;
		case GE_LOGIC_INVERTED:
			shader_write(p, "  v32 = (~d32 & 0x00FFFFFFu) | (v32 & 0xFF000000u);\n");
			break;
		case GE_LOGIC_OR_REVERSE:
			shader_write(p, "  v32 = v32 | (~d32 & 0x00FFFFFFu);\n");
			break;
		case GE_LOGIC_COPY_INVERTED:
			shader_write(p, "  v32 = (~v32 & 0x00FFFFFFu) | (v32 & 0xFF000000u);\n");
			break;
		case GE_LOGIC_OR_INVERTED:
			shader_write(p, "  v32 = ((~v32 | d32) & 0x00FFFFFFu) | (v32 & 0xFF000000u);\n");
			break;
		case GE_LOGIC_NAND:
			shader_write(p, "  v32 = (~(v32 & d32) & 0x00FFFFFFu) | (v32 & 0xFF000000u);\n");
			break;
		case GE_LOGIC_SET:
			shader_write(p, "  v32 |= 0x00FFFFFFu;\n");
			break;
		}

		/* Note that the mask has already been flipped to the PC way - 1 means write. */
		if (colorWriteMask)
		{
			if (stencilToAlpha != REPLACE_ALPHA_NO)
				shader_write(p, "  v32 = (v32 & u_colorWriteMask) | (d32 & ~u_colorWriteMask);\n");
			else
				shader_write(p, "  v32 = (v32 & u_colorWriteMask & 0x00FFFFFFu) | (d32 & (~u_colorWriteMask | 0xFF000000u));\n");
		}
		shader_writef(p, "  %s = unpackUnorm4x8%s(v32);\n", compat->fragColor0, packSuffix);
	}

	if (blueToAlpha)
		shader_writef(p, "  %s = vec4(0.0, 0.0, 0.0, %s.z);  // blue to alpha\n", compat->fragColor0, compat->fragColor0);

	if (fsDepthClamp || fsMinmaxDiscard)
		shader_write(p, "  highp float projZ = v_zw.x / v_zw.y;\n");

	if (fsMinmaxDiscard)
	{
		/* See the vertex shader generator for the explanation for this - and don't forget to update both
		 * places if you change this. */
		shader_write(p, "  float clipZNear = floor(projZ * 0.5 + 0.5) * 2.0;\n");
		shader_write(p, "  float clipZFar = floor(projZ * 0.5) * 2.0;\n");
		shader_write(p, "  if (u_minZmaxZ.x > 0.0 && clipZNear < u_minZmaxZ.x) DISCARD;\n");
		shader_write(p, "  if (u_minZmaxZ.y < 65535.0 && clipZFar > u_minZmaxZ.y) DISCARD;\n");
	}

	if (writeDepth)
	{
		if (gstate_c_use(GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT))
			if (fsDepthClamp)
				shader_write(p, "  gl_FragDepth = clamp(floor(projZ), 0.0, 65535.0) / 65535.0;\n");
			else
				shader_write(p, "  gl_FragDepth = floor(gl_FragCoord.z * 65535.0) / 65535.0;\n");
		else if (fsDepthClamp)
			shader_write(p, "  gl_FragDepth = clamp(projZ, 0.0, 65535.0) / 65535.0;\n");
	}
	else if (useDiscardStencilBugWorkaround)
	{
		/* Adreno and some Mali drivers apply early frag tests even with discard in the shader,
		 * when only stencil is used. The exact situation seems to vary by driver.
		 * Writing depth prevents the bug for both vendors, even with depth_unchanged specified.
		 * This doesn't make a ton of sense, but empirically does work. */
		shader_write(p, "  gl_FragDepth = gl_FragCoord.z;\n");
	}

	if (compat->shaderLanguage == HLSL_D3D11)
	{
		if (writeDepth)
			shader_write(p, "  outfragment.depth = gl_FragDepth;\n");
		shader_write(p, "  return outfragment;\n");
	}

	shader_write(p, "}\n");
	if (specialized)
	{
		bool terriblePrecision = (gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_TERRIBLE) != 0;
		bool clampDisabled = terriblePrecision && (shader_id_bit(id, FS_BIT_DO_TEXTURE_PROJ) || !shader_id_bit(id, FS_BIT_CLAMP_S) || !shader_id_bit(id, FS_BIT_CLAMP_T));
		uint32_t features = needShaderTexClamp && !clampDisabled ? 1 : 0;
		int textureKind = 0;
		bool palette;

		if (gl_extensions.bugs & BUG_PVR_SHADER_PRECISION_BAD)
			features |= 2;
		if (gstate_c_use(GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT))
			features |= 4;
		if (doTexture && !isModeClear)
			textureKind = texture3D ? 2 : (arrayTexture ? 3 : 1);
		palette = textureKind != 0 && shaderDepalMode != SHADER_DEPAL_OFF;
		shader_writer_init(p, buffer, compat, SHADER_STAGE_FRAGMENT, extensions, numExtensions, flags);
		WriteGameVulkanFragmentShader(p, textureKind, palette, readFramebufferTex,
			doFlatShading, useStereo, stencilToAlpha == REPLACE_ALPHA_DUALSOURCE,
			writeDepth ? 1 : (useDiscardStencilBugWorkaround ? 2 : 0),
			(uint32_t)id, (uint32_t)(id >> 32), features);
	}
	return NULL;
}
