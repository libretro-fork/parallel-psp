/* Copyright (c) 2012- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* What the shader generators write is GLSL that a compiler takes, and fits where the core puts it. That of Direct3D is
 * in its shader banks. The compiler is a development tool, glslangValidator: without it on the PATH only the sizes are
 * looked at. */

#include <stdlib.h>

#include <streams/file_stream.h>

#include "Common/CommonFuncs.h"
#include "Common/GPU/PresetShaders.h"
#include "GPU/Common/DepalettizeShaderCommon.h"
#include "GPU/Common/Draw2DShaders.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/GPUStateUtils.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "unittest/UnitTest.h"

#define NUM_LANGUAGES 3
#define MOST_CODE 32768

static const ShaderLanguage languages[NUM_LANGUAGES] = { GLSL_VULKAN, GLSL_3xx, GLSL_1xx };
static char code[65536];

static uint32_t rng_state = 0x23E866ED;

static uint64_t random_id(void)
{
	const uint64_t high = test_random(&rng_state);

	return high << 32 | test_random(&rng_state);
}

/* The code compiles, and is below that size. It is shown if not. */
static bool compiles(ShaderLanguage language, ShaderStage stage, size_t most, const char *what, int index)
{
	const char *file = stage == SHADER_STAGE_VERTEX ? "unittest_shader.vert" : "unittest_shader.frag";
	char command[128];
	bool ok;

	sprintf(command, "glslangValidator %s %s > unittest_shader.log", language == GLSL_VULKAN ? "-V -o unittest_shader.spv" : "", file);
	ok = strlen(code) < most && filestream_write_file(file, code, (int64_t)strlen(code)) && system(command) == 0;
	remove(file);
	remove("unittest_shader.spv");
	if (!ok)
	{
		size_t size;
		uint8_t *log = test_read("unittest_shader.log", &size);

		printf("%s shader %d in language %d is %d bytes long, or wrong:\n\n%s\n%s\n", what, index, language, (int)strlen(code), code, (const char *)log);
		free(log);
	}
	remove("unittest_shader.log");
	return ok;
}

static bool test_reinterpret(const ShaderLanguageDesc *desc, ShaderLanguage language)
{
	static const GEBufferFormat formats[3] = { GE_FORMAT_565, GE_FORMAT_5551, GE_FORMAT_4444 };
	int from, to;

	for (from = 0; from < 3; from++)
		for (to = 0; to < 3; to++)
		{
			shader_writer_t writer;
			Draw2DPipelineInfo info;

			if (from == to)
				continue;  /* useless shader! */
			shader_writer_init(&writer, code, desc, SHADER_STAGE_FRAGMENT, NULL, 0, 0);
			GenerateReinterpretFragmentShader(&writer, formats[from], formats[to], &info);
			RET(compiles(language, SHADER_STAGE_FRAGMENT, 8192, "Reinterpret fragment", from * 3 + to));
		}
	return true;
}

static bool test_stencil(const ShaderLanguageDesc *desc, ShaderLanguage language)
{
	/* Only use export on Vulkan, because GLSL_3xx is ES which doesn't support stencil export. */
	int use_export;

	for (use_export = 0; use_export <= (language == GLSL_VULKAN); use_export++)
	{
		GenerateStencilFs(code, desc, 0, use_export == 1);
		RET(compiles(language, SHADER_STAGE_FRAGMENT, 8192, "Stencil fragment", use_export));
	}
	GenerateStencilVs(code, desc);
	return compiles(language, SHADER_STAGE_VERTEX, 8192, "Stencil vertex", 0);
}

static bool test_depal(const ShaderLanguageDesc *desc, ShaderLanguage language)
{
	int i;

	for (i = 0; i < DEPAL_SHADERS; i++)
	{
		shader_writer_t writer;

		if (!depal_shader_exists(language, (DepalShader)i))
			continue;
		shader_writer_init(&writer, code, desc, SHADER_STAGE_FRAGMENT, NULL, 0, 0);
		GenerateDepalFs(&writer, (DepalShader)i);
		RET(compiles(language, SHADER_STAGE_FRAGMENT, 8192, "Depal", i));
	}
	return true;
}

/* Shaders of random IDs. The generators refuse some of them: there are invalid combinations of bits. */
static bool test_vertex_shaders(void)
{
	int i, l, count = 0;

	for (i = 0; i < 700; i++)
	{
		VShaderID id = random_id();

		/* If mode is through, we won't do hardware transform. */
		if (shader_id_bit(id, VS_BIT_IS_THROUGH))
			shader_id_set_bit(&id, VS_BIT_USE_HW_TRANSFORM, 0);
		if (shader_id_bit(id, VS_BIT_VERTEX_RANGE_CULLING))
			continue;
		for (l = 0; l < NUM_LANGUAGES; l++)
		{
			ShaderLanguageDesc desc;
			uint32_t flags, attributes;
			uint64_t uniforms;

			shader_language_init(&desc, languages[l]);
			if (GenerateVertexShader(id, code, &desc, 0, &attributes, &uniforms, &flags, false))
				continue;
			RET(compiles(languages[l], SHADER_STAGE_VERTEX, MOST_CODE, "Vertex", i));
			count++;
		}
	}
	return count > 50;
}

static bool test_fragment_shaders(void)
{
	int i, l, count = 0;

	for (i = 0; i < 300; i++)
	{
		FShaderID id = random_id();

		if (shader_id_bits(id, FS_BIT_STENCIL_TO_ALPHA, 2) == REPLACE_ALPHA_DUALSOURCE)
			continue;
		shader_id_set_bit(&id, FS_BIT_NO_DEPTH_CANNOT_DISCARD_STENCIL, false);
		for (l = 0; l < NUM_LANGUAGES; l++)
		{
			ShaderLanguageDesc desc;
			uint32_t flags;
			uint64_t uniforms;

			shader_language_init(&desc, languages[l]);
			if (GenerateFragmentShader(id, code, &desc, 0, &uniforms, &flags, false))
				continue;
			RET(compiles(languages[l], SHADER_STAGE_FRAGMENT, MOST_CODE, "Fragment", i));
			count++;
		}
	}
	return count > 50;
}

/* Nothing checks the size while a shader is written, so what is written has to fit where the core has it put. */
static bool test_sizes(ShaderLanguage language)
{
	ShaderLanguageDesc desc;
	shader_writer_t writer;
	int i;

	shader_language_init(&desc, language);
	memset(desc.driverInfo, 'x', sizeof(desc.driverInfo) - 1);

	shader_writer_init(&writer, code, &desc, SHADER_STAGE_FRAGMENT, NULL, 0, 0);
	GenerateDepthDownloadFs(&writer);
	EXPECT_TRUE(strlen(code) < READBACK_SHADER_SIZE);
	shader_writer_init(&writer, code, &desc, SHADER_STAGE_VERTEX, NULL, 0, 0);
	GenerateDepthDownloadVs(&writer);
	EXPECT_TRUE(strlen(code) < READBACK_SHADER_SIZE);
	GenerateStencilFs(code, &desc, ~0u, true);
	EXPECT_TRUE(strlen(code) < READBACK_SHADER_SIZE);
	GenerateStencilVs(code, &desc);
	EXPECT_TRUE(strlen(code) < READBACK_SHADER_SIZE);
	shader_writer_init(&writer, code, &desc, SHADER_STAGE_VERTEX, NULL, 0, 0);
	GenerateDraw2DVS(&writer);
	EXPECT_TRUE(strlen(code) < READBACK_SHADER_SIZE);
	for (i = 0; i < VS_MAX_PRESET; i++)
	{
		GeneratePresetVs(code, &desc, (VertexShaderPreset)i, true);
		EXPECT_TRUE(strlen(code) < PRESET_SHADER_SIZE);
	}
	for (i = 0; i < FS_MAX_PRESET; i++)
	{
		GeneratePresetFs(code, &desc, (FragmentShaderPreset)i);
		EXPECT_TRUE(strlen(code) < PRESET_SHADER_SIZE);
	}
	return true;
}

bool TestShaderGenerators(void)
{
	int l;

	RET(test_sizes(HLSL_D3D11));
	for (l = 0; l < NUM_LANGUAGES; l++)
		RET(test_sizes(languages[l]));
	l = system("glslangValidator --version > unittest_shader.log 2>&1");
	remove("unittest_shader.log");
	if (l != 0)
	{
		printf("SKIP: no glslangValidator\n");
		return true;
	}
	for (l = 0; l < NUM_LANGUAGES; l++)
	{
		ShaderLanguageDesc desc;

		shader_language_init(&desc, languages[l]);
		RET(test_depal(&desc, languages[l]));
		/* OpenGL 2 has neither of these. */
		if (languages[l] != GLSL_1xx)
			RET(test_stencil(&desc, languages[l]) && test_reinterpret(&desc, languages[l]));
	}
	return test_fragment_shaders() && test_vertex_shaders();
}
