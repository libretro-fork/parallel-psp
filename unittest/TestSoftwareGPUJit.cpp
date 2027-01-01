// Copyright (c) 2022- PPSSPP Project.

// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, version 2.0 or later versions.

// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License 2.0 for more details.

// A copy of the GPL 2.0 should have been included with the program.
// If not, see http://www.gnu.org/licenses/

// Official git repository and contact information can be found at
// https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/.

#include "Common/Log.h"
#include "Common/Data/Random/Rng.h"
#include "unittest/StringUtils.h"
#include "Core/Config.h"
#include "GPU/Software/BinManager.h"
#include "GPU/Software/DrawPixel.h"
#include "GPU/Software/Sampler.h"
#include "GPU/Software/SoftGpu.h"

static bool TestSamplerJit() {
#if PPSSPP_ARCH(AMD64)
	sampler_jit_init();
	BinManager *binner = binner_create();

	GMRng rng;
	int successes = 0;
	int count = 3000;
	bool header = false;

	u8 **tptr = new u8 *[8];
	uint16_t *bufw = new uint16_t[8];
	u8 *clut = new u8[1024];
	memset(clut, 0, 1024);

	for (int i = 0; i < 8; ++i) {
		tptr[i] = new u8[1024 * 1024 * 4];
		memset(tptr[i], 0, 1024 * 1024 * 4);
		bufw[i] = 1;
	}

	for (int i = 0; i < count; ) {
		SamplerID id;
		memset(&id, 0, sizeof(id));
		id.fullKey = rng.R32();
		// Textures with an invalid level address are left to the generic samplers.
		id.hasInvalidPtr = false;
		id.cached.clut = clut;

		for (int i = 0; i < 8; ++i) {
			id.cached.sizes[i].w = 1;
			id.cached.sizes[i].h = 1;
		}

		char desc[SOFT_DESC_SIZE];
		describe_sampler_id(&id, desc, sizeof(desc));
		if (!strncmp(desc, "INVALID", 7))
			continue;
		i++;

		sample_func_t linearFunc = sampler_linear_func(&id, binner);
		sample_func_t nearestFunc = sampler_nearest_func(&id, binner);
		fetch_func_t fetchFunc = sampler_fetch_func(&id, binner);
		// Those that aren't compiled
		SamplerID invalidID = id;
		invalidID.hasInvalidPtr = true;
		const bool linearOK = linearFunc != sampler_linear_func(&invalidID, binner);
		const bool nearestOK = nearestFunc != sampler_nearest_func(&invalidID, binner);
		const bool fetchOK = fetchFunc != sampler_fetch_func(&invalidID, binner);
		if (linearOK && nearestOK && fetchOK) {
			successes++;
		} else {
			if (!header)
				printf("Failed sampler funcs:\n");
			header = true;
			printf(" * %s (L:%d, N:%d, F:%d)\n", desc, linearOK, nearestOK, fetchOK);
			continue;
		}

		// Try running each to make sure they don't trivially crash.
		const auto primArg = v4s_splat(127);
		linearFunc(0.0f, 0.0f, primArg, tptr, bufw, 1, 7, &id);
		nearestFunc(0.0f, 0.0f, primArg, tptr, bufw, 1, 7, &id);
		fetchFunc(0, 0, tptr[0], bufw[0], 1, &id);
	}

	if (successes < count)
		printf("SamplerFunc success: %d / %d\n", successes, count);

	for (int i = 0; i < 8; ++i) {
		delete [] tptr[i];
	}
	delete [] tptr;
	delete [] bufw;
	delete [] clut;

	binner_free(binner);
	sampler_jit_free();
	return successes == count && !HitAnyAsserts();
#else
	// Don't test sampler jit, not supported.
	return true;
#endif
}

static bool TestPixelJit() {
#if PPSSPP_ARCH(AMD64)
	pixel_jit_init();
	BinManager *binner = binner_create();

	GMRng rng;
	int successes = 0;
	int count = 3000;
	bool header = false;

	u32 *fb_data = new u32[512 * 2];
	u16 *zb_data = new u16[512 * 2];
	fb.as32 = fb_data;
	depthbuf.as16 = zb_data;
	memset(fb_data, 0, sizeof(u32) * 512 * 2);
	memset(zb_data, 0, sizeof(u16) * 512 * 2);

	for (int i = 0; i < count; ) {
		PixelFuncID id;
		memset(&id, 0, sizeof(id));
		id.fullKey = (uint64_t)rng.R32() | ((uint64_t)rng.R32() << 32);

		char desc[SOFT_DESC_SIZE];
		describe_pixel_func_id(&id, desc, sizeof(desc));
		if (!strncmp(desc, "INVALID", 7))
			continue;
		// Factors that can be negative are left to the generic functions.
		if (id.alphaBlend && (id.alphaBlendSrc == PIXEL_BLEND_DOUBLEINVSRCALPHA || id.alphaBlendSrc == PIXEL_BLEND_DOUBLEINVDSTALPHA ||
			id.alphaBlendDst == PIXEL_BLEND_DOUBLEINVSRCALPHA || id.alphaBlendDst == PIXEL_BLEND_DOUBLEINVDSTALPHA))
			continue;
		i++;

		pixel_func_t func = pixel_func(&id, binner);
		pixel_func_t genericFunc = pixel_func_generic(&id);
		if (func != genericFunc) {
			successes++;
		} else {
			if (!header)
				printf("Failed pixel funcs:\n");
			header = true;
			printf(" * %s\n", desc);
		}

		// Try running it to make sure it doesn't trivially crash.
		func(0, 0, 1000, 255, v4s_splat(127), &id);
	}

	if (successes < count)
		printf("PixelFunc success: %d / %d\n", successes, count);

	delete [] fb_data;
	delete [] zb_data;
	binner_free(binner);
	pixel_jit_free();
	return successes == count && !HitAnyAsserts();
#else
	// Not yet supported
	return true;
#endif
}

bool TestSoftwareGPUJit() {
	g_Config.bSoftwareRenderingJit = true;
	ResetHitAnyAsserts();

	if (!TestSamplerJit()) {
		return false;
	}

	if (!TestPixelJit()) {
		return false;
	}

	return true;
}
