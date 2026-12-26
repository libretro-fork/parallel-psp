/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
 *
 * The Direct3D 9 renderer's shaders (Common/GPU/D3D9/D3D9ShaderCode.c) without
 * Direct3D: each is held to its model's rules and run by d3d9run.h.
 *
 * - No pixel shader of the game is more than ps_2_0 takes (64 arithmetic and 32
 *   texture instructions), and no vertex shader more than vs_2_0's 256: every mix of
 *   what costs instructions is written.
 * - The two models give the same, over random shaders and inputs.
 * - What they give is what it was when they were found to be what Microsoft's
 *   compiler made of the HLSL there was before: a digest of it. A shader changed on
 *   purpose changes the digest, which is printed.
 * - The alpha and color tests' masks, the depth range and the reading of a
 *   framebuffer as another format are what whole numbers say.
 *
 * C89. Runs anywhere, in some seconds. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Common/GPU/D3D9/D3D9ShaderCode.h"
#include "d3d9run.h"

#define DIGEST_PIXEL  0xa3278ff8u
#define DIGEST_VERTEX 0xb70394bbu

static unsigned failures;
static uint32_t random_state = 1;

static uint32_t random_bits(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 17;
	random_state ^= random_state << 5;
	return random_state;
}
static int random_int(int n) { return (int)((random_bits() >> 4) % (uint32_t)n); }
static float random_float(void) { return (float)(random_bits() >> 8) / 16777216.0f; }
static float random_byte(void)
{
	const int kind = random_int(8);
	return (float)(kind == 0 ? 0 : kind == 1 ? 255 : random_int(256)) / 255.0f;
}

static void fail(const char *what, const char *why)
{
	if (failures++ < 20)
		printf("FAIL: %s: %s\n", what, why);
}

/* ---- the most a shader can be ---- */

static void check_pixel_lengths(void)
{
	/* blend, its equation and factors: one of each cost */
	static const uint8_t blends[][4] = { { 0, 0, 0, 0 }, { 2, 0, 7, 0 }, { 2, 0, 10, 0 }, { 3, 0, 7, 0 }, { 4, 0, 0, 0 }, { 5, 0, 0, 0 },
		{ 7, 0, 7, 0 }, { 6, 0, 7, 9 }, { 6, 2, 6, 8 }, { 6, 0, 10, 10 }, { 6, 5, 0, 0 } };
	static d3d9sc_code_t code;
	unsigned most = 0, textures = 0, texture, function, wrap, bits, alpha, color, blend, logic;
	unsigned long shaders = 0;
	for (texture = 0; texture < 4; texture++)
	for (function = 0; function < (texture ? 5u : 1u); function++)
	for (wrap = 0; wrap < (texture ? 4u : 1u); wrap++)
	for (alpha = 0; alpha < 5; alpha++)
	for (color = 0; color < 5; color++)
	for (blend = 0; blend < sizeof(blends) / sizeof(blends[0]); blend++)
	for (logic = 0; logic < 3; logic++)
	for (bits = 0; bits < 256; bits++)
	{
		d3d9sc_pixel_desc_t d;
		if (texture == 1)
			continue;
		memset(&d, 0, sizeof(d));
		d.texture       = (uint8_t)texture;
		d.project       = texture != 0;
		d.function      = (uint8_t)function;
		d.wrap          = wrap > 0;
		d.clamp_s       = wrap == 1 || wrap == 2;
		d.clamp_t       = wrap == 1;
		d.alpha_test    = alpha > 0;
		d.alpha_func    = (uint8_t)(alpha == 4 ? 3 : alpha + 1);
		d.alpha_zero    = alpha == 4;
		d.color_test    = color > 0;
		d.color_func    = (uint8_t)(color < 3 ? color + 1 : color - 1);
		d.color_zero    = color > 2;
		d.blend         = blends[blend][0];
		d.blend_eq      = blends[blend][1];
		d.blend_a       = blends[blend][2];
		d.blend_b       = blends[blend][3];
		d.logic         = (uint8_t)logic;
		d.secondary     = bits & 1;
		d.fog           = (bits >> 1) & 1;
		d.fail_to_zero  = (bits >> 2) & 1;
		d.replace_alpha = (bits >> 3) & 1;
		d.depth_test    = (bits >> 4) & 1;
		d.depth_clamp   = (bits >> 5) & 1;
		d.round_depth   = (bits >> 6) & 1;
		d.stencil_value = (bits >> 7) & 1;
		shaders++;
		if (!d3d9sc_pixel(&code, D3D9SC_MODEL_2, &d))
			fail("ps_2_0", "a shader longer than the model takes");
		most     = code.arithmetic > most ? code.arithmetic : most;
		textures = code.texture > textures ? code.texture : textures;
	}
	printf("ps_2_0: %lu shaders, %u arithmetic and %u texture instructions at the most\n", shaders, most, textures);
}

static void check_vertex_lengths(void)
{
	static d3d9sc_code_t code;
	unsigned most = 0, bits, mode, lights, i;
	unsigned long shaders = 0;
	for (bits = 0; bits < 4096; bits++)
	for (mode = 0; mode < 7; mode++)
	for (lights = 0; lights < 5; lights++)
	{
		d3d9sc_vertex_desc_t d;
		memset(&d, 0, sizeof(d));
		d.transform       = d.lighting = 1;
		d.uv_mode         = (uint8_t)(mode < 2 ? mode * 2 : mode == 6 ? 0 : 1);
		d.uv_source       = (uint8_t)(mode < 2 ? 0 : mode - 2);
		d.shade_light[1]  = 1;
		d.normal          = bits & 1;
		d.texcoord        = (bits >> 1) & 1;
		d.color           = (bits >> 2) & 1;
		d.secondary       = (bits >> 3) & 1;
		d.flip_normal     = (bits >> 4) & 1;
		d.material_update = (bits >> 5) & 1 ? 7 : 0;
		d.depth_varying   = (bits >> 6) & 1;
		d.depth_clamp     = (bits >> 7) & 1;
		d.round_depth     = (bits >> 8) & 1;
		d.screen_varying  = (bits >> 9) & 1;
		d.bgra            = (bits >> 10) & 1;
		d.short_normal    = (bits >> 11) & 1;
		for (i = 0; i < 4; i++)
		{
			d.light[i].enabled     = 1;
			d.light[i].type        = (uint8_t)(i < lights ? 2 : 1);
			d.light[i].computation = 1;
		}
		shaders++;
		if (!d3d9sc_vertex(&code, D3D9SC_MODEL_2, &d))
			fail("vs_2_0", "a shader longer than the model takes");
		most = code.arithmetic > most ? code.arithmetic : most;
	}
	printf("vs_2_0: %lu shaders, %u instructions at the most\n", shaders, most);
}

/* ---- random shaders, run ---- */

static void sample(void *user, unsigned unit, const float *at, float *rgba)
{
	int i;
	(void)user;
	for (i = 0; i < 4; i++)
		rgba[i] = (float)floor(255.0 * (0.5 + 0.5 * sin(at[0] * (7 + i * 3) + at[1] * (5 - i) + unit * 1.7 + i)) + 0.5) / 255.0f;
}

static uint32_t digest_of(uint32_t digest, float value, float steps)
{
	const uint32_t whole = value != value ? 0x7fffffffu : (uint32_t)(int32_t)floor((double)value * steps + 0.5);
	unsigned i;
	for (i = 0; i < 4; i++)
		digest = (digest ^ ((whole >> (8 * i)) & 0xffu)) * 16777619u;
	return digest;
}

static int alike(float a, float b, float within)
{
	if (a != a || b != b)
		return (a != a) == (b != b);
	return fabs(a - b) <= within * (1.0f + fabs(a));
}

static d9r_state_t runs[2];
static d3d9sc_code_t codes[2];

/* Runs both models' shaders on what runs[0] is given. */
static int run_both(const char *what)
{
	int m;
	for (m = 0; m < 2; m++)
	{
		unsigned arithmetic, textures;
		if (m)
		{
			memcpy(runs[1].constant, runs[0].constant, sizeof(runs[0].constant));
			memcpy(runs[1].input, runs[0].input, sizeof(runs[0].input));
		}
		runs[m].sample = sample;
		d9r_run(&runs[m], codes[m].words, codes[m].count, 1, &arithmetic, &textures);
		if (!runs[m].broken && m && (arithmetic != codes[m].arithmetic || textures != codes[m].texture))
			runs[m].broken = "not as many instructions as it says";
		if (runs[m].broken)
		{
			fail(m ? "model 2" : "model 3", runs[m].broken);
			printf("      (%s)\n", what);
			return 0;
		}
	}
	return 1;
}

static void check_pixels(int shaders)
{
	uint32_t digest = 2166136261u;
	int n, run, k, j;
	random_state = 12345;
	for (n = 0; n < shaders; n++)
	{
		d3d9sc_pixel_desc_t d;
		int func;
		memset(&d, 0, sizeof(d));
		d.clear       = random_int(20) == 0;
		d.depth_test  = random_int(6) == 0;
		d.depth_clamp = random_int(6) == 0;
		d.round_depth = random_int(6) == 0;
		if (!d.clear)
		{
			d.texture       = (uint8_t)(random_int(5) ? random_int(8) ? 2 : 3 : 0);
			d.project       = d.texture && random_int(3) == 0;
			d.function      = (uint8_t)random_int(6);
			d.wrap          = d.texture && random_int(2);
			d.clamp_s       = (uint8_t)random_int(2);
			d.clamp_t       = (uint8_t)random_int(2);
			d.secondary     = (uint8_t)random_int(2);
			d.fog           = (uint8_t)random_int(2);
			d.alpha_test    = (uint8_t)random_int(2);
			func            = random_int(7);
			d.alpha_func    = (uint8_t)(func ? func + 1 : 0);
			d.alpha_zero    = random_int(3) == 0;
			d.color_test    = (uint8_t)random_int(2);
			func            = random_int(3);
			d.color_func    = (uint8_t)(func ? func + 1 : 0);
			d.color_zero    = random_int(3) == 0;
			d.fail_to_zero  = random_int(4) == 0;
			d.blend         = (uint8_t)(random_int(2) ? random_int(6) + 2 : 0);
			d.blend_eq      = (uint8_t)random_int(6);
			d.blend_a       = (uint8_t)random_int(12);
			d.blend_b       = (uint8_t)random_int(12);
			d.replace_alpha = (uint8_t)random_int(2);
			d.stencil_value = (uint8_t)random_int(9);
			d.logic         = (uint8_t)(random_int(3) ? 0 : random_int(3));
		}
		if (!d3d9sc_pixel(&codes[0], D3D9SC_MODEL_3, &d) || !d3d9sc_pixel(&codes[1], D3D9SC_MODEL_2, &d))
		{
			fail("pixel shader", "not written");
			continue;
		}
		for (run = 0; run < 6; run++)
		{
			float (*c)[4] = runs[0].constant;
			float (*in)[4] = runs[0].input;
			const float w = 0.5f + random_float();
			const int least = random_int(65536), most = random_int(65536);
			uint32_t mask = 0;
			memset(c, 0, sizeof(runs[0].constant));
			memset(in, 0, sizeof(runs[0].input));
			for (j = 0; j < 3; j++)
			{
				c[D3D9SC_PS_TEXENV][j]    = random_byte();
				c[D3D9SC_PS_FOGCOLOR][j]  = random_byte();
				c[D3D9SC_PS_BLENDFIXA][j] = random_byte();
				c[D3D9SC_PS_BLENDFIXB][j] = random_byte();
			}
			for (j = 0; j < 4; j++)
			{
				const int m = random_int(3) ? 255 : random_int(256);
				mask |= (uint32_t)m << (8 * j);
				c[D3D9SC_PS_ALPHACOLORREF][j] = (float)(random_int(256) & m);
				in[D9R_KEY(10, 0)][j]         = random_byte();
				in[D9R_KEY(10, 1)][j]         = random_byte();
			}
			d3d9sc_color_mask(c + D3D9SC_PS_ALPHAMASK, mask);
			d3d9sc_depth_range(c[D3D9SC_PS_DEPTHRANGE], least, most);
			c[D3D9SC_PS_STENCILREPLACE][0]  = random_byte();
			c[D3D9SC_PS_FBOTEXSIZE][0]      = 1.0f / 480.0f;
			c[D3D9SC_PS_FBOTEXSIZE][1]      = 1.0f / 272.0f;
			c[D3D9SC_PS_FBOTEXSIZE][2]      = 0.5f / 480.0f;
			c[D3D9SC_PS_FBOTEXSIZE][3]      = 0.5f / 272.0f;
			c[D3D9SC_PS_TEXSIZEOFF][0]      = 0.25f + random_float();
			c[D3D9SC_PS_TEXSIZEOFF][1]      = 0.25f + random_float();
			c[D3D9SC_PS_TEXSIZEOFF][2]      = 0.1f * random_float();
			c[D3D9SC_PS_TEXSIZEOFF][3]      = 0.1f * random_float();
			c[D3D9SC_PS_TEXCLAMP][0]        = 1.0f / 512.0f;
			c[D3D9SC_PS_TEXCLAMP][1]        = 1.0f / 128.0f;
			c[D3D9SC_PS_TEXCLAMP][2]        = 1.0f / c[D3D9SC_PS_TEXSIZEOFF][1];
			c[D3D9SC_PS_TEXCLAMP][3]        = 1.0f / c[D3D9SC_PS_TEXSIZEOFF][0];
			c[D3D9SC_PS_MIPBIAS][0]         = random_float();
			c[D3D9SC_PS_MIPBIAS][2]         = c[D3D9SC_PS_TEXSIZEOFF][1] - c[D3D9SC_PS_TEXCLAMP][1];
			c[D3D9SC_PS_MIPBIAS][3]         = c[D3D9SC_PS_TEXSIZEOFF][0] - c[D3D9SC_PS_TEXCLAMP][0];
			c[D3D9SC_PS_TEXNOALPHAMUL][0]   = (float)random_int(2);
			c[D3D9SC_PS_TEXNOALPHAMUL][1]   = (float)(1 + random_int(2));
			/* (what is under 0 repeats in model 2, and in model 3 is as HLSL's fmod() had it) */
			for (j = 0; j < 2; j++)
				in[D9R_KEY(5, 0)][j] = 2.0f * random_float();
			in[D9R_KEY(5, 0)][2] = 0.5f + random_float();
			in[D9R_KEY(5, 1)][0] = 1.6f * random_float() - 0.3f;
			in[D9R_KEY(5, 2)][0] = (random_int(4) ? 70000.0f * random_float() - 2000.0f : (float)(least + random_int(3))) * w;
			in[D9R_KEY(5, 2)][1] = w;
			runs[0].vpos[0]      = (float)random_int(480);
			runs[0].vpos[1]      = (float)random_int(272);
			in[D9R_KEY(5, 3)][0] = (runs[0].vpos[0] + 0.5f) / 480.0f * w;
			in[D9R_KEY(5, 3)][1] = (runs[0].vpos[1] + 0.5f) / 272.0f * w;
			in[D9R_KEY(5, 3)][3] = w;
			if (!run_both("pixel shader"))
				return;
			if (runs[0].killed != runs[1].killed || runs[0].wrote_depth != runs[1].wrote_depth)
				fail("pixel shader", "one model kills a pixel or writes a depth, the other does not");
			digest = digest_of(digest, (float)runs[0].killed, 1.0f);
			for (k = 0; k < 4 && !runs[0].killed; k++)
			{
				if (!alike(runs[0].target[k], runs[1].target[k], 3.0e-5f))
					fail("pixel shader", "the models give different colors");
				digest = digest_of(digest, runs[0].target[k], 255.0f);
			}
			if (!runs[0].killed && !alike(runs[0].depth, runs[1].depth, 2.0e-7f))
				fail("pixel shader", "the models give different depths");
			digest = digest_of(digest, runs[0].killed ? 0.0f : runs[0].depth, 65535.0f);
		}
	}
	printf("%d pixel shaders of both models: %08x\n", shaders, (unsigned)digest);
	if (digest != DIGEST_PIXEL)
		fail("pixel shaders", "they give something else than they did");
}

static void check_vertices(int shaders)
{
	uint32_t digest = 2166136261u;
	int n, run, k, j;
	random_state = 54321;
	for (n = 0; n < shaders; n++)
	{
		d3d9sc_vertex_desc_t d;
		const int kind = random_int(8);
		memset(&d, 0, sizeof(d));
		d.through     = kind == 0;
		d.transform   = kind > 1;
		d.normal      = random_int(3) > 0;
		d.texcoord    = random_int(3) > 0;
		d.color       = random_int(3) > 0;
		d.flip_normal = random_int(3) == 0;
		d.uv_mode     = (uint8_t)random_int(4);
		d.uv_source   = (uint8_t)random_int(4);
		d.lighting    = random_int(4) > 0;
		d.round_depth = random_int(4) == 0;
		for (j = 0; j < 2; j++)
			d.shade_light[j] = (uint8_t)random_int(4);
		d.material_update = (uint8_t)random_int(8);
		for (j = 0; j < 4; j++)
		{
			d.light[j].enabled     = (uint8_t)random_int(2);
			d.light[j].computation = (uint8_t)random_int(4);
			d.light[j].type        = (uint8_t)random_int(4);
		}
		if (kind)
		{
			d.secondary     = random_int(2) && (d.lighting || !d.transform);
			d.depth_clamp   = random_int(4) == 0;
			d.depth_varying = d.depth_clamp || random_int(4) == 0;
		}
		if (!d3d9sc_vertex(&codes[0], D3D9SC_MODEL_3, &d) || !d3d9sc_vertex(&codes[1], D3D9SC_MODEL_2, &d))
		{
			fail("vertex shader", "not written");
			continue;
		}
		for (run = 0; run < 4; run++)
		{
			float (*c)[4] = runs[0].constant;
			float (*in)[4] = runs[0].input;
			memset(in, 0, sizeof(runs[0].input));
			for (k = 0; k < 256; k++)
				for (j = 0; j < 4; j++)
					c[k][j] = k >= 52 || (k >= 32 && k < 36) || k == 18 ? random_byte() : 2.0f * random_float() - 1.0f;
			for (k = 0; k < 4; k++)
			{
				for (j = 0; j < 3; j++)
					c[D3D9SC_VS_LIGHTATT + k][j] = random_float();
				c[D3D9SC_VS_LIGHTANGLE + k][1] = random_int(3) ? 8.0f * random_float() : 0.0f;
				c[D3D9SC_VS_LIGHTANGLE + k][2] = c[D3D9SC_VS_LIGHTANGLE + k][1] == 0.0f ? 1.0f : 0.0f;
			}
			c[D3D9SC_VS_MATSPECULAR][3] = random_int(3) ? 20.0f * random_float() : 0.0f;
			c[D3D9SC_VS_MATDIFFUSE][3]  = c[D3D9SC_VS_MATSPECULAR][3] == 0.0f ? 1.0f : 0.0f;
			c[D3D9SC_VS_PROJ + 3][3]    = 2.0f + random_float();
			for (j = 0; j < 4; j++)
			{
				in[D9R_KEY(0, 0)][j]  = j == 3 ? d.transform ? 1.0f : 1.0f + random_float() : 2.0f * random_float() - 1.0f;
				in[D9R_KEY(5, 0)][j]  = 3.0f * random_float() - 1.0f;
				in[D9R_KEY(10, 0)][j] = random_byte();
				in[D9R_KEY(10, 1)][j] = random_byte();
				in[D9R_KEY(3, 0)][j]  = random_int(12) ? 2.0f * random_float() - 1.0f : 0.0f;
			}
			if (!run_both("vertex shader"))
				return;
			for (k = 0; k < 176; k++)
				for (j = 0; j < 4; j++)
				{
					if (!((runs[0].written[k] >> j) & 1))
						continue;
					if (!alike(runs[0].output[k][j], runs[1].output[k][j], 1.0e-5f))
						fail("vertex shader", "the models give different vertices");
					digest = digest_of(digest, runs[0].output[k][j], 1024.0f);
				}
		}
	}
	printf("%d vertex shaders of both models: %08x\n", shaders, (unsigned)digest);
	if (digest != DIGEST_VERTEX)
		fail("vertex shaders", "they give something else than they did");
}

/* ---- against whole numbers ---- */

static void check_tests(void)
{
	int n;
	d3d9sc_pixel_desc_t d;
	memset(&d, 0, sizeof(d));
	d.alpha_test = 1;
	d.depth_test = 1;
	for (n = 0; n < 20000; n++)
	{
		const int alpha = random_int(256), mask = random_int(256), ref = random_int(256) & mask, func = 2 + random_int(6);
		const int least = random_int(4) ? random_int(65536) : 0, most = random_int(4) ? random_int(65536) : 65535;
		const float z   = random_int(2) ? (float)(random_int(2) ? least : most) + (float)(random_int(9) - 4) * 0.5f : 65536.0f * random_float();
		const double up = floor(z * 0.5 + 0.5) * 2.0, down = floor(z * 0.5) * 2.0;
		const int value = alpha & mask;
		const int pass  = func == 2 ? value == ref : func == 3 ? value != ref : func == 4 ? value < ref : func == 5 ? value <= ref
			: func == 6 ? value > ref : value >= ref;
		const int inside = !(least > 0 && up < least) && !(most < 65535 && down > most);
		d.alpha_func = (uint8_t)func;
		d3d9sc_pixel(&codes[0], D3D9SC_MODEL_3, &d);
		d3d9sc_pixel(&codes[1], D3D9SC_MODEL_2, &d);
		memset(runs[0].constant, 0, sizeof(runs[0].constant));
		memset(runs[0].input, 0, sizeof(runs[0].input));
		runs[0].constant[D3D9SC_PS_ALPHACOLORREF][3] = (float)ref;
		d3d9sc_color_mask(runs[0].constant + D3D9SC_PS_ALPHAMASK, (uint32_t)mask << 24);
		d3d9sc_depth_range(runs[0].constant[D3D9SC_PS_DEPTHRANGE], least, most);
		runs[0].input[D9R_KEY(10, 0)][3] = (float)alpha / 255.0f;
		runs[0].input[D9R_KEY(5, 2)][0]  = z;
		runs[0].input[D9R_KEY(5, 2)][1]  = 1.0f;
		if (!run_both("tests"))
			return;
		if (runs[0].killed != !(pass && inside) || runs[1].killed != !(pass && inside))
		{
			fail("tests", "a pixel that passes is killed, or the other way round");
			printf("      (alpha %d & %d, function %d, %d; depth %g in %d to %d)\n", alpha, mask, func, ref, z, least, most);
		}
	}
}

static uint32_t texel_pair[2];
static void sample_pair(void *user, unsigned unit, const float *at, float *rgba)
{
	int i;
	(void)user;
	(void)unit;
	for (i = 0; i < 4; i++)
		rgba[i] = (float)((texel_pair[((int)(at[0] * 480.0f)) & 1] >> (8 * i)) & 0xffu) / 255.0f;
}

static const uint8_t channel_bits[3][4] = { { 5, 6, 5, 0 }, { 5, 5, 5, 1 }, { 4, 4, 4, 4 } };

static uint32_t to_8888(uint32_t v, unsigned format)
{
	uint32_t color = 0;
	unsigned i, at = 0;
	for (i = 0; i < 4; i++)
	{
		const unsigned bits = channel_bits[format][i], most = (1u << bits) - 1u;
		color |= (bits ? (((v >> at) & most) * 255u + most / 2u) / most : 255u) << (8 * i);
		at += bits;
	}
	return color;
}

static void check_reinterpret(void)
{
	unsigned from, to, n, m, i;
	for (from = 0; from < 4; from++)
		for (to = 0; to < 4; to++)
		{
			char line[40];
			if (from == to)
				continue;
			sprintf(line, "reinterpret %u %u", from, to);
			for (m = 0; m < 2; m++)
				if (!d3d9sc_utility(&codes[m], m ? D3D9SC_MODEL_2 : D3D9SC_MODEL_3, true, false, line))
					fail(line, "not written");
			for (n = 0; n < 1500; n++)
			{
				const uint32_t v = random_bits() ^ (random_bits() << 9);
				const unsigned half = n & 1;
				uint32_t want;
				memset(runs, 0, sizeof(runs));
				runs[0].constant[0][0] = 480.0f;
				runs[0].constant[0][1] = 272.0f;
				if (from == 3)
				{
					texel_pair[0] = texel_pair[1] = v;
					want = to_8888((v >> (16 * half)) & 0xffffu, to);
					runs[0].input[D9R_KEY(5, 0)][0] = (100.25f + 0.5f * (float)half) / 480.0f;
				}
				else if (to == 3)
				{
					texel_pair[0] = to_8888(v & 0xffffu, from);
					texel_pair[1] = to_8888(v >> 16, from);
					want = v;
					runs[0].input[D9R_KEY(5, 0)][0] = 101.0f / 480.0f;
				}
				else
				{
					texel_pair[0] = texel_pair[1] = to_8888(v & 0xffffu, from);
					want = to_8888(v & 0xffffu, to);
					runs[0].input[D9R_KEY(5, 0)][0] = 0.3f;
				}
				for (m = 0; m < 2; m++)
				{
					if (m)
						memcpy(&runs[1], &runs[0], sizeof(runs[0]));
					runs[m].sample = sample_pair;
					d9r_run(&runs[m], codes[m].words, codes[m].count, 1, NULL, NULL);
					if (runs[m].broken)
					{
						fail(line, runs[m].broken);
						return;
					}
					for (i = 0; i < 4; i++)
						if (fabs(runs[m].target[i] * 255.0f - (float)((want >> (8 * i)) & 0xffu)) > 0.6f)
						{
							fail(line, "another color than the bits are");
							n = 1500;
							break;
						}
				}
			}
		}
}

/* every line there is, held to the rules */
static void check_utilities(void)
{
	static const char *const vertex[] = { "quad", "screen", "preset 0 0", "preset 0 1", "preset 1 0", "preset 1 1" };
	static const char *const pixel[] = { "color", "texture", "texture_swizzled", "texture_alpha", "copy", "rect_to_line", "copy_depth",
		"565_to_depth", "565_to_depth_deswizzle", "stencil", "depth_encode", "depal a 1.000000 0 0.500000 0.000977",
		"depal g 15.995000 32 0.001953 0.032227", "depal_5551_clut8 0.001953 0.000977", "depal_depth_565" };
	static const char *const nothing[] = { "", "nothing", "depal", "depal r 1", "reinterpret 1", "quad" };
	unsigned i, bgra;
	for (i = 0; i < sizeof(vertex) / sizeof(vertex[0]); i++)
		for (bgra = 0; bgra < 2; bgra++)
		{
			if (!d3d9sc_utility(&codes[0], D3D9SC_MODEL_3, false, bgra != 0, vertex[i])
				|| !d3d9sc_utility(&codes[1], D3D9SC_MODEL_2, false, bgra != 0, vertex[i]))
				fail(vertex[i], "not written");
			run_both(vertex[i]);
		}
	for (i = 0; i < sizeof(pixel) / sizeof(pixel[0]); i++)
	{
		if (!d3d9sc_utility(&codes[0], D3D9SC_MODEL_3, true, false, pixel[i]) || !d3d9sc_utility(&codes[1], D3D9SC_MODEL_2, true, false, pixel[i]))
			fail(pixel[i], "not written");
		run_both(pixel[i]);
	}
	for (i = 0; i < sizeof(nothing) / sizeof(nothing[0]); i++)
		if (d3d9sc_utility(&codes[0], D3D9SC_MODEL_3, true, false, nothing[i]))
			fail(nothing[i], "a shader of a line that names none");
}

int main(void)
{
	if (d3d9sc_pick_model(0xfffe0300u, 0xffff0300u) != D3D9SC_MODEL_3 || d3d9sc_pick_model(0xfffe0300u, 0xffff0200u) != D3D9SC_MODEL_2
		|| d3d9sc_pick_model(0xfffe0200u, 0xffff0201u) != D3D9SC_MODEL_2 || d3d9sc_pick_model(0xfffe0200u, 0xffff0104u) != D3D9SC_MODEL_NONE)
		fail("the device", "another model than its versions are");
	check_pixel_lengths();
	check_vertex_lengths();
	check_pixels(20000);
	check_vertices(12000);
	check_tests();
	check_reinterpret();
	check_utilities();
	printf(failures ? "%u failures\n" : "Direct3D 9 shaders: all as they should be.\n", failures);
	return failures != 0;
}
