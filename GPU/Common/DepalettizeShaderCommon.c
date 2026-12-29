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
#include <stdio.h>
#include <string.h>
#include <compat/strl.h>
#include <retro_miscellaneous.h>

#include "Common/GPU/ShaderWriter.h"
#include "Common/LogOnce.h"
#include "GPU/Common/DepalettizeShaderCommon.h"
#include "GPU/Common/Draw2DShaders.h"

/* TODO: Deduplicate with TextureShaderCommon.cpp */
static const SamplerDef samplers[2] = {
	{ 0, "tex", true },
	{ 1, "pal", false },
};

static const VaryingDef varyings[1] = {
	{ "vec2", "v_texcoord", SEM_TEXCOORD0, 0, "highp" },
};

/* A single Vulkan program covers every palette mode. The bank specializes its
 * scalar defaults before module creation; GLSL compilation remains a valid
 * fallback if the shader source changes during development. */
static void GenerateVulkanDepalFs(shader_writer_t *writer, const DepalConfig *config)
{
	/* Preserve the six-decimal coordinate constant used by the legacy float
	 * shader (notably the SOCOM 5551/CLUT8 path). */
	float offset = (float)(floor(((double)config->startPos + 0.5) / 512.0 * 1000000.0 + 0.5) / 1000000.0);
	uint32_t offsetBits;
	uint32_t defaults[8];
	uint32_t i;

	memcpy(&offsetBits, &offset, sizeof(offsetBits));
	defaults[0] = config->bufferFormat;
	defaults[1] = config->textureFormat;
	defaults[2] = config->smoothedDepal;
	defaults[3] = config->shift;
	defaults[4] = config->mask;
	defaults[5] = config->startPos;
	defaults[6] = config->depthUpperBits;
	defaults[7] = offsetBits;
	for (i = 0; i < ARRAY_SIZE(defaults); ++i)
		shader_writef(writer, "layout(constant_id = %u) const uint psp_spec_%u = %uu;\n", 100 + i, 100 + i, defaults[i]);
	shader_write_samplers(writer, samplers, 2);
	shader_write_highp_float(writer);
	shader_write_begin_fs(writer, g_draw2Duniforms, 2, varyings, 1);
	shader_write(writer, "\n"
						 "  vec2 texcoord = v_texcoord;\n"
						 "  if (psp_spec_100 == 4u && psp_spec_106 == 2u) {\n"
						 "    int x = int((texcoord.x / scaleFactor) * texSize.x);\n"
						 "    int xclear = x & 0x01F0;\n"
						 "    int temp = (x - xclear) | ((x >> 1) & 0xF0) | ((x << 4) & 0x100);\n"
						 "    texcoord.x = (float(temp) / texSize.x) * scaleFactor;\n"
						 "  }\n"
						 "  vec4 color = ");
	shader_write_sample(writer, "tex", "texcoord");
	shader_write(writer, ";\n"
						 "  vec4 outColor;\n"
						 "  float coord;\n"
						 "  if (psp_spec_102 != 0u) {\n"
						 "    float multiplier = psp_spec_100 == 0u && psp_spec_103 == 5u ? 63.0 : 31.0;\n"
						 "    uint channel = psp_spec_103 == 0u ? 0u : (psp_spec_103 == 5u ? 1u : 2u);\n"
						 "    coord = (color[channel] * multiplier + 0.5) * 0.001953;\n"
						 "    outColor = ");
	shader_write_sample(writer, "pal", "vec2(coord, 0.0)");
	shader_write(writer, ";\n"
		"  } else if (psp_spec_100 == 1u && psp_spec_101 == 5u) {\n"
		"    // Preserve the legacy floating-point SOCOM path rather than substituting\n"
		"    // integer reconstruction, which rounds the blue channel differently.\n"
		"    float lookup = color.r;\n"
		"    float multiplier = 0.5;\n"
		"    if (psp_spec_104 == 255u && psp_spec_103 == 0u) {\n"
		"      lookup = floor(floor(color.a) * 128.0 + color.b * 64.0);\n"
		"      multiplier = 0.001953;\n"
		"    } else if ((psp_spec_104 & (psp_spec_104 + 1u)) == 0u && psp_spec_103 < 16u) {\n");
	shader_write(writer, "      uint channel = psp_spec_103 / 5u;\n"
		"      uint shift = psp_spec_103 % 5u;\n"
		"      lookup = color[channel];\n"
		"      if (shift == 0u && psp_spec_104 == 31u) {\n"
		"        multiplier = 0.060547;\n"
		"      } else if (psp_spec_103 == 15u && psp_spec_104 == 1u) {\n"
		"        multiplier = 0.001953;\n"
		"      } else {\n"
		"        const float factors[5] = float[5](31.990000, 15.995000, 7.997500, 3.998750, 1.999375);\n"
		"        lookup = mod(lookup * factors[shift], float(psp_spec_104 + 1u));\n"
		"        multiplier = 0.001953;\n");
	shader_write(writer, "      }\n"
		"    }\n"
		"    coord = lookup * multiplier + uintBitsToFloat(psp_spec_107);\n"
		"    outColor = ");
	shader_write_sample(writer, "pal", "vec2(coord, 0.0)");
	shader_write(writer, ";\n"
		"  } else if (psp_spec_100 == 4u && psp_spec_101 == 0u) {\n"
		"    uint depth = uint(clamp(color.x * 65535.0, 0.0, 65535.0));\n"
		"    outColor = vec4(float(depth & 31u) / 31.0, float((depth >> 5u) & 63u) / 63.0,\n"
		"                    float((depth >> 11u) & 31u) / 31.0, 1.0);\n"
		"  } else {\n"
		"    uint index = 0u;\n"
		"    if (psp_spec_100 == 5u) {\n"
		"      index = uint(color.r * 255.99);\n"
		"    } else if (psp_spec_100 == 3u) {\n"
		"      uvec4 rgba = uvec4(color * 255.99);\n");
	shader_write(writer, "      index = rgba.r | (rgba.g << 8u) | (rgba.b << 16u) | (rgba.a << 24u);\n"
		"    } else if (psp_spec_100 == 2u) {\n"
		"      uvec4 rgba = uvec4(color * 15.99);\n"
		"      index = rgba.r | (rgba.g << 4u) | (rgba.b << 8u) | (rgba.a << 12u);\n"
		"    } else if (psp_spec_100 == 0u) {\n"
		"      uvec3 rgb = uvec3(color.rgb * vec3(31.99, 63.99, 31.99));\n"
		"      index = rgb.r | (rgb.g << 5u) | (rgb.b << 11u);\n"
		"    } else if (psp_spec_100 == 1u) {\n"
		"      uvec3 rgb = uvec3(color.rgb * 31.99);\n");
	shader_write(writer, "      index = rgb.r | (rgb.g << 5u) | (rgb.b << 10u) | (uint(color.a) << 15u);\n"
		"    } else if (psp_spec_100 == 4u) {\n"
		"      index = uint(clamp(color.x * 65535.0, 0.0, 65535.0));\n"
		"    }\n"
		"    index = ((index >> psp_spec_103) & psp_spec_104) | psp_spec_105;\n"
		"    coord = (float(index) + 0.5) * 0.001953;\n"
		"    outColor = ");
	shader_write_sample(writer, "pal", "vec2(coord, 0.0)");
	shader_write(writer, ";\n"
						 "  }\n");
	shader_write_end_fs(writer, "outColor");
}

/* Uses integer instructions available since OpenGL 3.0, ES 3.0 (and 2.0 with extensions), and of course Vulkan and D3D11. */
static void GenerateDepalShader300(shader_writer_t *writer, const DepalConfig *config)
{
	const int shift = config->shift;
	const int mask = config->mask;
	int shiftedMask;
	float texturePixels;

	shader_write(writer, "  vec2 texcoord = v_texcoord;\n");

	/* Implement the swizzle we need to simulate, if a game uses 8888 framebuffers and any other mode than "6" to access depth textures.
	 * This implements the "2" mode swizzle (it fixes up the Y direction but not X. See comments on issue #15898, Tantalus games)
	 * NOTE: This swizzle can be made to work with any power-of-2 resolution scaleFactor by shifting
	 * the bits around, but not sure how to handle 3x scaling. For now this is 1x-only (rough edges at higher resolutions). */
	if (config->bufferFormat == GE_FORMAT_DEPTH16)
	{
		if (config->depthUpperBits == 0x2)
			shader_write(writer, "\n"
								 "  int x = int((texcoord.x / scaleFactor) * texSize.x);\n"
								 "  int xclear = x & 0x01F0;\n"
								 "  int temp = (x - xclear) | ((x >> 1) & 0xF0) | ((x << 4) & 0x100);\n"
								 "  texcoord.x = (float(temp) / texSize.x) * scaleFactor;\n");
	}

	/* Sampling turns our texture into floating point. To avoid this, might be able
	 * to declare them as isampler2D objects, but these require integer textures, which needs more work.
	 * Anyhow, we simply work around this by converting back to integer, which is fine.
	 * Use the mask to skip reading some components. */

	/* TODO: Since we actually have higher precision color data here, we might want to apply a dithering pattern here
	 * in the 5551, 565 and 4444 modes. This would benefit Test Drive which renders at 16-bit on the real hardware
	 * and dithers immediately, while we render at higher color depth and thus don't dither resulting in banding
	 * when we sample it at low color depth like this. */

	/* An alternative would be to have a special mode where we keep some extra precision here and sample the CLUT linearly - works for ramps such
	 * as those that Test Drive uses for its color remapping. But would need game specific flagging. */

	shader_write(writer, "  vec4 color = ");
	shader_write_sample(writer, "tex", "texcoord");
	shader_write(writer, ";\n");

	shiftedMask = mask << shift;
	switch (config->bufferFormat)
	{
	case GE_FORMAT_CLUT8:
		shader_write(writer, "  int index = int(color.r * 255.99);\n");
		break;
	case GE_FORMAT_8888:
		if (shiftedMask & 0xFF)
			shader_write(writer, "  int r = int(color.r * 255.99);\n");
		else
			shader_write(writer, "  int r = 0;\n");
		if (shiftedMask & 0xFF00)
			shader_write(writer, "  int g = int(color.g * 255.99);\n");
		else
			shader_write(writer, "  int g = 0;\n");
		if (shiftedMask & 0xFF0000)
			shader_write(writer, "  int b = int(color.b * 255.99);\n");
		else
			shader_write(writer, "  int b = 0;\n");
		if (shiftedMask & 0xFF000000)
			shader_write(writer, "  int a = int(color.a * 255.99);\n");
		else
			shader_write(writer, "  int a = 0;\n");
		shader_write(writer, "  int index = (a << 24) | (b << 16) | (g << 8) | (r);\n");
		break;
	case GE_FORMAT_4444:
		if (shiftedMask & 0xF)
			shader_write(writer, "  int r = int(color.r * 15.99);\n");
		else
			shader_write(writer, "  int r = 0;\n");
		if (shiftedMask & 0xF0)
			shader_write(writer, "  int g = int(color.g * 15.99);\n");
		else
			shader_write(writer, "  int g = 0;\n");
		if (shiftedMask & 0xF00)
			shader_write(writer, "  int b = int(color.b * 15.99);\n");
		else
			shader_write(writer, "  int b = 0;\n");
		if (shiftedMask & 0xF000)
			shader_write(writer, "  int a = int(color.a * 15.99);\n");
		else
			shader_write(writer, "  int a = 0;\n");
		shader_write(writer, "  int index = (a << 12) | (b << 8) | (g << 4) | (r);\n");
		break;
	case GE_FORMAT_565:
		if (shiftedMask & 0x1F)
			shader_write(writer, "  int r = int(color.r * 31.99);\n");
		else
			shader_write(writer, "  int r = 0;\n");
		if (shiftedMask & 0x7E0)
			shader_write(writer, "  int g = int(color.g * 63.99);\n");
		else
			shader_write(writer, "  int g = 0;\n");
		if (shiftedMask & 0xF800)
			shader_write(writer, "  int b = int(color.b * 31.99);\n");
		else
			shader_write(writer, "  int b = 0;\n");
		shader_write(writer, "  int index = (b << 11) | (g << 5) | (r);\n");
		break;
	case GE_FORMAT_5551:
		if (config->textureFormat == GE_TFMT_CLUT8)
		{
			/* SOCOM case. We need to make sure the next few lines load the right bits, see below. */
			shiftedMask <<= 8;
		}
		if (shiftedMask & 0x1F)
			shader_write(writer, "  int r = int(color.r * 31.99);\n");
		else
			shader_write(writer, "  int r = 0;\n");
		if (shiftedMask & 0x3E0)
			shader_write(writer, "  int g = int(color.g * 31.99);\n");
		else
			shader_write(writer, "  int g = 0;\n");
		if (shiftedMask & 0x7C00)
			shader_write(writer, "  int b = int(color.b * 31.99);\n");
		else
			shader_write(writer, "  int b = 0;\n");
		if (shiftedMask & 0x8000)
			shader_write(writer, "  int a = int(color.a);\n");
		else
			shader_write(writer, "  int a = 0;\n");
		shader_write(writer, "  int index = (a << 15) | (b << 10) | (g << 5) | (r);\n");

		if (config->textureFormat == GE_TFMT_CLUT8)
		{
			/* SOCOM case. #16210
			 * To debug the issue, remove this shift to see the texture (check for clamping etc). */
			shader_write(writer, "  index >>= 8;\n");
		}

		break;
	case GE_FORMAT_DEPTH16:
		/* Decode depth buffer. */
		shader_write(writer, "  float depth = clamp(color.x * 65535.0, 0.0, 65535.0);\n"); /* Probably don't need to clamp here. */
		if (config->bufferFormat == GE_FORMAT_DEPTH16 && config->textureFormat == GE_TFMT_5650)
		{
			/* Convert depth to 565, without going through a CLUT.
			 * TODO: Make "depal without a CLUT" a separate concept, to avoid redundantly creating a CLUT texture. */
			shader_write(writer, "  int idepth = int(depth);\n");
			shader_write(writer, "  float r = float(idepth & 31) / 31.0;\n");
			shader_write(writer, "  float g = float((idepth >> 5) & 63) / 63.0;\n");
			shader_write(writer, "  float b = float((idepth >> 11) & 31) / 31.0;\n");
			shader_write(writer, "  vec4 outColor = vec4(r, g, b, 1.0);\n");
			return;
		}
		shader_write(writer, "  int index = int(depth);\n");
		break;
	default:
		break;
	}

	texturePixels = 512.0f;

	if (shift)
		shader_writef(writer, "  index = (int(uint(index) >> uint(%d)) & 0x%02x)", shift, mask);
	else
		shader_writef(writer, "  index = (index & 0x%02x)", mask);
	if (config->startPos)
		shader_writef(writer, " | %d;\n", config->startPos); /* '|' matches what we have in gstate.h */
	else
		shader_write(writer, ";\n");

	shader_writef(writer, "  vec2 uv = vec2((float(index) + 0.5) * %f, 0.0);\n", 1.0f / texturePixels);
	shader_write(writer, "  vec4 outColor = ");
	shader_write_sample(writer, "pal", "uv");
	shader_write(writer, ";\n");
}

/* FP only, to suit GL(ES) 2.0. What a D3D9 shader looks up is worked out here too. */
static void GenerateDepalShaderFloat(shader_writer_t *writer, const DepalConfig *config)
{
	/* The index is a channel of the color times the scale, of which modulus (if there is one) is the end. */
	char channel = 'r';
	float scale = 1.0f;
	int modulus = 0;
	bool upperByte5551 = false;

	const bool d3d9 = writer->lang->shaderLanguage == D3D9_TOKENS;
	const int shift = config->shift;
	const int mask = config->mask;
	float index_multiplier;
	bool formatOK;
	float texturePixels;
	float texel_offset;
	char lookupMethod[128];

	if (!d3d9)
	{
		shader_write(writer, "  vec4 index = ");
		shader_write_sample(writer, "tex", "v_texcoord");
		shader_write(writer, ";\n");
	}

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
			formatOK = true;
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
		/* TODO: I think we can handle most scenarios here, but texturing from depth buffers requires an extension on ES 2.0 anyway. */
		if (config->bufferFormat == GE_FORMAT_DEPTH16 && config->textureFormat == GE_TFMT_5650)
		{
			/* Convert depth to 565, without going through a CLUT. */
			if (d3d9)
			{
				shader_write(writer, "depal_depth_565");
				return;
			}
			shader_write(writer, "  float depth = index.x * 65535.0;\n");
			shader_write(writer, "  float idepth = floor(clamp(depth, 0.0, 65535.0));\n"); /* clamping should no longer be necessary. */
			shader_write(writer, "  float r = mod(idepth, 32.0) / 31.0;\n");
			shader_write(writer, "  float g = mod(floor(idepth / 32.0), 64.0) / 63.0;\n");
			shader_write(writer, "  float b = mod(floor(idepth / 2048.0), 32.0) / 31.0;\n");
			shader_write(writer, "  vec4 outColor = vec4(r, g, b, 1.0);\n");
			return;
		}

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

	/* We always use 512-sized textures now. */
	texturePixels = 512.f;
	index_multiplier *= 0.5f;

	/* Adjust index_multiplier, similar to the use of 15.99 instead of 16 in the ES 3 path.
	 * index_multiplier -= 0.01f / texturePixels; */

	if (!formatOK)
		ERROR_LOG_ONCE(depal, LOG_G3D, "%s depal unsupported: shift=%d mask=%02x offset=%d", GeBufferFormatToString(config->bufferFormat), shift, mask, config->startPos);

	/* Offset by half a texel (plus clutBase) to turn NEAREST filtering into FLOOR.
	 * Technically, the clutBase should be |'d, not added, but that's hard with floats. */
	texel_offset = ((float)config->startPos + 0.5f) / texturePixels;

	if (d3d9)
	{
		if (upperByte5551)
			shader_writef(writer, "depal_5551_clut8 %f %f", index_multiplier, texel_offset);
		else
			shader_writef(writer, "depal %c %f %d %f %f", channel, scale, modulus, index_multiplier, texel_offset);
		return;
	}

	if (upperByte5551)
		strlcpy(lookupMethod, "floor(floor(index.a) * 128.0 + index.b * 64.0)", sizeof(lookupMethod));
	else if (modulus)
		snprintf(lookupMethod, sizeof(lookupMethod), "mod(index.%c * %f, %d.0)", channel, scale, modulus);
	else if (scale != 1.0f)
		snprintf(lookupMethod, sizeof(lookupMethod), "(index.%c * %0.1f)", channel, scale);
	else
		snprintf(lookupMethod, sizeof(lookupMethod), "index.%c", channel);
	shader_writef(writer, "  float coord = (%s * %f) + %f;\n", lookupMethod, index_multiplier, texel_offset);
	shader_write(writer, "  vec4 outColor = ");
	shader_write_sample(writer, "pal", "vec2(coord, 0.0)");
	shader_write(writer, ";\n");
}

static void GenerateDepalSmoothed(shader_writer_t *writer, const DepalConfig *config)
{
	const char *sourceChannel = "error";
	float indexMultiplier = 31.0f;
	float texturePixels;

	if (config->bufferFormat == GE_FORMAT_5551)
	{

		switch (config->shift)
		{
		case 0:
			sourceChannel = "r";
			break;
		case 5:
			sourceChannel = "g";
			break;
		case 10:
			sourceChannel = "b";
			break;
		default:
			break;
		}
	}
	else if (config->bufferFormat == GE_FORMAT_565)
	{

		switch (config->shift)
		{
		case 0:
			sourceChannel = "r";
			break;
		case 5:
			sourceChannel = "g";
			indexMultiplier = 63.0f;
			break;
		case 11:
			sourceChannel = "b";
			break;
		default:
			break;
		}
	}
	else
	{
	}

	texturePixels = 512.f;
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		shader_writef(writer, "depal %s %0.1f 0 %f %0.7f", sourceChannel, indexMultiplier, 1.0 / texturePixels, 0.5 / texturePixels);
		return;
	}
	shader_write(writer, "  float index = ");
	shader_write_sample(writer, "tex", "v_texcoord");
	shader_writef(writer, ".%s * %0.1f;\n", sourceChannel, indexMultiplier);
	shader_writef(writer, "  float coord = (index + 0.5) * %f;\n", 1.0 / texturePixels);
	shader_write(writer, "  vec4 outColor = ");
	shader_write_sample(writer, "pal", "vec2(coord, 0.0)");
	shader_write(writer, ";\n");
}

void GenerateDepalFs(shader_writer_t *writer, const DepalConfig *config)
{
	if (writer->lang->shaderLanguage == GLSL_VULKAN)
	{
		GenerateVulkanDepalFs(writer, config);
		return;
	}
	if (writer->lang->shaderLanguage == D3D9_TOKENS)
	{
		if (config->smoothedDepal)
			GenerateDepalSmoothed(writer, config);
		else
			GenerateDepalShaderFloat(writer, config);
		return;
	}
	shader_write_samplers(writer, samplers, 2);
	shader_write_highp_float(writer);
	shader_write_begin_fs(writer, g_draw2Duniforms, config->bufferFormat == GE_FORMAT_DEPTH16 ? 2 : 0, varyings, 1);
	if (config->smoothedDepal)
	{
		/* Handles a limited set of cases, but doesn't need any integer math so we don't
		 * need two variants. */
		GenerateDepalSmoothed(writer, config);
	}
	else
	{
		switch (writer->lang->shaderLanguage)
		{
		case GLSL_1xx:
			GenerateDepalShaderFloat(writer, config);
			break;
		case GLSL_VULKAN:
		case GLSL_3xx:
		case HLSL_D3D11:
			/* Use the float shader for the SOCOM special. */
			if (config->bufferFormat == GE_FORMAT_5551 && config->textureFormat == GE_TFMT_CLUT8)
				GenerateDepalShaderFloat(writer, config);
			else
				GenerateDepalShader300(writer, config);
			break;
		default:
			break;
		}
	}
	shader_write_end_fs(writer, "outColor");
}
