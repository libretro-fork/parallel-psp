/* Copyright (c) 2022- PPSSPP Project. */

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

#include "ppsspp_config.h"

#include "Core/Config.h"
#include "GPU/Software/BinManager.h"
#include "GPU/Software/DrawPixel.h"
#include "GPU/Software/Sampler.h"
#include "GPU/Software/SoftGpu.h"
#include "unittest/UnitTest.h"

static bool TestSamplerJit(void)
{
#if PPSSPP_ARCH(AMD64)
	BinManager *binner;
	u8 *texture = (u8 *)test_alloc(1024 * 1024 * 4);

	uint32_t rng = 0x23E866ED;
	int successes = 0;
	int count = 3000;
	bool header = false;

	static u8 clut[1024];
	const u8 *tptr[8];
	uint16_t bufw[8];
	int i;

	sampler_jit_init();
	binner = binner_create();
	for (i = 0; i < 8; ++i)
	{
		tptr[i] = texture;
		bufw[i] = 1;
	}

	for (i = 0; i < count; )
	{
		SamplerID id;
		int l;
		char desc[SOFT_DESC_SIZE];
		sample_func_t linearFunc, nearestFunc;
		fetch_func_t fetchFunc;
		SamplerID invalidID;
		bool linearOK, nearestOK, fetchOK;
		v4s primArg;

		memset(&id, 0, sizeof(id));
		id.fullKey = test_random(&rng);
		/* Textures with an invalid level address are left to the generic samplers. */
		id.hasInvalidPtr = false;
		id.cached.clut = clut;

		for (l = 0; l < 8; ++l)
		{
			id.cached.sizes[l].w = 1;
			id.cached.sizes[l].h = 1;
		}

		describe_sampler_id(&id, desc, sizeof(desc));
		if (!strncmp(desc, "INVALID", 7))
			continue;
		i++;

		linearFunc = sampler_linear_func(&id, binner);
		nearestFunc = sampler_nearest_func(&id, binner);
		fetchFunc = sampler_fetch_func(&id, binner);
		/* Those that aren't compiled */
		invalidID = id;
		invalidID.hasInvalidPtr = true;
		linearOK = linearFunc != sampler_linear_func(&invalidID, binner);
		nearestOK = nearestFunc != sampler_nearest_func(&invalidID, binner);
		fetchOK = fetchFunc != sampler_fetch_func(&invalidID, binner);
		if (linearOK && nearestOK && fetchOK)
		{
			successes++;
		}
		else
		{
			if (!header)
				printf("Failed sampler funcs:\n");
			header = true;
			printf(" * %s (L:%d, N:%d, F:%d)\n", desc, linearOK, nearestOK, fetchOK);
			continue;
		}

		/* Try running each to make sure they don't trivially crash. */
		primArg = v4s_splat(127);
		linearFunc(0.0f, 0.0f, primArg, tptr, bufw, 1, 7, &id);
		nearestFunc(0.0f, 0.0f, primArg, tptr, bufw, 1, 7, &id);
		fetchFunc(0, 0, tptr[0], bufw[0], 1, &id);
	}

	if (successes < count)
		printf("SamplerFunc success: %d / %d\n", successes, count);

	free(texture);

	binner_free(binner);
	sampler_jit_free();
	return successes == count;
#else
	/* Don't test sampler jit, not supported. */
	return true;
#endif
}

static bool TestPixelJit(void)
{
#if PPSSPP_ARCH(AMD64)
	BinManager *binner;

	uint32_t rng = 0x23E866ED;
	int successes = 0;
	int count = 3000;
	bool header = false;

	static u32 fb_data[512 * 2];
	static u16 zb_data[512 * 2];
	int i;

	pixel_jit_init();
	binner = binner_create();
	fb.as32 = fb_data;
	depthbuf.as16 = zb_data;

	for (i = 0; i < count; )
	{
		PixelFuncID id;
		char desc[SOFT_DESC_SIZE];
		pixel_func_t func, genericFunc;

		memset(&id, 0, sizeof(id));
		id.fullKey = (uint64_t)test_random(&rng) | ((uint64_t)test_random(&rng) << 32);

		describe_pixel_func_id(&id, desc, sizeof(desc));
		if (!strncmp(desc, "INVALID", 7))
			continue;
		/* Factors that can be negative are left to the generic functions. */
		if (id.alphaBlend && (id.alphaBlendSrc == PIXEL_BLEND_DOUBLEINVSRCALPHA || id.alphaBlendSrc == PIXEL_BLEND_DOUBLEINVDSTALPHA ||
			id.alphaBlendDst == PIXEL_BLEND_DOUBLEINVSRCALPHA || id.alphaBlendDst == PIXEL_BLEND_DOUBLEINVDSTALPHA))
			continue;
		i++;

		func = pixel_func(&id, binner);
		genericFunc = pixel_func_generic(&id);
		if (func != genericFunc)
		{
			successes++;
		}
		else
		{
			if (!header)
				printf("Failed pixel funcs:\n");
			header = true;
			printf(" * %s\n", desc);
		}

		/* Try running it to make sure it doesn't trivially crash. */
		func(0, 0, 1000, 255, v4s_splat(127), &id);
	}

	if (successes < count)
		printf("PixelFunc success: %d / %d\n", successes, count);

	binner_free(binner);
	pixel_jit_free();
	return successes == count;
#else
	/* Not yet supported */
	return true;
#endif
}

bool TestSoftwareGPUJit(void)
{
	g_Config.bSoftwareRenderingJit = true;
	return TestSamplerJit() && TestPixelJit();
}
