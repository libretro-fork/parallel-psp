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

#include <math.h>
#include <string.h>
#include <retro_miscellaneous.h>

#include "Common/GPU/ShaderWriter.h"
#include "Common/LogOnce.h"
#include "GPU/Common/DepalettizeShaderCommon.h"
#include "GPU/Common/Draw2DShaders.h"

#define PALETTE_WIDTH 512.0f

static const SamplerDef samplers[2] = {
	{ 0, "tex", true },
	{ 1, "pal", false },
};

static const VaryingDef varyings[1] = {
	{ "vec2", "v_texcoord", SEM_TEXCOORD0, 0, "highp" },
};

static double six_places(double value)
{
	/* What the games were looked at with: these were constants of six decimals in the shaders. */
	return floor(value * 1000000.0 + 0.5) / 1000000.0;
}

/* For a palette that is looked up without whole numbers */
static DepalShader choose_float(const DepalConfig *config, bool d3d9, DepalUniforms *uniforms)
{
	/* The index is a channel of the color times the scale, of which modulus (if there is one) is the end. */
	char channel = 'r';
	float scale = 1.0f;
	int modulus = 0;
	bool upperByte5551 = false;
	const int shift = config->shift;
	const int mask = config->mask;
	float index_multiplier;
	bool formatOK;
	double by, factor, offset;

	index_multiplier = 1.0f;
	/* pixelformat is the format of the texture we are sampling. */
	formatOK = true;
	switch (config->bufferFormat)
	{
	case GE_FORMAT_CLUT8:
		if (shift == 0 && mask == 0xFF)
		{
			/* Easy peasy. */
			channel = d3d9 ? 'a' : 'r';
			index_multiplier = 255.0f / 256.0f;
		}
		else
		{
			/* Deal with this if we find it. */
			formatOK = false;
		}
		break;
	case GE_FORMAT_8888:
		if ((mask & (mask + 1)) == 0)
		{
			/* If the value has all bits contiguous (bitmask check above), we can mod by it + 1. */
			const char *rgba = "rrrrrrrrggggggggbbbbbbbbaaaaaaaa";
			const u8 rgba_shift = shift & 7;

			if (rgba_shift == 0 && mask == 0xFF)
			{
				channel = rgba[shift];
				index_multiplier = 255.0f / 256.0f;
			}
			else
			{
				channel = rgba[shift];
				scale = 255.99f / (1 << rgba_shift);
				modulus = mask + 1;
				index_multiplier = 1.0f / 256.0f;
				/* Format was OK if there weren't bits from another component. */
				formatOK = mask <= 255 - (1 << rgba_shift);
			}
		}
		else
		{
			formatOK = false;
		}
		break;
	case GE_FORMAT_4444:
		if ((mask & (mask + 1)) == 0 && shift < 16)
		{
			const char *rgba = "rrrrggggbbbbaaaa";
			const u8 rgba_shift = shift & 3;

			if (rgba_shift == 0 && mask == 0xF)
			{
				channel = rgba[shift];
				index_multiplier = 15.0f / 256.0f;
			}
			else
			{
				/* Let's divide and mod to get the right bits.  A common case is shift=0, mask=01. */
				channel = rgba[shift];
				scale = 15.99f / (1 << rgba_shift);
				modulus = mask + 1;
				index_multiplier = 1.0f / 256.0f;
				formatOK = mask <= 15 - (1 << rgba_shift);
			}
		}
		else
		{
			formatOK = false;
		}
		break;
	case GE_FORMAT_565:
		if ((mask & (mask + 1)) == 0 && shift < 16)
		{
			const char *rgba;
			u8 rgba_shift;
			static const u8 shifts[16] = { 0, 1, 2, 3, 4, 0, 1, 2, 3, 4, 5, 0, 1, 2, 3, 4 };
			static const int multipliers[16] = { 31, 31, 31, 31, 31, 63, 63, 63, 63, 63, 63, 31, 31, 31, 31, 31 };
			rgba = "rrrrrggggggbbbbb";
			rgba_shift = shifts[shift];
			if (rgba_shift == 0 && mask == multipliers[shift])
			{
				channel = rgba[shift];
				index_multiplier = multipliers[shift] / 256.0f;
			}
			else
			{
				/* We just need to divide the right component by the right value, and then mod against the mask.
				 * A common case is shift=1, mask=0f. */
				channel = rgba[shift];
				scale = ((float)multipliers[shift] + 0.99f) / (1 << rgba_shift);
				modulus = mask + 1;
				index_multiplier = 1.0f / 256.0f;
				formatOK = mask <= multipliers[shift] - (1 << rgba_shift);
			}
		}
		else
		{
			formatOK = false;
		}
		break;
	case GE_FORMAT_5551:
		if (config->textureFormat == GE_TFMT_CLUT8 && mask == 0xFF && shift == 0)
		{
			/* Follow the intent here, and ignore g (and let's not round unnecessarily). */
			upperByte5551 = true;
			index_multiplier = 1.0f / 256.0f;
			/* SOCOM case. #16210 */
		}
		else if ((mask & (mask + 1)) == 0 && shift < 16)
		{
			const char *rgba = "rrrrrgggggbbbbba";
			const u8 rgba_shift = shift % 5;

			if (rgba_shift == 0 && mask == 0x1F)
			{
				channel = rgba[shift];
				index_multiplier = 31.0f / 256.0f;
			}
			else if (shift == 15 && mask == 1)
			{
				channel = rgba[shift];
				index_multiplier = 1.0f / 256.0f;
			}
			else
			{
				/* A isn't possible here. */
				channel = rgba[shift];
				scale = 31.99f / (1 << rgba_shift);
				modulus = mask + 1;
				index_multiplier = 1.0f / 256.0f;
				formatOK = mask <= 31 - (1 << rgba_shift);
			}
		}
		else
		{
			formatOK = false;
		}
		break;
	case GE_FORMAT_DEPTH16:
	{
		/* Texturing from depth buffers requires an extension on ES 2.0 anyway. */
		if (shift < 16)
		{
			index_multiplier = 1.0f / (float)(1 << shift);
			scale = 65535.0f;

			if ((mask & (mask + 1)) != 0)
			{
				/* But we'll try with the above anyway. */
				formatOK = false;
			}
		}
		else
		{
			formatOK = false;
		}
		break;
	}
	default:
		break;
	}

	/* The palette is always 512 wide. */
	index_multiplier *= 0.5f;

	if (!formatOK)
		ERROR_LOG_ONCE(depal, LOG_G3D, "%s depal unsupported: shift=%d mask=%02x offset=%d", GeBufferFormatToString(config->bufferFormat), shift, mask, config->startPos);

	/* Offset by half a texel (plus clutBase) to turn NEAREST filtering into FLOOR.
	 * Technically, the clutBase should be |'d, not added, but that's hard with floats. */
	by     = six_places(index_multiplier);
	factor = six_places(scale);
	offset = six_places(((float)config->startPos + 0.5f) / PALETTE_WIDTH);

	uniforms->channel[channel == 'r' ? 0 : channel == 'g' ? 1 : channel == 'b' ? 2 : 3] = 1.0f;
	uniforms->values[0] = (float)factor;
	uniforms->values[1] = (float)modulus;
	uniforms->values[2] = (float)by;
	uniforms->values[3] = (float)offset;
	if (upperByte5551)
		return DEPAL_UPPER_5551;
	if (d3d9)
	{
		/* It has one multiplication before the part after the point is taken, and one after. */
		uniforms->values[0] = modulus ? (float)factor / (float)modulus : (float)factor * (float)by;
		uniforms->values[2] = (float)modulus * (float)by;
	}
	return modulus ? DEPAL_MODULO : DEPAL_LINEAR;
}

/* Only where CanUseSmoothDepal() says so: a palette for one channel */
static DepalShader choose_smoothed(const DepalConfig *config, bool d3d9, DepalUniforms *uniforms)
{
	const bool wide = config->bufferFormat == GE_FORMAT_565 && config->shift == 5;
	const float scale = wide ? 63.0f : 31.0f;

	uniforms->channel[config->shift == 0 ? 0 : config->shift == 5 ? 1 : 2] = 1.0f;
	if (d3d9)
	{
		uniforms->values[0] = scale * (float)six_places(1.0 / PALETTE_WIDTH);
		uniforms->values[3] = 0.5f / PALETTE_WIDTH;
		return DEPAL_LINEAR;
	}
	uniforms->values[0] = scale;
	return DEPAL_SMOOTHED;
}

static bool has_integers(ShaderLanguage language)
{
	return language != GLSL_1xx && language != D3D9_TOKENS;
}

bool depal_shader_exists(ShaderLanguage language, DepalShader shader)
{
	if (has_integers(language) || shader == DEPAL_DEPTH_565)
		return true;
	return shader > DEPAL_SMOOTHED || (shader == DEPAL_SMOOTHED && language != D3D9_TOKENS);
}

DepalShader depal_shader_choose(ShaderLanguage language, const DepalConfig *config, DepalUniforms *uniforms)
{
	const bool integers = has_integers(language), d3d9 = language == D3D9_TOKENS;
	const bool swizzled = integers && config->bufferFormat == GE_FORMAT_DEPTH16 && config->depthUpperBits == 2;

	memset(uniforms, 0, sizeof(*uniforms));
	if (config->smoothedDepal)
		return choose_smoothed(config, d3d9, uniforms);
	if (config->bufferFormat == GE_FORMAT_DEPTH16 && config->textureFormat == GE_TFMT_5650)
		return swizzled ? DEPAL_DEPTH_565_SWIZZLED : DEPAL_DEPTH_565;
	/* SOCOM reads 5551 as CLUT8: that is looked up without rounding. #16210 */
	if (!integers || (config->bufferFormat == GE_FORMAT_5551 && config->textureFormat == GE_TFMT_CLUT8))
		return choose_float(config, d3d9, uniforms);

	uniforms->values[0] = (float)config->shift;
	uniforms->values[1] = (float)config->mask;
	uniforms->values[2] = (float)config->startPos;
	return swizzled ? DEPAL_DEPTH16_SWIZZLED : (DepalShader)config->bufferFormat;
}

static bool is_swizzled(DepalShader shader)
{
	return shader == DEPAL_DEPTH16_SWIZZLED || shader == DEPAL_DEPTH_565_SWIZZLED;
}

/* Where x of texcoord is really, if a game uses 8888 framebuffers and any other mode than "6" to access depth textures.
 * This implements the "2" mode swizzle (it fixes up the Y direction but not X. See comments on issue #15898, Tantalus games)
 * NOTE: This swizzle can be made to work with any power-of-2 resolution scaleFactor by shifting
 * the bits around, but not sure how to handle 3x scaling. For now this is 1x-only (rough edges at higher resolutions). */
static void write_swizzle(shader_writer_t *writer)
{
	shader_write(writer,
		"    int x = int((texcoord.x / scaleFactor) * texSize.x);\n"
		"    int xclear = x & 0x01F0;\n"
		"    int temp = (x - xclear) | ((x >> 1) & 0xF0) | ((x << 4) & 0x100);\n"
		"    texcoord.x = (float(temp) / texSize.x) * scaleFactor;\n");
}

/* outColor of a color that is depth */
static void write_depth_565(shader_writer_t *writer)
{
	if (writer->lang->shaderLanguage == GLSL_1xx)
		shader_write(writer,
			"    float depth = floor(clamp(color.x * 65535.0, 0.0, 65535.0));\n"
			"    outColor = vec4(mod(depth, 32.0) / 31.0, mod(floor(depth / 32.0), 64.0) / 63.0, mod(floor(depth / 2048.0), 32.0) / 31.0, 1.0);\n");
	else
		shader_write(writer,
			"    int depth = int(clamp(color.x * 65535.0, 0.0, 65535.0));\n"
			"    outColor = vec4(float(depth & 31) / 31.0, float((depth >> 5) & 63) / 63.0, float((depth >> 11) & 31) / 31.0, 1.0);\n");
}

/* coord, the place in the palette, of a color. Sampling makes whole numbers fractions: they are put together again. */
static void write_coord(shader_writer_t *writer, DepalShader shader)
{
	const char *index = NULL;

	switch (shader)
	{
	case DEPAL_565:
		index = "uint(color.r * 31.99) | (uint(color.g * 63.99) << 5u) | (uint(color.b * 31.99) << 11u)";
		break;
	case DEPAL_5551:
		index = "uint(color.r * 31.99) | (uint(color.g * 31.99) << 5u) | (uint(color.b * 31.99) << 10u) | (uint(color.a) << 15u)";
		break;
	case DEPAL_4444:
		index = "uint(color.r * 15.99) | (uint(color.g * 15.99) << 4u) | (uint(color.b * 15.99) << 8u) | (uint(color.a * 15.99) << 12u)";
		break;
	case DEPAL_8888:
		index = "uint(color.r * 255.99) | (uint(color.g * 255.99) << 8u) | (uint(color.b * 255.99) << 16u) | (uint(color.a * 255.99) << 24u)";
		break;
	case DEPAL_CLUT8:
		index = "uint(color.r * 255.99)";
		break;
	case DEPAL_DEPTH16:
	case DEPAL_DEPTH16_SWIZZLED:
		index = "uint(clamp(color.x * 65535.0, 0.0, 65535.0))";
		break;
	case DEPAL_SMOOTHED:
		shader_write(writer, "    coord = (dot(color, u_channel) * u_values.x + 0.5) * 0.001953;\n");
		return;
	case DEPAL_LINEAR:
		shader_write(writer, "    coord = dot(color, u_channel) * u_values.x * u_values.z + u_values.w;\n");
		return;
	case DEPAL_MODULO:
		shader_write(writer, "    coord = mod(dot(color, u_channel) * u_values.x, u_values.y) * u_values.z + u_values.w;\n");
		return;
	case DEPAL_UPPER_5551:
		/* Green has two bits in it, which are left out. */
		shader_write(writer, "    coord = floor(floor(color.a) * 128.0 + color.b * 64.0) * u_values.z + u_values.w;\n");
		return;
	default:
		return;
	}
	shader_writef(writer, "    uint index = %s;\n", index);
	/* '|' matches what we have in gstate.h */
	shader_write(writer,
		"    index = ((index >> uint(u_values.x)) & uint(u_values.y)) | uint(u_values.z);\n"
		"    coord = (float(index) + 0.5) * 0.001953;\n");
}

static void write_lookup(shader_writer_t *writer)
{
	shader_write(writer, "    outColor = ");
	shader_write_sample(writer, "pal", "vec2(coord, 0.0)");
	shader_write(writer, ";\n");
}

static void write_color(shader_writer_t *writer)
{
	shader_write(writer, "  vec4 color = ");
	shader_write_sample(writer, "tex", "texcoord");
	shader_write(writer,
		";\n"
		"  vec4 outColor;\n"
		"  float coord = 0.0;\n");
}

/* Which one it is, is constant when the pipeline is made: nothing of the others is left. */
static void write_vulkan(shader_writer_t *writer)
{
	static const u8 with_palette[] = {
		DEPAL_565, DEPAL_5551, DEPAL_4444, DEPAL_8888, DEPAL_CLUT8, DEPAL_SMOOTHED, DEPAL_LINEAR, DEPAL_MODULO, DEPAL_UPPER_5551
	};
	int i;

	shader_writef(writer, "  if (psp_spec_100 == %uu || psp_spec_100 == %uu) {\n", DEPAL_DEPTH16_SWIZZLED, DEPAL_DEPTH_565_SWIZZLED);
	write_swizzle(writer);
	shader_write(writer, "  }\n");
	write_color(writer);
	shader_writef(writer, "  if (psp_spec_100 == %uu || psp_spec_100 == %uu) {\n", DEPAL_DEPTH_565, DEPAL_DEPTH_565_SWIZZLED);
	write_depth_565(writer);
	shader_write(writer, "  } else {\n");
	for (i = 0; i < (int)ARRAY_SIZE(with_palette); i++)
	{
		shader_writef(writer, "  if (psp_spec_100 == %uu) {\n", with_palette[i]);
		write_coord(writer, (DepalShader)with_palette[i]);
		shader_write(writer, "  }\n");
	}
	shader_writef(writer, "  if (psp_spec_100 == %uu || psp_spec_100 == %uu) {\n", DEPAL_DEPTH16, DEPAL_DEPTH16_SWIZZLED);
	write_coord(writer, DEPAL_DEPTH16);
	shader_write(writer, "  }\n");
	write_lookup(writer);
	shader_write(writer, "  }\n");
}

void GenerateDepalFs(shader_writer_t *writer, DepalShader shader)
{
	const bool vulkan = writer->lang->shaderLanguage == GLSL_VULKAN;

	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_write(writer, shader == DEPAL_DEPTH_565 ? "depal_depth_565" : shader == DEPAL_UPPER_5551 ? "depal_5551_clut8" :
			shader == DEPAL_MODULO ? "depal_modulo" : "depal");
		return;
	}
	if (vulkan)
		shader_writef(writer, "layout(constant_id = 100) const uint psp_spec_100 = %uu;\n", (unsigned)shader);
	shader_write_samplers(writer, samplers, 2);
	shader_write_highp_float(writer);
	shader_write_begin_fs(writer, g_draw2Duniforms, DRAW2D_UNIFORMS, varyings, 1);
	shader_write(writer, "\n  vec2 texcoord = v_texcoord;\n");
	if (vulkan)
		write_vulkan(writer);
	else
	{
		if (is_swizzled(shader))
			write_swizzle(writer);
		write_color(writer);
		if (shader == DEPAL_DEPTH_565 || shader == DEPAL_DEPTH_565_SWIZZLED)
			write_depth_565(writer);
		else
		{
			write_coord(writer, shader);
			write_lookup(writer);
		}
	}
	shader_write_end_fs(writer, "outColor");
}
