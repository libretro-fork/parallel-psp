/* Copyright (c) 2026- PPSSPP Project. SPDX-License-Identifier: GPL-2.0-or-later */
/* KTX2 replacement textures go through the bundled Basis Universal transcoder. A file from a
 * texture pack is untrusted: a good one must decode, and a cut or damaged one must be refused
 * by a return value, never by an abort or a read past the buffer. */

#include <stdlib.h>

#include "GPU/Common/Ktx2.h"
#include "unittest/TestKtx2.h"
#include "unittest/UnitTest.h"

/* A flat cyan 64x64 image as ETC1S and as UASTC, from the KTX-Software reference images. */
const uint8_t ktx2_etc1s[KTX2_ETC1S_SIZE] =
{
	171, 75, 84, 88, 32, 50, 48, 187, 13, 10, 26, 10, 0, 0, 0, 0, 1, 0, 0, 0,
	64, 0, 0, 0, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,
	1, 0, 0, 0, 1, 0, 0, 0, 104, 0, 0, 0, 44, 0, 0, 0, 148, 0, 0, 0,
	120, 0, 0, 0, 16, 1, 0, 0, 0, 0, 0, 0, 132, 0, 0, 0, 0, 0, 0, 0,
	148, 1, 0, 0, 0, 0, 0, 0, 14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 44, 0, 0, 0, 0, 0, 0, 0, 2, 0, 40, 0, 163, 1, 2, 0,
	3, 3, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 63, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 255, 255, 255, 255, 18, 0, 0, 0, 75, 84, 88, 111, 114, 105, 101, 110,
	116, 97, 116, 105, 111, 110, 0, 114, 100, 0, 0, 0, 59, 0, 0, 0, 75, 84, 88, 119,
	114, 105, 116, 101, 114, 0, 116, 111, 107, 116, 120, 32, 118, 52, 46, 48, 46, 95, 95, 100,
	101, 102, 97, 117, 108, 116, 95, 95, 32, 47, 32, 108, 105, 98, 107, 116, 120, 32, 118, 52,
	46, 48, 46, 95, 95, 100, 101, 102, 97, 117, 108, 116, 95, 95, 0, 0, 25, 0, 0, 0,
	75, 84, 88, 119, 114, 105, 116, 101, 114, 83, 99, 80, 97, 114, 97, 109, 115, 0, 45, 45,
	98, 99, 109, 112, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 1, 0, 41, 0, 0, 0,
	5, 0, 0, 0, 46, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	14, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 192, 4, 0, 0, 0, 0, 0,
	0, 34, 2, 152, 8, 0, 0, 0, 0, 0, 64, 18, 8, 0, 38, 0, 0, 0, 0, 0,
	0, 16, 1, 192, 4, 0, 0, 0, 0, 0, 0, 130, 0, 84, 85, 85, 85, 5, 1, 65,
	132, 0, 1, 0, 0, 0, 136, 11, 242, 255, 171, 0, 96, 2, 0, 0, 0, 0, 0, 0,
	33, 4, 76, 4, 0, 0, 0, 0, 0, 32, 109, 128, 128, 137, 0, 0, 0, 0, 0, 0,
	36, 13, 16, 0, 161, 63, 128, 135, 60, 228, 33, 15, 121, 200, 67, 30, 242, 0
};

/* The same block 256 times follows. */
static const uint8_t uastc_head[KTX2_UASTC_SIZE - 256 * 16] =
{
	171, 75, 84, 88, 32, 50, 48, 187, 13, 10, 26, 10, 0, 0, 0, 0, 1, 0, 0, 0,
	64, 0, 0, 0, 64, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0,
	1, 0, 0, 0, 0, 0, 0, 0, 104, 0, 0, 0, 44, 0, 0, 0, 148, 0, 0, 0,
	120, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
	16, 1, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0, 0, 0, 0, 0, 0, 16, 0, 0,
	0, 0, 0, 0, 44, 0, 0, 0, 0, 0, 0, 0, 2, 0, 40, 0, 166, 1, 2, 0,
	3, 3, 0, 0, 16, 0, 0, 0, 0, 0, 0, 0, 0, 0, 127, 0, 0, 0, 0, 0,
	0, 0, 0, 0, 255, 255, 255, 255, 18, 0, 0, 0, 75, 84, 88, 111, 114, 105, 101, 110,
	116, 97, 116, 105, 111, 110, 0, 114, 100, 0, 0, 0, 59, 0, 0, 0, 75, 84, 88, 119,
	114, 105, 116, 101, 114, 0, 116, 111, 107, 116, 120, 32, 118, 52, 46, 48, 46, 95, 95, 100,
	101, 102, 97, 117, 108, 116, 95, 95, 32, 47, 32, 108, 105, 98, 107, 116, 120, 32, 118, 52,
	46, 48, 46, 95, 95, 100, 101, 102, 97, 117, 108, 116, 95, 95, 0, 0, 26, 0, 0, 0,
	75, 84, 88, 119, 114, 105, 116, 101, 114, 83, 99, 80, 97, 114, 97, 109, 115, 0, 45, 45,
	117, 97, 115, 116, 99, 0, 0, 0, 0, 0, 0, 0
};
static const uint8_t uastc_block[16] = { 23, 224, 255, 255, 31, 4, 239, 1, 0, 0, 0, 0, 0, 0, 0, 0 };

void ktx2_make_uastc(uint8_t *file)
{
	int i;

	memcpy(file, uastc_head, sizeof(uastc_head));
	for (i = 0; i < 256; i++)
		memcpy(file + sizeof(uastc_head) + i * 16, uastc_block, 16);
}

/* Decodes level 0. False when any step refuses the file. */
static bool decode(const uint8_t *data, size_t size, uint8_t *out, size_t room, int *w, int *h)
{
	ktx2_t *ktx = ktx2_open(data, size);
	size_t need;
	bool ok;

	if (!ktx)
		return false;
	/* The file names its own size; what a 64x64 image can need bounds it here. */
	need = ktx2_level_size(ktx, 0, REPLACED_RGBA8, w, h);
	ok = need > 0 && *w <= 256 && *h <= 256 && need <= room && ktx2_decode(ktx, 0, REPLACED_RGBA8, out, need);
	ktx2_close(ktx);
	return ok;
}

static bool survives(const uint8_t *good, size_t size, uint8_t *out, size_t room)
{
	static const uint8_t values[4] = { 0x00, 0xFF, 0x7F, 0x80 };
	uint8_t *bad;
	size_t i;
	int v, w, h;

	/* Cut short at every length. An exact heap copy lets a checker see a read past the end. */
	for (i = 0; i < size; i++)
	{
		bad = (uint8_t *)test_alloc(i);
		memcpy(bad, good, i);
		decode(bad, i, out, room, &w, &h);
		free(bad);
	}
	/* Each byte in turn set to four values. Whether the result decodes is the file's business. */
	bad = (uint8_t *)test_alloc(size);
	memcpy(bad, good, size);
	for (i = 0; i < size; i++)
	{
		for (v = 0; v < 4; v++)
		{
			bad[i] = values[v];
			decode(bad, size, out, room, &w, &h);
		}
		bad[i] = good[i];
	}
	free(bad);
	return true;
}

static bool is_cyan(const uint8_t *data, size_t size)
{
	static uint8_t out[256 * 256 * 4];
	int w = 0, h = 0, i;

	EXPECT_TRUE(decode(data, size, out, sizeof(out), &w, &h));
	EXPECT_EQ_INT(w, 64);
	EXPECT_EQ_INT(h, 64);
	for (i = 0; i < 64 * 64 * 4; i += 4)
		EXPECT_TRUE(out[i] <= 8 && out[i + 1] >= 247 && out[i + 2] >= 247);
	return survives(data, size, out, sizeof(out));
}

bool TestKtx2Transcode(void)
{
	static uint8_t uastc[KTX2_UASTC_SIZE];

	ktx2_make_uastc(uastc);
	return is_cyan(ktx2_etc1s, sizeof(ktx2_etc1s)) && is_cyan(uastc, sizeof(uastc));
}
