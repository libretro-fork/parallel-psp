/* Copyright (c) 2012- PPSSPP Project. */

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

/* Correctness and speed of the Media Engine's colour conversion, which is the hottest thing in
 * video playback once sceMpeg runs the real mpeg.prx - sceMpegBaseCscAvc sits at the top of a
 * profile of a movie.
 *
 * The correctness half is a reference implementation written out longhand, so an optimized
 * MpegCscRange has something to be wrong against that isn't itself. The speed half reports
 * megapixels per second for a 480x272 frame, the size a PSP movie actually is. */

#include <stdio.h>
#include <string.h>

#include "Common/CommonFuncs.h"
#include "Common/CommonTypes.h"
#include "Core/HLE/sceMpegbase.h"
#include "Core/HLE/sceVideocodec.h"
#include "GPU/ge_constants.h"

#include "unittest/UnitTest.h"

/* The conversion, spelled out. Deliberately the slowest, most obvious thing that could work: it is
 * here to disagree with MpegCscRange when MpegCscRange is wrong, so it must not share any of its
 * cleverness. */
static u32 ReferencePixel(int y, int cbv, int crv, int pixelMode)
{
	const int c = y - 16, d = cbv - 128, e = crv - 128;
	int r = (298 * c + 409 * e + 128) >> 8;
	int g = (298 * c - 100 * d - 208 * e + 128) >> 8;
	int b = (298 * c + 516 * d + 128) >> 8;
	r = r < 0 ? 0 : (r > 255 ? 255 : r);
	g = g < 0 ? 0 : (g > 255 ? 255 : g);
	b = b < 0 ? 0 : (b > 255 ? 255 : b);
	/* Alpha zero, matching the hardware - see the note in sceMpegbase.c. */
	switch (pixelMode)
	{
	case GE_CMODE_16BIT_BGR5650:
		return ((b >> 3) << 11) | ((g >> 2) << 5) | (r >> 3);
	case GE_CMODE_16BIT_ABGR5551:
		return ((b >> 3) << 10) | ((g >> 3) << 5) | (r >> 3);
	case GE_CMODE_16BIT_ABGR4444:
		return ((b >> 4) << 8) | ((g >> 4) << 4) | (r >> 4);
	default:
		return (b << 16) | (g << 8) | r;
	}
}

static void ReferenceCscRange(u8 *dest, int destStride, int pixelMode,
	const u8 *luma, const u8 *cb, const u8 *cr, int width,
	int rangeX, int rangeY, int rangeWidth, int rangeHeight)
{
	const int bpp = pixelMode == GE_CMODE_32BIT_ABGR8888 ? 4 : 2;
	const int width2 = width >> 1;
	int y;

	for (y = 0; y < rangeHeight; y++)
	{
		int x;

		for (x = 0; x < rangeWidth; x++)
		{
			const int sx = rangeX + x, sy = rangeY + y;
			const int ci = (sy >> 1) * width2 + (sx >> 1);
			const u32 pixel = ReferencePixel(luma[sy * width + sx], cb[ci], cr[ci], pixelMode);
			u8 *out = dest + (y * destStride + x) * bpp;
			if (bpp == 4)
			{
				memcpy(out, &pixel, 4);
			}
			else
			{
				const u16 p16 = (u16)pixel;
				memcpy(out, &p16, 2);
			}
		}
	}
}

/* A frame with something in every direction: a gradient so neighbouring pixels differ, plus values
 * that drive the conversion past both ends of the 0..255 clamp, since that is where an optimized
 * version is most likely to disagree. */
typedef struct test_frame
{
	int width, height;
	u8 *luma, *cb, *cr;
} test_frame_t;

/* The eight buffers the Media Engine would have produced, laid out as UntileYCbCr expects. */
typedef struct tiled_frame
{
	u8 *src[8];
	int sizes[8];
} tiled_frame_t;

static size_t frame_size(int w, int h) { return (size_t)w * h + (size_t)(w / 2) * (h / 2) * 2; }

/* Its planes one after the other, all of them fill */
static test_frame_t new_frame(int w, int h, int fill)
{
	test_frame_t f;
	f.width = w;
	f.height = h;
	f.luma = (u8 *)test_alloc(frame_size(w, h));
	f.cb = f.luma + (size_t)w * h;
	f.cr = f.cb + (size_t)(w / 2) * (h / 2);
	memset(f.luma, fill, frame_size(w, h));
	return f;
}

static test_frame_t new_test_frame(int w, int h)
{
	test_frame_t f = new_frame(w, h, 0);
	int y;

	for (y = 0; y < h; y++)
	{
		int x;

		for (x = 0; x < w; x++)
			f.luma[(size_t)y * w + x] = (u8)((x * 3 + y * 5) & 0xFF);
	}
	for (y = 0; y < h / 2; y++)
	{
		int x;

		for (x = 0; x < w / 2; x++)
		{
			const size_t i = (size_t)y * (w / 2) + x;
			f.cb[i] = (u8)((x * 7 + y * 2) & 0xFF);
			f.cr[i] = (u8)((x * 2 + y * 11) & 0xFF);
		}
	}
	return f;
}

/* The contents do not matter for speed and the de-tiling is a pure shuffle, so any pattern will do -
 * but make it vary so a broken copy is visible. */
static tiled_frame_t new_tiled(int width, int height)
{
	tiled_frame_t t;
	int i;

	VideocodecFrameBufferLayout(width, height, t.sizes, NULL);
	for (i = 0; i < 8; i++)
	{
		int j;

		t.src[i] = t.sizes[i] > 0 ? (u8 *)test_alloc(t.sizes[i]) : NULL;
		for (j = 0; j < t.sizes[i]; j++)
			t.src[i][j] = (u8)((j * 7 + i * 31) & 0xFF);
	}
	return t;
}

static void free_tiled(tiled_frame_t *t)
{
	int i;

	for (i = 0; i < 8; i++)
		free(t->src[i]);
}

/* The same of a frame, sample by sample from the description of the layout. */
static tiled_frame_t tile_frame(const test_frame_t *frame)
{
	tiled_frame_t t = new_tiled(frame->width, frame->height);
	int y;

	for (y = 0; y < frame->height; y++)
	{
		int x;

		for (x = 0; x < frame->width; x++)
		{
			const int buffer = ((x / 16) & 1) + (y & 1) * 2;
			t.src[buffer][((x / 32) * (frame->height / 2) + y / 2) * 16 + (x & 15)] = frame->luma[(size_t)y * frame->width + x];
		}
	}
	for (y = 0; y < frame->height / 2; y++)
	{
		int x;

		for (x = 0; x < frame->width / 2; x++)
		{
			const int buffer = 4 + ((x / 8) & 1) + (y & 1) * 2;
			const int at = ((x / 16) * (frame->height / 4) + y / 2) * 16 + (x & 7) * 2;
			t.src[buffer][at] = frame->cb[(size_t)y * (frame->width / 2) + x];
			t.src[buffer][at + 1] = frame->cr[(size_t)y * (frame->width / 2) + x];
		}
	}
	return t;
}

/* From planes, and from the Media Engine's buffers. */
static void MpegCscRange(u8 *dest, int destStride, int pixelMode, const test_frame_t *frame, const tiled_frame_t *tiled,
	int x, int y, int width, int height)
{
	MpegCscPlanes(dest, destStride, pixelMode, frame->luma, frame->width, frame->cb, frame->cr,
		frame->width / 2, x, y, width, height);
}

static void MpegCscTiledRange(u8 *dest, int destStride, int pixelMode, const test_frame_t *frame, const tiled_frame_t *tiled,
	int x, int y, int width, int height)
{
	MpegCscTiled(dest, destStride, pixelMode, (const u8 *const *)tiled->src, frame->width, frame->height, x, y, width, height);
}

static void MpegCscUntiled(u8 *dest, int destStride, int pixelMode, const test_frame_t *frame, const tiled_frame_t *tiled,
	int x, int y, int width, int height)
{
	static test_frame_t planes;
	if (!planes.luma)
		planes = new_frame(frame->width, frame->height, 0);
	UntileYCbCr(planes.luma, planes.cb, planes.cr, (const u8 *const *)tiled->src, tiled->sizes, frame->width, frame->height);
	MpegCscRange(dest, destStride, pixelMode, &planes, tiled, x, y, width, height);
}

static const int pixelModes[4] = {
	GE_CMODE_16BIT_BGR5650,
	GE_CMODE_16BIT_ABGR5551,
	GE_CMODE_16BIT_ABGR4444,
	GE_CMODE_32BIT_ABGR8888,
};

static const char *PixelModeName(int mode)
{
	switch (mode)
	{
	case GE_CMODE_16BIT_BGR5650:
		return "5650";
	case GE_CMODE_16BIT_ABGR5551:
		return "5551";
	case GE_CMODE_16BIT_ABGR4444:
		return "4444";
	default:
		return "8888";
	}
}

static bool CompareAgainstReference(const test_frame_t *frame, const tiled_frame_t *tiled, int pixelMode,
	int rangeX, int rangeY, int rangeWidth, int rangeHeight, int destStride)
{
	const int bpp = pixelMode == GE_CMODE_32BIT_ABGR8888 ? 4 : 2;
	/* Padded, and prefilled with a value neither implementation would write, so that writing
	 * outside the range - or short of it - is a failure rather than a coincidence. */
	const size_t destSize = (size_t)(rangeHeight + 2) * destStride * bpp;
	u8 *got = (u8 *)test_alloc(destSize), *want = (u8 *)test_alloc(destSize);
	bool same = true;
	int impl;

	memset(want, 0xCD, destSize);
	ReferenceCscRange(want, destStride, pixelMode, frame->luma, frame->cb,
		frame->cr, frame->width, rangeX, rangeY, rangeWidth, rangeHeight);
	/* From planes and from tiles, it must be the reference to the bit. */
	for (impl = 0; impl < 2 && same; impl++)
	{
		size_t i;

		memset(got, 0xCD, destSize);
		(impl ? MpegCscTiledRange : MpegCscRange)(got, destStride, pixelMode, frame, tiled,
			rangeX, rangeY, rangeWidth, rangeHeight);
		for (i = 0; i < destSize && same; i++)
		{
			if (got[i] != want[i])
			{
				printf("  %s %s %dx%d at %d,%d stride %d: byte %d is %02x, should be %02x\n",
					impl ? "tiled" : "planes", PixelModeName(pixelMode), rangeWidth, rangeHeight,
					rangeX, rangeY, destStride, (int)i, got[i], want[i]);
				same = false;
			}
		}
	}
	free(got);
	free(want);
	return same;
}

typedef void (*CscFunc)(u8 *dest, int destStride, int pixelMode, const test_frame_t *frame, const tiled_frame_t *tiled,
	int x, int y, int width, int height);

/* What one of them is timed with */
typedef struct csc_call
{
	CscFunc fn;
	int pixelMode;
	u8 *dest;
	const test_frame_t *frame;
	const tiled_frame_t *tiled;
} csc_call_t;

static void call_csc(void *arg)
{
	const csc_call_t *c = (const csc_call_t *)arg;
	c->fn(c->dest, 512, c->pixelMode, c->frame, c->tiled, 0, 0, c->frame->width, c->frame->height);
}

/* Long enough to swamp the clock's own resolution, short enough not to pad the test run. */
static double csc_speed(csc_call_t *c, CscFunc fn)
{
	c->fn = fn;
	return calls_per_second(call_csc, c, 0.2, 4) * c->frame->width * c->frame->height / 1000000.0;
}

/* The de-tiling as it was originally written, straight from the description of the layout: bounds
 * checked per pixel, chroma pulled apart one byte at a time. Kept as the thing UntileYCbCr has to
 * agree with, and as something to measure it against. */
static void ReferenceUntile(u8 *luma, u8 *cb, u8 *cr, const u8 *const src[8], const int sizes[8],
	int width, int height)
{
	const int width2 = width >> 1, height2 = height >> 1;
	const int *ySize = sizes;
	const int *cSize = sizes + 4;
	int b;

	for (b = 0; b < 4; b++)
	{
		int xOffset, yStart, j, bandX;

		if (!src[b])
		{
			continue;
		}
		xOffset = (b & 1) ? 16 : 0;
		yStart = (b >> 1) ? 1 : 0;
		j = 0;
		for (bandX = xOffset; bandX < width; bandX += 32)
		{
			const int run = width - bandX < 16 ? width - bandX : 16;
			int row;

			for (row = yStart; row < height; row += 2, j += 16)
			{
				if (run <= 0 || j + run > ySize[b])
				{
					continue;
				}
				memcpy(luma + (size_t)row * width + bandX, src[b] + j, run);
			}
		}
	}
	for (b = 0; b < 4; b++)
	{
		int xOffset, yStart, j, bandX;

		if (!src[b + 4])
		{
			continue;
		}
		xOffset = (b & 1) ? 8 : 0;
		yStart = (b >> 1) ? 1 : 0;
		j = 0;
		for (bandX = xOffset; bandX < width2; bandX += 16)
		{
			int row;

			for (row = yStart; row < height2; row += 2)
			{
				int k;

				for (k = 0; k < 8; k++, j += 2)
				{
					const int x = bandX + k;
					size_t i;

					if (x >= width2 || j + 1 >= cSize[b])
					{
						continue;
					}
					i = (size_t)row * width2 + x;
					cb[i] = src[b + 4][j];
					cr[i] = src[b + 4][j + 1];
				}
			}
		}
	}
}

typedef void (*UntileFunc)(u8 *luma, u8 *cb, u8 *cr, const u8 *const src[8], const int sizes[8], int width, int height);

typedef struct untile_call
{
	UntileFunc fn;
	test_frame_t planes;
	tiled_frame_t tiled;
} untile_call_t;

static void call_untile(void *arg)
{
	untile_call_t *c = (untile_call_t *)arg;
	c->fn(c->planes.luma, c->planes.cb, c->planes.cr, (const u8 *const *)c->tiled.src, c->tiled.sizes, c->planes.width, c->planes.height);
}

static double untile_speed(untile_call_t *c, UntileFunc fn)
{
	c->fn = fn;
	return calls_per_second(call_untile, c, 0.2, 4) * c->planes.width * c->planes.height / 1000000.0;
}

static bool check_untile(int w, int h)
{
	const size_t size = frame_size(w, h);
	tiled_frame_t tiled = new_tiled(w, h);
	test_frame_t got = new_frame(w, h, 0xCD), want = new_frame(w, h, 0xCD);
	size_t untouched = 0, i;
	UntileYCbCr(got.luma, got.cb, got.cr, (const u8 *const *)tiled.src, tiled.sizes, w, h);
	ReferenceUntile(want.luma, want.cb, want.cr, (const u8 *const *)tiled.src, tiled.sizes, w, h);
	EXPECT_TRUE(!memcmp(got.luma, want.luma, size));
	/* Nothing left at the fill value: the de-tiling covers every byte of a frame, which is
	 * what lets the caller skip clearing the planes first. A real frame could contain the
	 * fill byte by chance, so this is looking for whole rows left behind, not exact cover. */
	for (i = 0; i < size; i++)
	{
		if (got.luma[i] == 0xCD)
			untouched++;
	}
	EXPECT_TRUE(untouched < size / 100);
	free_tiled(&tiled);
	free(got.luma);
	free(want.luma);
	return true;
}

static double ms_per_frame(double mps) { return 480.0 * 272.0 / mps / 1000.0; }

bool TestMpegCsc(void)
{
	test_frame_t frame;
	tiled_frame_t tiled;
	untile_call_t untile;
	csc_call_t csc;
	double mps, refMps;
	int m;

	static const struct { int x, y, width, height, stride; } ranges[] = {
		/* A whole frame, which is what sceMpegBaseCscAvc asks for. */
		{ 0, 0, 480, 272, 512 },
		/* Partial ranges, as sceMpegBaseCscAvcRange asks for. Odd offsets and sizes on purpose:
		 * chroma is half resolution, so an odd left edge starts mid-chroma-sample, and an odd
		 * width leaves a pixel that a two-at-a-time inner loop would have to handle separately. */
		{ 16, 16, 64, 32, 512 },
		{ 1, 1, 63, 31, 512 },
		{ 33, 7, 17, 5, 128 },
		/* A range reaching the far edge, where reading one sample too far would go off the frame. */
		{ 464, 256, 16, 16, 64 },
		/* One pixel, one row, one column. */
		{ 5, 9, 1, 1, 16 },
		{ 0, 100, 480, 1, 512 },
		{ 100, 0, 1, 272, 16 }
	};
	/* The size a PSP movie is, so the speed below is the speed that matters. */
	frame = new_test_frame(480, 272);
	tiled = tile_frame(&frame);
	for (m = 0; m < ARRAY_SIZE(pixelModes); m++)
	{
		int i;

		for (i = 0; i < ARRAY_SIZE(ranges); i++)
			EXPECT_TRUE(CompareAgainstReference(&frame, &tiled, pixelModes[m], ranges[i].x, ranges[i].y, ranges[i].width, ranges[i].height, ranges[i].stride));
	}

	/* De-tiling, which runs once per frame ahead of the conversion. Odd frame sizes as well as the
	 * real one: the guards in there are about buffers that don't divide evenly into bands, which is
	 * the only thing that makes them fire. */
	EXPECT_TRUE(check_untile(480, 272) && check_untile(64, 32) && check_untile(48, 16));
	untile.planes = new_frame(480, 272, 0);
	untile.tiled = tiled;
	mps = untile_speed(&untile, UntileYCbCr);
	refMps = untile_speed(&untile, ReferenceUntile);
	printf("UntileYCbCr, 480x272: %6.1f MPix/s (%5.2f ms/frame), was %6.1f (%5.2f ms)\n",
		mps, ms_per_frame(mps), refMps, ms_per_frame(refMps));

	csc.dest = (u8 *)test_alloc((size_t)512 * 272 * 4);
	csc.frame = &frame;
	csc.tiled = &tiled;
	printf("MpegCscRange, 480x272:\n");
	for (m = 0; m < ARRAY_SIZE(pixelModes); m++)
	{
		double planes, untiled, direct;
		csc.pixelMode = pixelModes[m];
		planes = csc_speed(&csc, MpegCscRange);
		untiled = csc_speed(&csc, MpegCscUntiled);
		direct = csc_speed(&csc, MpegCscTiledRange);
		/* A movie is 480*272 at ~30fps, so 3.9 MPix/s is what playback needs of it. */
		printf("  %s: planes %6.1f MPix/s (%5.2f ms), untiled first %6.1f (%5.2f ms), tiled %6.1f (%5.2f ms)\n",
			PixelModeName(csc.pixelMode), planes, ms_per_frame(planes), untiled, ms_per_frame(untiled), direct, ms_per_frame(direct));
	}
	free(csc.dest);
	free(untile.planes.luma);
	free(frame.luma);
	free_tiled(&tiled);
	return true;
}
