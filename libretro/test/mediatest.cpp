/* Copyright (c) 2012- PPSSPP Project.
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 */

/* media_engine_write_rows against a scalar reference: every pixel mode,
 * clipped and offset ranges, destination lines narrower than the frame and
 * heights that are not a multiple of the 8-row swizzle block. Guard bytes
 * around each destination catch any write past what the caller owns.
 * Then PSMF headers that promise more streams and entry points than there is memory. */

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "Core/System.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/scePsmf.h"
#include "Core/HW/MediaEngine.h"
#include "Core/MIPS/MIPSC.h"
#include "Core/MemMapC.h"
#include "Core/System.h"
#include "GPU/ge_constants.h"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { failures++; printf("FAIL: " __VA_ARGS__); printf("\n"); } } while (0)

static const int GUARD = 64;
static const unsigned char GUARD_BYTE = 0xA5;

static int Bpp(int mode) {
	return mode == GE_CMODE_32BIT_ABGR8888 ? 4 : 2;
}

/* What a PSP video row write produces: the source pixel with alpha cleared. */
static void RefPixel(unsigned char *d, const unsigned char *s, int mode) {
	switch (mode) {
	case GE_CMODE_32BIT_ABGR8888:
		d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 0;
		break;
	case GE_CMODE_16BIT_BGR5650:
		d[0] = s[0]; d[1] = s[1];
		break;
	case GE_CMODE_16BIT_ABGR5551:
		d[0] = s[0]; d[1] = s[1] & 0x7F;
		break;
	case GE_CMODE_16BIT_ABGR4444:
		d[0] = s[0]; d[1] = s[1] & 0x0F;
		break;
	}
}

/* Rows into blocks of 16 bytes by 8 */
static void Swizzle(const unsigned char *src, unsigned char *dest, int bxc, int byc, int pitch) {
	for (int by = 0; by < byc; by++)
		for (int bx = 0; bx < bxc; bx++)
			for (int n = 0; n < 8; n++, dest += 16)
				memcpy(dest, src + (by * 8 + n) * pitch + bx * 16, 16);
}

static void RunCase(int mode, bool swizzle, int frameWidth, int srcW, int srcH,
		int x, int y, int w, int h) {
	const int bpp = Bpp(mode);
	const int line = frameWidth * bpp;
	/* The caller owns line * h bytes; a swizzled write covers whole 8-row blocks. */
	const int rows = swizzle ? (h + 7) / 8 * 8 : h;
	const size_t owned = (size_t)line * rows;
	if (owned == 0) {
		/* Nothing is owned, so nothing may be written. */
		unsigned char guard[GUARD];
		memset(guard, GUARD_BYTE, sizeof(guard));
		std::vector<unsigned char> src0((size_t)srcW * srcH * bpp, 1);
		const int ret0 = media_engine_write_rows(guard, swizzle, frameWidth, mode,
			src0.data(), srcW, srcH, x, y, w, h);
		CHECK(ret0 == 0, "empty write returned %d", ret0);
		for (int i = 0; i < GUARD; i++)
			CHECK(guard[i] == GUARD_BYTE, "empty write touched the destination");
		return;
	}

	std::vector<unsigned char> src((size_t)srcW * srcH * bpp);
	for (size_t i = 0; i < src.size(); i++)
		src[i] = (unsigned char)(i * 131 + 7);

	/* The destination is exactly what the caller owns, with guards either side. */
	std::vector<unsigned char> buf(owned + 2 * GUARD, GUARD_BYTE);
	unsigned char *dest = buf.data() + GUARD;
	std::vector<unsigned char> before(dest, dest + owned);

	const int ret = media_engine_write_rows(dest, swizzle, frameWidth, mode,
		src.data(), srcW, srcH, x, y, w, h);
	CHECK(ret == line * h, "mode %d swz %d fw %d (%d,%d %dx%d): returned %d, want %d",
		mode, swizzle, frameWidth, x, y, w, h, ret, line * h);

	for (int i = 0; i < GUARD; i++) {
		if (buf[i] != GUARD_BYTE || buf[GUARD + owned + i] != GUARD_BYTE) {
			CHECK(false, "mode %d swz %d fw %d (%d,%d %dx%d): wrote outside the destination",
				mode, swizzle, frameWidth, x, y, w, h);
			return;
		}
	}

	/* Clip exactly as the PSP rect rules say, independently of the code under test. */
	int cw = w, ch = h;
	if (cw > srcW - x) cw = srcW - x;
	if (ch > srcH - y) ch = srcH - y;
	if (cw > frameWidth) cw = frameWidth;
	if (x < 0 || y < 0 || cw < 0 || ch < 0) cw = ch = 0;

	/* Linear expectation: written pixels, untouched bytes elsewhere (zero in the swizzle temp). */
	std::vector<unsigned char> linear(owned);
	if (swizzle)
		memset(linear.data(), 0, owned);
	else
		memcpy(linear.data(), before.data(), owned);
	for (int r = 0; r < ch && cw > 0; r++)
		for (int c = 0; c < cw; c++)
			RefPixel(&linear[(size_t)r * line + (size_t)c * bpp],
				&src[((size_t)(y + r) * srcW + (x + c)) * bpp], mode);

	std::vector<unsigned char> expect(owned);
	if (swizzle) {
		memcpy(expect.data(), before.data(), owned);
		/* Only the clipped rows' blocks are written; an empty clip writes nothing. */
		if (cw > 0 && ch > 0)
			Swizzle(linear.data(), expect.data(), line / 16, (ch + 7) / 8, line);
	} else {
		expect = linear;
	}
	CHECK(memcmp(expect.data(), dest, owned) == 0,
		"mode %d swz %d fw %d (%d,%d %dx%d): pixels differ from the reference",
		mode, swizzle, frameWidth, x, y, w, h);
}

static u32 Call(u32 nid, u32 a0, u32 a1) {
	const HLEFunction *func = GetSyscallFunctionData(hle_syscall_op("scePsmf", nid), 0);
	currentMIPS->r[MIPS_REG_A0] = a0;
	currentMIPS->r[MIPS_REG_A1] = a1;
	func->func();
	return currentMIPS->r[MIPS_REG_V0];
}

/* A movie's header in the last size bytes of RAM, with one video stream and its entry points at
 * ep_offset, saying it has streams and ep_count of them. */
static void RunHeader(u32 size, int streams, u32 ep_offset, u32 ep_count, u32 want, u32 want_streams, u32 want_ep) {
	const u32 psmf = 0x08900000, header = 0x08000000 + g_MemorySize - size;
	unsigned char *data = GetPointerWriteUnchecked(header);
	const u32 fields[4] = { 0x464D5350, 0x35313030, 0x00080000, 0x00100000 };
	memset(data, 0, size);
	memcpy(data, fields, size < 16 ? size : 16);
	if (size >= 0x82) {
		data[0x80] = (unsigned char)(streams >> 8);
		data[0x81] = (unsigned char)streams;
	}
	if (size >= 0x92) {
		data[0x82] = 0xE0;
		for (int i = 0; i < 4; i++) {
			data[0x86 + i] = (unsigned char)(ep_offset >> (24 - i * 8));
			data[0x8A + i] = (unsigned char)(ep_count >> (24 - i * 8));
		}
		data[0x8E] = 480 / 16;
		data[0x8F] = 272 / 16;
	}
	const u32 got = Call(0xC22C8327, psmf, header);
	CHECK(got == want, "header of %u bytes: %08x, want %08x", size, got, want);
	if (got != 0)
		return;
	const u32 got_streams = Call(0xEAED89CD, psmf, 0), got_ep = Call(0x7491C438, psmf, 0);
	CHECK(got_streams == want_streams, "header of %u bytes: %u streams, want %u", size, got_streams, want_streams);
	CHECK(got_ep == want_ep, "header of %u bytes: %u entry points, want %u", size, got_ep, want_ep);
}

static void RunHeaders() {
	g_MemorySize = RAM_NORMAL_SIZE;
	if (!mem_map_init(false)) {
		CHECK(false, "no guest memory");
		return;
	}
	currentMIPS = &mipsr4k;
	Register_scePsmf();
	__PsmfInit();
	RunHeader(0x800, 1, 0x100, 5, 0, 1, 5);
	/* Cut off: what there is room for. */
	RunHeader(0x800, 1, 0x100, 0x20000000, 0, 1, (0x800 - 0x100) / 10);
	RunHeader(0x800, 1, 0xFFFFFFF0, 5, 0, 1, 0);
	RunHeader(0x92 + 16, 0xFFFF, 0x92, 1, 0, 2, 1);
	RunHeader(0x82, 3, 0, 0, 0, 0, 0);
	/* Not even the fixed part. */
	RunHeader(0x40, 0, 0, 0, SCE_KERNEL_ERROR_ILLEGAL_ADDRESS, 0, 0);
	__PsmfShutdown();
	mem_map_shutdown();
}

int main() {
	static const int modes[] = {
		GE_CMODE_16BIT_BGR5650, GE_CMODE_16BIT_ABGR5551,
		GE_CMODE_16BIT_ABGR4444, GE_CMODE_32BIT_ABGR8888,
	};
	for (int m = 0; m < 4; m++) {
		const int mode = modes[m];
		for (int s = 0; s < 2; s++) {
			const bool swz = s != 0;
			/* The usual video: 480x272 into 512-wide lines. */
			RunCase(mode, swz, 512, 480, 272, 0, 0, 480, 272);
			/* Ranges inside the frame, odd heights included. */
			RunCase(mode, swz, 512, 480, 272, 16, 8, 64, 64);
			RunCase(mode, swz, 512, 480, 272, 3, 5, 77, 13);
			RunCase(mode, swz, 256, 480, 272, 100, 200, 120, 100);
			/* Lines narrower than the frame. */
			RunCase(mode, swz, 256, 480, 272, 0, 0, 480, 272);
			RunCase(mode, swz, 128, 480, 270, 0, 0, 480, 270);
			/* Origins past the frame edge write nothing. */
			RunCase(mode, swz, 512, 480, 272, 500, 0, 16, 16);
			RunCase(mode, swz, 512, 480, 272, 0, 300, 16, 16);
			RunCase(mode, swz, 512, 480, 272, -4, 0, 16, 16);
			/* Empty requests. */
			RunCase(mode, swz, 512, 480, 272, 0, 0, 0, 0);
		}
	}
	RunHeaders();
	if (failures) {
		printf("mediatest: %d failures\n", failures);
		return 1;
	}
	printf("mediatest: all video row writes match the reference, and broken headers stay inside memory\n");
	return 0;
}
