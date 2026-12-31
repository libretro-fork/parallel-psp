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

#include <retro_posix_source.h>

#include "Common/GPU/GPUBugs.h"
#include "GPU/Common/Draw2DShaders.h"

static const InputDef inputs[2] = {
	{ "vec2", "a_position", SEM_POSITION },
	{ "vec2", "a_texcoord0", SEM_TEXCOORD0 },
};

static const VaryingDef varyings[1] = {
	{ "vec2", "v_texcoord", SEM_TEXCOORD0, 0, "highp" },
};

static const SamplerDef samplers[1] = {
	{ 0, "tex", true },
};

static const SamplerDef flatSamplers[1] = {
	{ 0, "tex", false },
};

const UniformDef g_draw2Duniforms[DRAW2D_UNIFORMS] = {
	{ "vec2", "texSize", 0 },
	{ "float", "scaleFactor", 1 },
	{ "vec4", "u_channel", 2 },
	{ "vec4", "u_values", 3 },
};

static const UniformDef depthUniforms[2] = {
	{ "vec4", "u_depthShift", 0 },
	{ "vec4", "u_depthTo8", 1 },
};

static const UniformDef stencilUniforms[1] = {
	{ "float", "stencilValue", 0 },
};

static void set_info(Draw2DPipelineInfo *info, const char *tag, RasterChannel readChannel, RasterChannel writeChannel)
{
	info->tag = tag;
	info->readChannel = readChannel;
	info->writeChannel = writeChannel;
	info->samplers = samplers;
	info->numSamplers = 1;
}

void GenerateDraw2DCopyColorFs(shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "copy");
	}
	else
	{
		shader_write_samplers(writer, samplers, 1);
		shader_write_begin_fs(writer, NULL, 0, varyings, 1);
		shader_write(writer, "  vec4 outColor = ");
		shader_write_sample(writer, "tex", "v_texcoord.xy");
		shader_write(writer, ";\n");
		shader_write_end_fs(writer, "outColor");
	}

	set_info(info, "draw2d_copy_color", RASTER_COLOR, RASTER_COLOR);
}

void GenerateDraw2DCopyColorRect2LinFs(shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "rect_to_line");
	}
	else
	{
		shader_write_samplers(writer, samplers, 1);
		shader_write_begin_fs(writer, g_draw2Duniforms, 2, varyings, 1);
		shader_write(writer, "  vec2 tSize = texSize / scaleFactor;\n");
		shader_write(writer, "  vec2 pixels = v_texcoord * tSize;\n");
		shader_write(writer, "  float u = mod(pixels.x, tSize.x);\n");
		shader_write(writer, "  float v = floor(pixels.x / tSize.x);\n");
		shader_write(writer, "  vec4 outColor = ");
		shader_write_sample(writer, "tex", "vec2(u, v) / tSize");
		shader_write(writer, ";\n");
		shader_write_end_fs(writer, "outColor");
	}

	set_info(info, "draw2d_copy_color_rect2lin", RASTER_COLOR, RASTER_COLOR);
}

void GenerateDraw2DCopyDepthFs(shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "copy_depth");
	}
	else
	{
		writer->flags |= SHADER_WRITER_FS_WRITE_DEPTH;
		shader_write_samplers(writer, samplers, 1);
		shader_write_begin_fs(writer, NULL, 0, varyings, 1);
		shader_write(writer, "  vec4 outColor = vec4(0.0, 0.0, 0.0, 0.0);\n");
		shader_write(writer, "  gl_FragDepth = ");
		shader_write_sample(writer, "tex", "v_texcoord.xy");
		shader_write(writer, ".x;\n");
		shader_write_end_fs(writer, "outColor");
	}

	set_info(info, "draw2d_copy_depth", RASTER_DEPTH, RASTER_DEPTH);
}

void GenerateDraw2DEncodeDepthFs(shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "copy_depth");
	}
	else
	{
		writer->flags |= SHADER_WRITER_FS_WRITE_DEPTH;
		shader_write_highp_float(writer);
		shader_write_samplers(writer, samplers, 1);
		shader_write_begin_fs(writer, g_draw2Duniforms, 2, varyings, 1);
		shader_write(writer, "  vec4 outColor = vec4(0.0, 0.0, 0.0, 0.0);\n");
		shader_write(writer, "  float depthValue = ");
		shader_write_sample(writer, "tex", "v_texcoord.xy");
		shader_write(writer, ".x;\n");
		shader_write(writer, "  gl_FragDepth = depthValue;\n");
		shader_write_end_fs(writer, "outColor");
	}

	set_info(info, "draw2d_copy_r16_to_depth", RASTER_COLOR, RASTER_DEPTH);
}

void GenerateDraw2D565ToDepthFs(shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "565_to_depth");
	}
	else
	{
		writer->flags |= SHADER_WRITER_FS_WRITE_DEPTH;
		shader_write_highp_float(writer);
		shader_write_samplers(writer, samplers, 1);
		shader_write_begin_fs(writer, g_draw2Duniforms, 2, varyings, 1);
		shader_write(writer, "  vec4 outColor = vec4(0.0, 0.0, 0.0, 0.0);\n");
		/* Unlike when just copying a depth buffer, here we're generating new depth values so we'll
		 * have to apply the scaling. */
		shader_write(writer, "  vec3 rgb = ");
		shader_write_sample(writer, "tex", "v_texcoord.xy");
		shader_write(writer, ".xyz;\n");
		shader_write(writer, "  float depthValue = ((floor(rgb.x * 31.99) + floor(rgb.y * 63.99) * 32.0 + floor(rgb.z * 31.99) * 2048.0)); \n");
		shader_write(writer, "  gl_FragDepth = depthValue / 65535.0;\n");
		shader_write_end_fs(writer, "outColor");
	}

	set_info(info, "draw2d_565_to_depth", RASTER_COLOR, RASTER_DEPTH);
}

void GenerateDraw2D565ToDepthDeswizzleFs(shader_writer_t *writer, Draw2DPipelineInfo *info)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "565_to_depth_deswizzle");
	}
	else
	{
		writer->flags |= SHADER_WRITER_FS_WRITE_DEPTH;
		shader_write_highp_float(writer);
		shader_write_samplers(writer, samplers, 1);
		shader_write_begin_fs(writer, g_draw2Duniforms, 2, varyings, 1);
		shader_write(writer, "  vec4 outColor = vec4(0.0, 0.0, 0.0, 0.0);\n");
		shader_write(writer, "  vec2 tsize = texSize;\n");
		shader_write(writer, "  vec2 coord = v_texcoord * tsize;\n");
		shader_write(writer, "  float strip = 4.0 * scaleFactor;\n");
		shader_write(writer, "  float in_strip = mod(coord.y, strip);\n");
		shader_write(writer, "  coord.y = coord.y - in_strip + strip - in_strip;\n");
		shader_write(writer, "  coord /= tsize;\n");
		shader_write(writer, "  highp vec3 rgb = ");
		shader_write_sample(writer, "tex", "coord");
		shader_write(writer, ".xyz;\n");
		shader_write(writer, "  highp float depthValue = floor(rgb.x * 31.99) + floor(rgb.y * 63.99) * 32.0 + floor(rgb.z * 31.99) * 2048.0; \n");
		shader_write(writer, "  gl_FragDepth = depthValue / 65535.0;\n");
		shader_write_end_fs(writer, "outColor");
	}

	set_info(info, "draw2d_565_to_depth_deswizzle", RASTER_COLOR, RASTER_DEPTH);
}

void GenerateDraw2DVS(shader_writer_t *writer)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "quad");
		return;
	}
	shader_write_begin_vs(writer, inputs, 2, NULL, 0, varyings, 1);

	shader_write(writer, "  v_texcoord = a_texcoord0;\n"); /* yes, this should be right. Should be 2.0 in the far corners. */
	shader_write(writer, "  gl_Position = vec4(a_position, 0.0, 1.0);\n");

	shader_write_end_vs(writer, varyings, 1);
}

void GenerateDepthDownloadFs(shader_writer_t *writer)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "depth_encode");
		return;
	}
	shader_write_samplers(writer, flatSamplers, 1);
	shader_write_begin_fs(writer, depthUniforms, 2, varyings, 1);
	shader_write(writer, "  float depth = ");
	shader_write_sample(writer, "tex", "v_texcoord");
	shader_write(writer, ".r;\n");
	/* At this point, clamped maps [0, 1] to [0, 65535]. */
	shader_write(writer, "  float clamped = clamp(depth, 0.0, 1.0);\n");
	shader_write(writer, "  vec4 enc = u_depthShift * clamped;\n");
	shader_write(writer, "  enc = floor(mod(enc, 256.0)) * u_depthTo8;\n");
	shader_write(writer, "  vec4 outColor = enc.yzww;\n"); /* Let's ignore the bits outside 16 bit precision. */
	shader_write_end_fs(writer, "outColor");
}

void GenerateDepthDownloadVs(shader_writer_t *writer)
{
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "screen");
		return;
	}
	shader_write_begin_vs(writer, inputs, 1, NULL, 0, varyings, 1);
	shader_write(writer, "v_texcoord = a_position * 2.0;\n");
	shader_write(writer, "gl_Position = vec4(v_texcoord * 2.0 - vec2(1.0, 1.0), 0.0, 1.0);");
	shader_write_end_vs(writer, varyings, 1);
}

void GenerateStencilFs(char *buffer, const ShaderLanguageDesc *lang, uint32_t bugs, bool useExport)
{
	shader_writer_t w;
	shader_writer_t *writer;
	static const char * const extension = "#extension GL_ARB_shader_stencil_export : require";
	writer = &w;

	shader_writer_init(writer, buffer, lang, SHADER_STAGE_FRAGMENT, &extension, useExport ? 1 : 0, 0);
	if (lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "stencil");
		return;
	}
	shader_write_highp_float(writer);
	shader_write_samplers(writer, flatSamplers, 1);

	if ((bugs & GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_MALI) || (bugs & GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_ADRENO))
		shader_write(writer, "layout (depth_unchanged) out float gl_FragDepth;\n");

	shader_write(writer, "float roundAndScaleTo255f(in float x) { return floor(x * 255.99); }\n");

	shader_write_begin_fs(writer, stencilUniforms, 1, varyings, 1);

	shader_write(writer, "  vec4 index = ");
	shader_write_sample(writer, "tex", "v_texcoord.xy");
	shader_write(writer, ";\n");
	shader_write(writer, "  vec4 outColor = index.aaaa;\n"); /* Only care about a. */
	if (useExport)
	{
		shader_write(writer, "  gl_FragStencilRefARB = int(roundAndScaleTo255f(index.a));\n");
	}
	else
	{
		shader_write(writer, "  float shifted = roundAndScaleTo255f(index.a) / roundAndScaleTo255f(stencilValue);\n");
		/* Bitwise operations on floats, ugh. */
		shader_write(writer, "  if (mod(floor(shifted), 2.0) < 0.99) DISCARD;\n");
	}

	if ((bugs & GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_MALI) || (bugs & GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_ADRENO))
		shader_write(writer, "  gl_FragDepth = gl_FragCoord.z;\n");

	shader_write_end_fs(writer, "outColor");
}

/* This can probably be shared with some other shaders, like reinterpret or the future depth upload. */
void GenerateStencilVs(char *buffer, const ShaderLanguageDesc *lang)
{
	shader_writer_t w;
	shader_writer_t *writer = &w;

	shader_writer_init(writer, buffer, lang, SHADER_STAGE_VERTEX, NULL, 0, 0);
	if (lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, "screen");
		return;
	}

	shader_write_begin_vs(writer, inputs, lang->vertexIndex ? 0 : 1, NULL, 0, varyings, 1);

	if (lang->vertexIndex)
	{
		shader_write(writer, "  float x = float((gl_VertexIndex & 1) << 1);\n");
		shader_write(writer, "  float y = float(gl_VertexIndex & 2);\n");
		shader_write(writer, "  v_texcoord = vec2(x, y);\n");
	}
	else
	{
		shader_write(writer, "  v_texcoord = a_position * 2.0;\n"); /* yes, this should be right. Should be 2.0 in the far corners. */
	}
	shader_write(writer, "  gl_Position = vec4(v_texcoord * 2.0 - vec2(1.0, 1.0), 0.0, 1.0);\n");

	shader_write_end_vs(writer, varyings, 1);
}

/* Requires full size integer math. It would be possible to make a floating point-only version with lots of
 * modulo and stuff, might do it one day. */
void GenerateReinterpretFragmentShader(shader_writer_t *writer, GEBufferFormat from, GEBufferFormat to, Draw2DPipelineInfo *info)
{
	set_info(info, "reinterpret", RASTER_COLOR, RASTER_COLOR);

	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_writef(writer, "reinterpret %d %d", (int)from, (int)to);
		return;
	}

	shader_write_highp_float(writer);
	shader_write_samplers(writer, samplers, 1);

	if (writer->lang->bitwiseOps)
	{
		switch (from)
		{
		case GE_FORMAT_4444:
			shader_write(writer, "uint packColor(vec4 val) {\n");
			shader_write(writer, "  return uint(val.r * 15.99) | (uint(val.g * 15.99) << 0x4u) | (uint(val.b * 15.99) << 0x8u) | (uint(val.a * 15.99) << 0xCu);\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_5551:
			shader_write(writer, "uint packColor(vec4 val) {\n");
			shader_write(writer, "  uint color = uint(val.r * 31.99) | (uint(val.g * 31.99) << 0x5u) | (uint(val.b * 31.99) << 0xAu);\n");
			shader_write(writer, "  if (val.a >= 0.5) color |= 0x8000U;\n");
			shader_write(writer, "  return color;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_565:
			shader_write(writer, "uint packColor(vec4 val) {\n");
			shader_write(writer, "  return uint(val.r * 31.99) | (uint(val.g * 63.99) << 0x5u) | (uint(val.b * 31.99) << 0xBu);\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_8888:
			shader_write(writer, "uint packColor(vec2 val) {\n");
			shader_write(writer, "  return uint(val.r * 255.99) | (uint(val.g * 255.99) << 8u);\n");
			shader_write(writer, "}\n");
			break;
		default:
			break;
		}
	}
	else
	{
		/* Floating point can comfortably represent integers up to 16 million, we only need 65536 since these textures are 16-bit. */
		switch (from)
		{
		case GE_FORMAT_4444:
			shader_write(writer, "float packColor(vec4 val) {\n");
			shader_write(writer, "  return (floor(val.r * 15.99) + floor(val.g * 15.99) * 16.0) + (floor(val.b * 15.99) * 256.0 + floor(val.a * 15.99) * 4096.0);\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_5551:
			shader_write(writer, "float packColor(vec4 val) {\n");
			shader_write(writer, "  float color = floor(val.r * 31.99) + floor(val.g * 31.99) * 32.0 + floor(val.b * 31.99) * 1024.0;\n");
			shader_write(writer, "  if (val.a >= 0.5) color += 32768.0;\n");
			shader_write(writer, "  return color;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_565:
			shader_write(writer, "float packColor(vec4 val) {\n");
			shader_write(writer, "  return floor(val.r * 31.99) + floor(val.g * 63.99) * 32.0 + floor(val.b * 31.99) * 2048.0;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_8888:
			shader_write(writer, "float packColor(vec2 val) {\n");
			shader_write(writer, "  return floor(val.r * 255.99) + floor(val.g * 255.99) * 256.0;\n");
			shader_write(writer, "}\n");
			break;
		default:
			break;
		}
	}

	if (writer->lang->bitwiseOps)
	{
		switch (to)
		{
		case GE_FORMAT_4444:
			shader_write(writer, "vec4 unpackColor(uint color) {\n");
			shader_write(writer, "  vec4 outColor = vec4(float(color & 0xFu), float((color >> 0x4u) & 0xFu), float((color >> 0x8u) & 0xFu), float((color >> 0xCu) & 0xFu));\n");
			shader_write(writer, "  outColor *= 1.0 / 15.0;\n");
			shader_write(writer, "  return outColor;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_5551:
			shader_write(writer, "vec4 unpackColor(uint color) {\n");
			shader_write(writer, "  vec4 outColor = vec4(float(color & 0x1Fu), float((color >> 0x5u) & 0x1Fu), float((color >> 0xAu) & 0x1Fu), 0.0);\n");
			shader_write(writer, "  outColor.rgb *= 1.0 / 31.0;\n");
			shader_write(writer, "  outColor.a = float(color >> 0xFu);\n");
			shader_write(writer, "  return outColor;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_565:
			shader_write(writer, "vec4 unpackColor(uint color) {\n");
			shader_write(writer, "  vec4 outColor = vec4(float(color & 0x1Fu), float((color >> 0x5u) & 0x3Fu), float((color >> 0xBu) & 0x1Fu), 1.0);\n");
			shader_write(writer, "  outColor.rb *= 1.0 / 31.0;\n");
			shader_write(writer, "  outColor.g *= 1.0 / 63.0;\n");
			shader_write(writer, "  return outColor;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_8888:
			shader_write(writer, "vec4 unpackColor(uint colorLeft, uint colorRight) {\n");
			shader_write(writer, "  vec4 outColor = vec4(float(colorLeft & 0xFFu),  float((colorLeft >> 0x8u)  & 0xFFu),\n");
			shader_write(writer, "                       float(colorRight & 0xFFu), float((colorRight >> 0x8u) & 0xFFu));\n");
			shader_write(writer, "  outColor *= 1.0 / 255.0;\n");
			shader_write(writer, "  return outColor;\n");
			shader_write(writer, "}\n");
			break;
		default:
			break;
		}
	}
	else
	{
		switch (to)
		{
		case GE_FORMAT_4444:
			shader_write(writer, "vec4 unpackColor(float color) {\n");
			shader_write(writer, "  vec4 outColor = vec4(mod(floor(color), 16.0), mod(floor(color / 16.0), 16.0),");
			shader_write(writer, "                       mod(floor(color / 256.0), 16.0), mod(floor(color / 4096.0), 16.0)); \n");
			shader_write(writer, "  outColor *= 1.0 / 15.0;\n");
			shader_write(writer, "  return outColor;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_5551:
			shader_write(writer, "vec4 unpackColor(float color) {\n");
			shader_write(writer, "  vec4 outColor = vec4(mod(floor(color), 32.0), mod(floor(color / 32.0), 32.0), mod(floor(color / 1024.0), 32.0), 0.0);\n");
			shader_write(writer, "  outColor.rgb *= 1.0 / 31.0;\n");
			shader_write(writer, "  outColor.a = floor(color / 32768.0);\n");
			shader_write(writer, "  return outColor;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_565:
			shader_write(writer, "vec4 unpackColor(float color) {\n");
			shader_write(writer, "  vec4 outColor = vec4(mod(floor(color), 32.0), mod(floor(color / 32.0), 64.0), mod(floor(color / 2048.0), 32.0), 0.0);\n");
			shader_write(writer, "  outColor.rb *= 1.0 / 31.0;\n");
			shader_write(writer, "  outColor.g *= 1.0 / 63.0;\n");
			shader_write(writer, "  outColor.a = 1.0;\n");
			shader_write(writer, "  return outColor;\n");
			shader_write(writer, "}\n");
			break;
		case GE_FORMAT_8888:
			shader_write(writer, "vec4 unpackColor(float colorLeft, float colorRight) {\n");
			shader_write(writer, "  vec4 outColor = vec4(mod(floor(colorLeft), 256.0), mod(floor(colorLeft / 256.0), 256.0),\n");
			shader_write(writer, "                       mod(floor(colorRight), 256.0), mod(floor(colorRight / 256.0), 256.0));\n");
			shader_write(writer, "  outColor *= 1.0 / 255.0;\n");
			shader_write(writer, "  return outColor;\n");
			shader_write(writer, "}\n");
			break;
		default:
			break;
		}
	}

	shader_write_begin_fs(writer, g_draw2Duniforms, 2, varyings, 1);

	if (IsBufferFormat16Bit(from) && IsBufferFormat16Bit(to))
	{
		shader_write(writer, "  vec4 val = ");
		shader_write_sample(writer, "tex", "v_texcoord.xy");
		shader_write(writer, ";\n");
		shader_write(writer, "  vec4 outColor = unpackColor(packColor(val));\n");
	}
	else if (IsBufferFormat16Bit(from) && !IsBufferFormat16Bit(to))
	{
		/* 16-to-32-bit (two pixels, draw size is halved) */

		shader_write(writer, "  vec4 valLeft = ");
		shader_write_sample(writer, "tex", "v_texcoord.xy + vec2(-0.25 / texSize.x, 0.0)");
		shader_write(writer, ";\n");
		shader_write(writer, "  vec4 valRight = ");
		shader_write_sample(writer, "tex", "v_texcoord.xy + vec2(0.25 / texSize.x, 0.0)");
		shader_write(writer, ";\n");
		shader_write(writer, "  vec4 outColor = unpackColor(packColor(valLeft), packColor(valRight));\n");
	}
	else if (!IsBufferFormat16Bit(from) && IsBufferFormat16Bit(to))
	{
		/* 32-to-16-bit (half of the pixel, draw size is doubled). */

		shader_write(writer, "  vec4 val = ");
		shader_write_sample(writer, "tex", "v_texcoord.xy");
		shader_write(writer, ";\n");
		shader_write(writer, "  float u = mod(floor(v_texcoord.x * texSize.x * 2.0), 2.0);\n");
		shader_write(writer, "  vec4 outColor = unpackColor(u == 0.0 ? packColor(val.rg) : packColor(val.ba));\n");
	}

	shader_write_end_fs(writer, "outColor");
}
