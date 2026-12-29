/* The software renderer's jitted pixel and sampler functions against the ones in C they stand in
 * for, called through the same function pointer types the rasterizer calls them through, so with
 * the compiler's own calling convention. Windows builds without __vectorcall (MinGW GCC) pass the
 * vector color argument by reference, and the jitted code read it from an XMM register that held
 * garbage: wrong colors and crashes in every game (libretro-fork/parallel-psp#1). The outputs
 * must match exactly for random function IDs, colors, textures and framebuffer contents. */
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "Common/CPUDetect.h"
#include "Common/Data/Random/Rng.h"
#include "Core/Config.h"
#include "GPU/GPUState.h"
#include "GPU/Software/BinManager.h"
#include "GPU/Software/DrawPixel.h"
#include "GPU/Software/Rasterizer.h"
#include "GPU/Software/Sampler.h"

static int samplerJitted, pixelJitted;
static uint32_t rngState = 0x2545F491u;
static uint32_t Next() {
	rngState ^= rngState << 13;
	rngState ^= rngState >> 17;
	rngState ^= rngState << 5;
	return rngState;
}

static v4s RandomColor() {
	return v4s_set(Next() & 255, Next() & 255, Next() & 255, Next() & 255);
}

/* A consistent ID, as compute_sampler_id() would make, for textures of up to 512 by 512 */
static void RandomSampler(SamplerID *id, const u8 *clut, uint16_t *bufw) {
	static const u8 bits[] = { 16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8 };
	memset(id, 0, sizeof(*id));
	id->fullKey = Next();
	id->texfmt = Next() % 11;
	id->texFunc = Next() % 5;
	id->hasInvalidPtr = false;
	id->overReadSafe = false;
	id->linear = false;
	id->fetch = false;
	id->width0Shift = Next() % 10;
	id->height0Shift = Next() % 10;
	const bool dxt = id->texfmt >= GE_TFMT_DXT1;
	if (id->texfmt < GE_TFMT_CLUT4 || dxt) {
		id->clutfmt = 0;
		id->hasClutMask = false;
		id->hasClutShift = false;
		id->hasClutOffset = false;
	}
	if (dxt)
		id->swizzle = false;
	if (!id->hasAnyMips || !(id->texfmt == GE_TFMT_CLUT4 || (id->texfmt == GE_TFMT_CLUT8 && id->clutfmt != GE_CMODE_32BIT_ABGR8888)))
		id->useSharedClut = true;
	id->cached.clut = clut;
	id->cached.texBlendColor = Next() & 0xFFFFFF;
	id->cached.clutFormat = id->clutfmt | (id->hasClutShift ? (Next() & 31) << 2 : 0) |
		(id->hasClutMask ? Next() & 255 : 255) << 8 | (id->hasClutOffset ? (Next() & 31) << 16 : 0);
	id->useStandardBufw = true;
	for (int l = 0; l < 8; l++) {
		const int w = 1 << (id->width0Shift > (unsigned)l ? id->width0Shift - l : 0);
		const int h = 1 << (id->height0Shift > (unsigned)l ? id->height0Shift - l : 0);
		const int least = 128 / bits[id->texfmt];
		id->cached.sizes[l].w = w;
		id->cached.sizes[l].h = h;
		bufw[l] = w < least ? least : w;
		if (dxt && bufw[l] != w && (l == 0 || id->hasAnyMips))
			id->useStandardBufw = false;
	}
}

/* Returns the number of IDs whose jitted function disagreed, or -1 when nothing was jitted. That's enough of them for
 * the jit to be cleared in between, as in a longer game. */
static int TestSampler(BinManager *binner) {
	enum { LEVELS = 8, TEXBYTES = 512 * 512 * 4 };
	static u8 tex[LEVELS][TEXBYTES];
	static u8 clut[4096];
	u8 *tptr[LEVELS];
	uint16_t bufw[LEVELS];
	for (int l = 0; l < LEVELS; l++) {
		for (int i = 0; i < TEXBYTES; i++)
			tex[l][i] = (u8)Next();
		tptr[l] = tex[l];
	}
	for (int i = 0; i < (int)sizeof(clut); i++)
		clut[i] = (u8)Next();

	int bad = 0, jitted = 0;
	for (int n = 0; n < 6000; n++) {
		SamplerID id;
		char desc[SOFT_DESC_SIZE];
		RandomSampler(&id, clut, bufw);
		describe_sampler_id(&id, desc, sizeof(desc));

		for (int linear = 0; linear < 2; linear++) {
			g_Config.bSoftwareRenderingJit = true;
			sample_func_t j = linear ? sampler_linear_func(&id, binner) : sampler_nearest_func(&id, binner);
			g_Config.bSoftwareRenderingJit = false;
			sample_func_t c = linear ? sampler_linear_func(&id, binner) : sampler_nearest_func(&id, binner);
			if (j == c)
				continue;
			jitted++;
			bool differs = false;
			for (int k = 0; k < 16; k++) {
				const float s = (float)(int)(Next() & 0x3FFFF) / 65536.0f - 1.0f, t = (float)(int)(Next() & 0x3FFFF) / 65536.0f - 1.0f;
				const v4s prim = RandomColor();
				const int level = id.hasAnyMips ? Next() % 3 : 0, levelFrac = id.hasAnyMips ? Next() & 15 : 0;
				int a[4], b[4];
				v4s_store(a, j(s, t, prim, tptr + level, bufw + level, level, levelFrac, &id));
				v4s_store(b, c(s, t, prim, tptr + level, bufw + level, level, levelFrac, &id));
				if (memcmp(a, b, sizeof(a)) != 0)
					differs = true;
			}
			if (differs) {
				if (bad < 5)
					printf("  sampler %s %s differs\n", linear ? "linear" : "nearest", desc);
				bad++;
			}
		}
	}
	samplerJitted = jitted;
	return jitted ? bad : -1;
}

static int TestPixel(BinManager *binner) {
	enum { W = 64, H = 4 };
	static u32 fbJit[W * H], fbCpp[W * H];
	static u16 zbJit[W * H], zbCpp[W * H];

	int bad = 0, jitted = 0;
	for (int n = 0; n < 2000; ) {
		/* A random GE state, and the ID the renderer would draw it with. */
		for (int c = 0; c < 256; c++)
			gstate.cmdmem[c] = ((u32)c << 24) | (Next() & 0xFFFFFF);
		gstate.cmdmem[GE_CMD_FRAMEBUFWIDTH] = (GE_CMD_FRAMEBUFWIDTH << 24) | W;
		gstate.cmdmem[GE_CMD_ZBUFWIDTH] = (GE_CMD_ZBUFWIDTH << 24) | W;
		PixelFuncID id;
		compute_pixel_func_id(&id);
		n++;

		g_Config.bSoftwareRenderingJit = true;
		pixel_func_t j = pixel_func(&id, binner);
		const pixel_func_t c = pixel_func_generic(&id);
		if (j == c)
			continue;
		jitted++;

		for (int i = 0; i < W * H; i++) {
			fbJit[i] = fbCpp[i] = Next();
			zbJit[i] = zbCpp[i] = (u16)Next();
		}
		for (int k = 0; k < 32; k++) {
			const int x = Next() % W, y = Next() % H, z = Next() & 0xFFFF, fog = Next() & 255;
			const v4s color = RandomColor();
			fb.as32 = fbJit;
			depthbuf.as16 = zbJit;
			j(x, y, z, fog, color, &id);
			fb.as32 = fbCpp;
			depthbuf.as16 = zbCpp;
			c(x, y, z, fog, color, &id);
		}
		if (memcmp(fbJit, fbCpp, sizeof(fbJit)) != 0 || memcmp(zbJit, zbCpp, sizeof(zbJit)) != 0) {
			if (bad < 5) {
				char desc[SOFT_DESC_SIZE];
				describe_pixel_func_id(&id, desc, sizeof(desc));
				printf("  pixel %s differs\n", desc);
			}
			bad++;
		}
	}
	pixelJitted = jitted;
	return jitted ? bad : -1;
}

int main() {
	cpu_info_detect();
	pixel_jit_init();
	sampler_jit_init();
	BinManager *binner = binner_create();

	const int sampler = TestSampler(binner);
	const int pixel = TestPixel(binner);
	binner_free(binner);
	printf("softjitabitest: sampler %d of %d differ, pixel %d of %d differ (-1: no jit here): %s\n",
		sampler, samplerJitted, pixel, pixelJitted, sampler > 0 || pixel > 0 ? "FAIL" : "ok");

	sampler_jit_free();
	pixel_jit_free();
	return sampler > 0 || pixel > 0 ? 1 : 0;
}
