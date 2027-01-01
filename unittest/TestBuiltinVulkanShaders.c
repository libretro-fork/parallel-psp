/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later
 * The Vulkan shaders that are checked in: the core's generators and assets all have theirs. */

#include <stdlib.h>

#include <compat/strl.h>
#include <string/stdstring.h>

#include "Common/CommonFuncs.h"
#include "Common/Data/Format/IniRead.h"
#include "Common/File/VFS/Asset.h"
#include "Common/GPU/ShaderWriter.h"
#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"
#include "GPU/Common/DepalettizeShaderCommon.h"
#include "GPU/Common/Draw2D.h"
#include "GPU/Common/FragmentShaderGenerator.h"
#include "GPU/Common/ShaderId.h"
#include "GPU/Common/VertexShaderGenerator.h"
#include "GPU/Vulkan/GPU_Vulkan.h"
#include "unittest/UnitTest.h"

#define MOST_WORDS 262144

/* The last one that was found */
static uint32_t words[MOST_WORDS + 1];
static uint32_t num_words;

static uint64_t random_state;

static uint64_t next_random(void)
{
	random_state ^= random_state << 13;
	random_state ^= random_state >> 7;
	random_state ^= random_state << 17;
	return random_state;
}

static bool lookup(VkShaderStageFlagBits stage, const char *source)
{
	builtin_shader_match_t match;
	if (!builtin_shader_find(stage, source, &match) || match.words > MOST_WORDS)
		return false;
	num_words = match.words;
	return builtin_shader_read(&match, words);
}

static bool check_builtin(VkShaderStageFlagBits stage, const char *source)
{
	static char edited[65536];
	const VkShaderStageFlagBits other = stage == VK_SHADER_STAGE_VERTEX_BIT ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
	builtin_shader_match_t match;
	EXPECT_TRUE(lookup(stage, source));
	EXPECT_TRUE(num_words >= 5 && words[0] == 0x07230203);
	/* A different stage or edited source must never receive a binary compiled for the original. */
	EXPECT_FALSE(builtin_shader_find(other, source, &match));
	EXPECT_TRUE(strlen(source) + 2 <= sizeof(edited));
	strcpy(edited, source);
	strcat(edited, "\n");
	EXPECT_FALSE(builtin_shader_find(stage, edited, &match));
	EXPECT_FALSE(builtin_shader_find(stage, NULL, &match));
	return true;
}

bool TestBuiltinVulkanShaders(void)
{
	ShaderLanguageDesc language;
	char source[16384];
	int i;

	static void (*const generators[])(shader_writer_t *, Draw2DPipelineInfo *) = {
		GenerateDraw2DCopyColorFs, GenerateDraw2DCopyColorRect2LinFs, GenerateDraw2DCopyDepthFs,
		GenerateDraw2DEncodeDepthFs, GenerateDraw2D565ToDepthFs, GenerateDraw2D565ToDepthDeswizzleFs
	};
	shader_language_init(&language, GLSL_VULKAN);
	{
		shader_writer_t writer;
		shader_writer_init(&writer, source, &language, SHADER_STAGE_VERTEX, NULL, 0, 0);
		GenerateDraw2DVS(&writer);
		RET(check_builtin(VK_SHADER_STAGE_VERTEX_BIT, source));
	}
	for (i = 0; i < ARRAY_SIZE(generators); i++)
	{
		shader_writer_t writer;
		Draw2DPipelineInfo info;
		shader_writer_init(&writer, source, &language, SHADER_STAGE_FRAGMENT, NULL, 0, 0);
		generators[i](&writer, &info);
		RET(check_builtin(VK_SHADER_STAGE_FRAGMENT_BIT, source));
	}
	return true;
}

/* The source with the line ends of Windows, which assets can arrive with. To be freed */
static char *with_crlf(const char *source)
{
	char *text = (char *)test_alloc(strlen(source) * 2 + 1), *to = text;
	for (; *source; source++)
	{
		if (source[0] == '\r' && source[1] == '\n')
			continue;
		if (*source == '\n')
			*to++ = '\r';
		*to++ = *source;
	}
	return text;
}

static bool check_asset(const char *file, bool wrap)
{
	static uint32_t original[MOST_WORDS];
	char path[300];
	size_t size = 0;
	u8 *data;
	char *source, *crlf;
	bool ok;
	strlcpy(path, "shaders/", sizeof(path));
	strlcat(path, file, sizeof(path));
	data = asset_read(path, &size);
	EXPECT_TRUE(data != NULL);
	source = (char *)test_alloc(size + 1);
	memcpy(source, data, size);
	asset_free(data);
	if (wrap)
	{
		char *wrapped = vk_scaler_source(source);
		free(source);
		source = wrapped;
	}
	ok = check_builtin(VK_SHADER_STAGE_COMPUTE_BIT, source) && num_words <= MOST_WORDS;
	if (ok)
	{
		const uint32_t count = num_words;
		memcpy(original, words, count * sizeof(uint32_t));
		crlf = with_crlf(source);
		ok = lookup(VK_SHADER_STAGE_COMPUTE_BIT, crlf) && num_words == count && !memcmp(words, original, count * sizeof(uint32_t));
		free(crlf);
	}
	free(source);
	EXPECT_TRUE(ok);
	return true;
}

static bool check_texture_shaders(const char *manifest, int *checked)
{
	static const char *const keys[] = { "Compute", "Compute2", "Compute3", "Compute4" };
	char files[4][256];
	ini_reader_t line;
	ini_start(&line, manifest);
	while (ini_next(&line))
	{
		int count = 0;
		int i;

		if (!string_is_equal_noncase(line.key, "Type") || !string_is_equal_noncase(line.value, "texture"))
			continue;
		for (i = 0; i < 4; i++)
		{
			if (ini_get(manifest, line.section, keys[i], files[count], sizeof(files[0])))
				count++;
		}
		EXPECT_TRUE(count > 0);
		for (i = 0; i < count; i++)
		{
			RET(check_asset(files[i], count == 1));
			(*checked)++;
		}
	}
	return true;
}

/* Keep this tied to the same manifest and upload wrapper as the core, so a
 * newly shipped scaler cannot silently regress to runtime compilation. */
bool TestBuiltinTextureShaders(void)
{
	size_t size = 0;
	int checked = 0;
	u8 *manifest;
	bool ok;
	asset_set_directory("assets");
	manifest = asset_read("shaders/defaultshaders.ini", &size);
	EXPECT_TRUE(manifest != NULL);
	ok = check_texture_shaders((const char *)manifest, &checked);
	asset_free(manifest);
	return ok && checked >= 14;
}

/* The module has one specialization constant, 100, whose default is which shader it is. */
static bool check_depal_default(uint32_t shader)
{
	uint32_t id = 0, pos, count;
	int ids = 0, literals = 0;
	for (pos = 5; pos < num_words; pos += count)
	{
		count = words[pos] >> 16;
		EXPECT_TRUE(count != 0 && count <= num_words - pos);
		if ((words[pos] & 0xFFFF) == 71 && count == 4 && words[pos + 2] == 1)
		{
			EXPECT_TRUE(words[pos + 3] == 100);
			id = words[pos + 1];
			ids++;
		}
	}
	EXPECT_EQ_INT(ids, 1);
	for (pos = 5; pos < num_words; pos += words[pos] >> 16)
	{
		if (words[pos] == (4 << 16 | 50) && words[pos + 2] == id)
		{
			EXPECT_TRUE(words[pos + 3] == shader);
			literals++;
		}
	}
	EXPECT_EQ_INT(literals, 1);
	return true;
}

bool TestBuiltinDepalShaders(void)
{
	static const char needle[] = "psp_spec_100 = ";
	static char source[16384], edited[16384 + 16];
	builtin_shader_match_t match;
	ShaderLanguageDesc language;
	char *value, *end;
	int stereo;

	shader_language_init(&language, GLSL_VULKAN);
	for (stereo = 0; stereo < 2; ++stereo)
	{
		uint32_t shader;

		for (shader = 0; shader < DEPAL_SHADERS; ++shader)
		{
			shader_writer_t writer;
			shader_writer_init(&writer, source, &language, SHADER_STAGE_FRAGMENT, NULL, 0, stereo ? SHADER_WRITER_FS_AUTO_STEREO : 0);
			GenerateDepalFs(&writer, (DepalShader)shader);
			RET(check_builtin(VK_SHADER_STAGE_FRAGMENT_BIT, source));
			RET(check_depal_default(shader));
		}
	}
	/* A constant that does not fit is refused. */
	value = strstr(source, needle);
	EXPECT_TRUE(value != NULL);
	value += sizeof(needle) - 1;
	end = strchr(value, 'u');
	EXPECT_TRUE(end != NULL);
	memcpy(edited, source, value - source);
	strcpy(edited + (value - source), "4294967296");
	strcat(edited, end);
	EXPECT_FALSE(builtin_shader_find(VK_SHADER_STAGE_FRAGMENT_BIT, edited, &match) && builtin_shader_read(&match, words));
	return true;
}

/* OpDecorate RelaxedPrecision would allow unrelated host FP16 rounding. Of the last one that was found */
static bool check_full_precision(void)
{
	uint32_t pos, count;
	for (pos = 5; pos < num_words; pos += count)
	{
		count = words[pos] >> 16;
		EXPECT_TRUE(count && count <= num_words - pos);
		EXPECT_FALSE((words[pos] & 0xFFFF) == 71 && count >= 3 && words[pos + 2] == 0);
	}
	return true;
}

static bool check_vertex_shaders(void)
{
	static char reference[32768], source[32768];
	ShaderLanguageDesc language;
	int n;

	shader_language_init(&language, GLSL_VULKAN);
	random_state = 0x123456789abcdefULL;
	for (n = 0; n < 1024; ++n)
	{
		VShaderID id = next_random() & ((1ULL << 52) - 1);
		uint32_t useFlags, bugs, attributes, referenceAttributes, flags, referenceFlags;
		uint64_t uniforms, referenceUniforms;

		shader_id_set_bit(&id, VS_BIT_USE_HW_TRANSFORM, n & 1);
		shader_id_set_bit(&id, VS_BIT_IS_THROUGH, !(n & 1) && (n % 3 == 0));
		useFlags = 0;
		if (n & 2)
			useFlags |= GPU_USE_CLIP_DISTANCE;
		if (n & 4)
			useFlags |= GPU_USE_CULL_DISTANCE;
		if (n & 8)
			useFlags |= GPU_ROUND_DEPTH_TO_16BIT;
		if (n & 16)
			useFlags |= GPU_USE_PRE_ROTATION;
		if (n & 32)
			useFlags |= GPU_USE_NONBUFFERED_FLIP;
		gstate_c_set_use_flags(useFlags);
		bugs = 0;
		if (n % 7 == 0)
			bugs |= GPU_BUG_BROKEN_NAN_IN_CONDITIONAL;
		if (n % 11 == 0)
			bugs |= GPU_BUG_MALI_CONSTANT_LOAD_BUG;
		if (n % 13 == 0)
			bugs |= GPU_BUG_BROKEN_FLAT_IN_SHADER;
		EXPECT_TRUE(GenerateVertexShader(id, reference, &language, bugs, &referenceAttributes, &referenceUniforms, &referenceFlags, false) == NULL);
		EXPECT_TRUE(GenerateVertexShader(id, source, &language, bugs, &attributes, &uniforms, &flags, true) == NULL);
		EXPECT_TRUE(attributes == referenceAttributes && uniforms == referenceUniforms && flags == referenceFlags);
		EXPECT_TRUE(((flags & VERTEX_SHADER_MULTI_VIEW) != 0) == shader_id_bit(id, VS_BIT_SIMPLE_STEREO));
		RET(check_builtin(VK_SHADER_STAGE_VERTEX_BIT, source));
		RET(check_full_precision());
	}
	return true;
}

static bool check_fragment_shaders(void)
{
	static char reference[32768], source[32768];
	ShaderLanguageDesc language;
	int accepted, n, variant, from;

	shader_language_init(&language, GLSL_VULKAN);
	random_state = 0xabcdef123456789ULL;
	accepted = 0;
	for (n = 0; n < 2048; ++n)
	{
		FShaderID id = next_random() & ((1ULL << 62) - 1);
		uint32_t bugs, flags, referenceFlags;
		uint64_t uniforms, referenceUniforms;

		shader_id_set_bit(&id, FS_BIT_USE_FRAMEBUFFER_FETCH, false);
		gstate_c_set_use_flags(n & 1 ? GPU_ROUND_FRAGMENT_DEPTH_TO_16BIT : 0);
		bugs = 0;
		if (n % 13 == 0)
			bugs |= GPU_BUG_BROKEN_FLAT_IN_SHADER;
		if (GenerateFragmentShader(id, reference, &language, bugs, &referenceUniforms, &referenceFlags, false))
			continue;
		EXPECT_TRUE(GenerateFragmentShader(id, source, &language, bugs, &uniforms, &flags, true) == NULL);
		EXPECT_TRUE(uniforms == referenceUniforms && flags == referenceFlags);
		RET(check_builtin(VK_SHADER_STAGE_FRAGMENT_BIT, source));
		RET(check_full_precision());
		++accepted;
	}
	EXPECT_TRUE(accepted > 128);
	for (variant = 0; variant < 4; ++variant)
	{
		uint32_t bugs = 0;
		if (variant & 1)
			bugs |= GPU_BUG_NO_DEPTH_CANNOT_DISCARD_STENCIL_MALI;
		GenerateStencilFs(source, &language, bugs, (variant & 2) != 0);
		RET(check_builtin(VK_SHADER_STAGE_FRAGMENT_BIT, source));
	}
	GenerateStencilVs(source, &language);
	RET(check_builtin(VK_SHADER_STAGE_VERTEX_BIT, source));
	for (from = 0; from < 4; ++from)
	{
		int to;

		for (to = 0; to < 4; ++to)
		{
			int stereo;

			if (from == to)
				continue;
			for (stereo = 0; stereo < 2; ++stereo)
			{
				shader_writer_t writer;
				Draw2DPipelineInfo info;

				shader_writer_init(&writer, source, &language, SHADER_STAGE_FRAGMENT, NULL, 0, stereo ? SHADER_WRITER_FS_AUTO_STEREO : 0);
				GenerateReinterpretFragmentShader(&writer, (GEBufferFormat)from, (GEBufferFormat)to, &info);
				RET(check_builtin(VK_SHADER_STAGE_FRAGMENT_BIT, source));
			}
		}
	}
	return true;
}

/* The generators go by what the renderer can do. */
static bool with_use_flags(bool (*check)(void))
{
	const uint32_t saved = gstate_c_use_flags();
	const bool ok = check();
	gstate_c_set_use_flags(saved);
	return ok;
}

bool TestBuiltinGameVertexShaders(void) { return with_use_flags(check_vertex_shaders); }
bool TestBuiltinGameFragmentShaders(void) { return with_use_flags(check_fragment_shaders); }
