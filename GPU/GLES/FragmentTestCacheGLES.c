/* Copyright (c) 2015- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <retro_posix_source.h>

#include <string.h>

#include <array/rbuf.h>

#include "GPU/GLES/GPU_GLES.h"

#include "Common/MemoryUtil.h"
#include "GPU/GPUState.h"

enum
{
	/* These are small, let's give them plenty of frames. */
	OLD_AGE = 307,
	DECIMATION_INTERVAL = 113
};

void gl_tests_init(gl_tests_t *t, DrawContext *draw)
{
	t->render = (gl_render_manager_t *)(uintptr_t)draw_native(draw, DRAW_NATIVE_RENDER_MANAGER);
}

void gl_tests_clear(gl_tests_t *t)
{
	size_t i;

	for (i = 0; i < RBUF_LEN(t->tests); i++)
		glr_delete(t->render, t->tests[i].texture);
	RBUF_CLEAR(t->tests);
	t->last = NULL;
}

void gl_tests_free(gl_tests_t *t)
{
	gl_tests_clear(t);
	RBUF_FREE(t->tests);
}

void gl_tests_begin_frame(gl_tests_t *t)
{
	size_t i = 0;

	t->last = NULL;
	if (--t->decimation > 0)
		return;
	t->decimation = DECIMATION_INTERVAL;
	while (i < RBUF_LEN(t->tests))
		if (t->tests[i].lastFrame + OLD_AGE < gpuStats.totals.numFlips)
		{
			glr_delete(t->render, t->tests[i].texture);
			t->tests[i] = RBUF_POP(t->tests);
		}
		else
			i++;
}

static bool passes(GEComparison func, int value, int ref)
{
	switch (func)
	{
	case GE_COMP_NEVER:
		return false;
	case GE_COMP_EQUAL:
		return value == ref;
	case GE_COMP_NOTEQUAL:
		return value != ref;
	case GE_COMP_LESS:
		return value < ref;
	case GE_COMP_LEQUAL:
		return value <= ref;
	case GE_COMP_GREATER:
		return value > ref;
	case GE_COMP_GEQUAL:
		return value >= ref;
	default:
		return true;
	}
}

/* For each value of each channel, whether it passes: the color test for the first three, the alpha test for the last.
 * TODO: Might it be better to use GL_ALPHA for simple textures? */
static glr_texture_t *create_texture(gl_tests_t *t)
{
	const u32 refs = gstate_color_test_ref() | ((u32)gstate_alpha_test_ref() << 24);
	const u32 masks = gstate_color_test_mask() | ((u32)gstate_alpha_test_mask() << 24);
	glr_texture_t *texture;
	bool owned;
	u8 *data;

	int value, i;
	data = glr_upload_memory(t->render, 256 * 4, &owned);

	if (!data)
		return NULL;
	for (i = 0; i < 4; i++)
	{
		const bool tested = i < 3 ? gstate_is_color_test_enabled() : gstate_is_alpha_test_enabled();
		const GEComparison func = !tested ? GE_COMP_ALWAYS : (i < 3 ? gstate_color_test_function() : gstate_alpha_test_function());
		const int mask = (masks >> (i * 8)) & 0xFF;
		const int ref = (refs >> (i * 8)) & mask;

		for (value = 0; value < 256; value++)
			data[value * 4 + i] = passes(func, value & mask, ref) ? 0xFF : 0;
	}
	texture = glr_create_texture(t->render, GL_TEXTURE_2D, 256, 1, 1, 1);
	if (texture)
		glr_texture_image(t->render, texture, 0, 256, 1, 1, DATA_FORMAT_R8G8B8A8_UNORM, data, owned);
	else if (owned)
		FreeAlignedMemory(data);
	return texture;
}

void gl_tests_bind(gl_tests_t *t, int slot)
{
	const bool alpha = gstate_is_alpha_test_enabled() && !IsAlphaTestAgainstZero() && !IsAlphaTestTriviallyTrue();
	const bool color = gstate_is_color_test_enabled() && !IsColorTestAgainstZero() && !IsColorTestTriviallyTrue();
	gl_test_t test;
	size_t i;

	if (!alpha && !color)
	{
		/* Common case: testing against zero.  Just skip it, faster not to bind anything. */
		return;
	}
	memset(&test, 0, sizeof(test));
	if (gstate_is_alpha_test_enabled())
		test.alpha = gstate.alphatest;
	if (gstate_is_color_test_enabled())
	{
		test.colorRefFunc = gstate_color_test_function() | (gstate_color_test_ref() << 8);
		test.colorMask = gstate_color_test_mask();
	}
	test.lastFrame = gpuStats.totals.numFlips;

	for (i = 0; i < RBUF_LEN(t->tests); i++)
	{
		gl_test_t *known = &t->tests[i];

		if (known->alpha != test.alpha || known->colorRefFunc != test.colorRefFunc || known->colorMask != test.colorMask)
			continue;
		known->lastFrame = test.lastFrame;
		if (known->texture != t->last)
			glr_bind_texture(t->render, slot, known->texture);
		t->last = known->texture;
		return;
	}

	test.texture = create_texture(t);
	if (!test.texture)
		return;
	RBUF_PUSH(t->tests, test);
	if (RBUF_LEN(t->tests) == i)
	{
		glr_delete(t->render, test.texture);
		return;
	}
	t->last = test.texture;
	glr_bind_texture(t->render, slot, test.texture);
	/* We only need to do this once for the texture. */
	glr_set_sampler(t->render, slot, GL_CLAMP_TO_EDGE, GL_CLAMP_TO_EDGE, GL_NEAREST, GL_NEAREST, 0.0f);
}
