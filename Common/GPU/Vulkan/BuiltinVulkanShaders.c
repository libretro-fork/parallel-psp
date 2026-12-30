/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */

#include <retro_posix_source.h>

#include <stdio.h>
#include <string.h>

#include <encodings/crc32.h>
#include <encodings/deflate.h>
#include <encodings/xxh64.h>

#include "Common/GPU/Vulkan/BuiltinVulkanShaders.h"

typedef struct {
	u32 id;
	u32 word;  /* the one with its value */
} BuiltinSpecialization;

typedef struct {
	u32 stage;
	/* What the source is found by: its XXH64 and length, with all constants 0 and LF line ends */
	u32 hash_high;
	u32 hash_low;
	u32 length;
	const u8 *compressed;
	size_t compressed_size;
	u32 words;
	const BuiltinSpecialization *specs;
	int spec_count;
} BuiltinShader;

/* The sources are there to read, and for the tools. They don't go into the core. */
#define SOURCE(text)
#include "Common/GPU/Vulkan/BuiltinShaders.inl"

#define BUILTIN_SHADERS (sizeof(builtinShaders) / sizeof(builtinShaders[0]))

/* NULL if there isn't a number that fits */
static const char *read_u32(const char *text, u32 *value)
{
	const char *start = text;

	for (*value = 0; *text >= '0' && *text <= '9'; text++)
	{
		const u32 digit = *text - '0';

		if (*value > (0xFFFFFFFF - digit) / 10)
			return NULL;
		*value = *value * 10 + digit;
	}
	return text != start ? text : NULL;
}

/* Where the value of a constant's declaration is, and what comes after it. False if it isn't one of the core's. */
static bool read_spec(const char *text, u32 *id, u32 *value, const char **begin, const char **end)
{
	static const char prefix[] = "layout(constant_id = ";
	char middle[48];
	int len;

	if (strncmp(text, prefix, sizeof(prefix) - 1) != 0 || !(text = read_u32(text + sizeof(prefix) - 1, id)))
		return false;
	len = snprintf(middle, sizeof(middle), ") const uint psp_spec_%u = ", (unsigned)*id);
	if (strncmp(text, middle, len) != 0)
		return false;
	*begin = text + len;
	*end   = read_u32(*begin, value);
	return *end && !strncmp(*end, "u;", 2);
}

bool builtin_shader_find(u32 stage, const char *source, builtin_shader_match_t *match)
{
	/* All that the source declares */
	u32 ids[BUILTIN_SHADER_MAX_SPECS];
	u32 values[BUILTIN_SHADER_MAX_SPECS];
	int declared     = 0;
	size_t length    = 0;
	const char *from = source;
	const char *text = source;
	const char *begin, *end;
	xxh64_state_t state;
	uint64_t hash;
	int i, j;
	u32 k;

	if (!source)
		return false;

	xxh64_reset(&state, 0);
	while (*text)
	{
		if (text[0] == '\r' && text[1] == '\n')
		{
			xxh64_update(&state, from, text - from);
			length += text - from;
			from    = ++text;
		}
		else if (*text == 'l' && declared < BUILTIN_SHADER_MAX_SPECS && read_spec(text, &ids[declared], &values[declared], &begin, &end))
		{
			xxh64_update(&state, from, begin - from);
			xxh64_update(&state, "0", 1);
			length += begin - from + 1;
			from    = end;
			text    = end;
			declared++;
		}
		else
			text++;
	}
	xxh64_update(&state, from, text - from);
	length += text - from;
	hash    = xxh64_digest(&state);

	for (k = 0; k < BUILTIN_SHADERS; k++)
		if (builtinShaders[k].stage == stage && builtinShaders[k].hash_low == (u32)hash
			&& builtinShaders[k].hash_high == (u32)(hash >> 32) && builtinShaders[k].length == length)
			break;
	if (k == BUILTIN_SHADERS)
		return false;

	match->index      = k;
	match->words      = builtinShaders[k].words;
	match->spec_count = builtinShaders[k].spec_count;
	for (i = 0; i < match->spec_count; i++)
	{
		for (j = 0; j < declared && ids[j] != builtinShaders[k].specs[i].id; j++)
			;
		if (j == declared)
			return false;
		match->specs[i].id    = ids[j];
		match->specs[i].value = values[j];
	}
	return true;
}

bool builtin_shader_read(const builtin_shader_match_t *match, u32 *words)
{
	const BuiltinShader *shader = &builtinShaders[match->index];
	void *decoder               = rinflate_new(-15);
	size_t read = 0, wrote = 0;
	int result, i;
	u32 k;

	if (!decoder)
		return false;
	/* The spare word is for the decoder to get to the final block marker even when its last byte is the last of the
	 * shader. */
	rinflate_set_in(decoder, shader->compressed, shader->compressed_size);
	rinflate_set_out(decoder, (uint8_t *)words, (shader->words + 1) * sizeof(u32));
	result = rinflate_process(decoder, &read, &wrote);
	rinflate_free(decoder);
	if (result != RDEFLATE_PROCESS_END || read != shader->compressed_size || wrote != shader->words * sizeof(u32))
		return false;

	/* The other byte order */
	if (words[0] == 0x03022307)
		for (k = 0; k < shader->words; k++)
			words[k] = (words[k] >> 24) | ((words[k] >> 8) & 0xFF00) | ((words[k] << 8) & 0xFF0000) | (words[k] << 24);

	for (i = 0; i < match->spec_count; i++)
		words[shader->specs[i].word] = match->specs[i].value;
	return true;
}

u32 builtin_shader_count(void)
{
	return (u32)BUILTIN_SHADERS;
}

u32 builtin_shader_stage(u32 index)
{
	return index < BUILTIN_SHADERS ? builtinShaders[index].stage : 0;
}

u32 builtin_shader_bank_crc(void)
{
	u32 crc = 0;
	size_t i;

	for (i = 0; i < BUILTIN_SHADERS; i++)
		crc = encoding_crc32(crc, builtinShaders[i].compressed, builtinShaders[i].compressed_size);
	return crc;
}
