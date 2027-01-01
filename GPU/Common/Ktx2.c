/* Copyright (c) 2026- PPSSPP Project.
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

#include "ppsspp_config.h"

#include <stdlib.h>
#include <string.h>
#include <encodings/rzstd.h>
#include <retro_endianness.h>
#include <retro_miscellaneous.h>

#include "GPU/Common/BasisEtc1s.h"
#include "GPU/Common/BasisUastc.h"
#include "GPU/Common/Ktx2.h"

enum
{
	HEADER_SIZE = 80,
	LEVEL_SIZE = 24,
	MAX_LEVELS = 16,
	/* What GPUs take, and no size of an image is more than 32 bits then. */
	MAX_DIMENSION = 16384,
	GLOBAL_SIZE = 20,
	IMAGE_SIZE = 20,
	UASTC_SIZE = 16
};

enum
{
	PACKED_NOT = 0,
	PACKED_BASISLZ = 1,
	PACKED_ZSTD = 2
};

enum
{
	MODEL_ETC1S = 163,
	MODEL_UASTC = 166
};

struct ktx2
{
	const u8 *data;
	u32 size;
	u32 width;
	u32 height;
	u32 level_count;
	u32 faces;
	u32 packed;
	bool alpha;       /* ETC1S: it has an image of its own. */
	etc1s_t *etc1s;   /* Follows this. NULL for UASTC. */
	const u8 *images; /* Where those of ETC1S are in their levels */
	u8 *unpacked;     /* Room for the first level, if it was needed */
};

static bool is_inside(const ktx2_t *k, u64 at, u64 size)
{
	return at >= HEADER_SIZE && at <= k->size && size <= k->size - at;
}

static const u8 *level_of(const ktx2_t *k, unsigned level)
{
	return k->data + HEADER_SIZE + level * LEVEL_SIZE;
}

static u32 level_blocks(const ktx2_t *k, unsigned level)
{
	return ((MAX(k->width >> level, 1u) + 3) >> 2) * ((MAX(k->height >> level, 1u) + 3) >> 2);
}

static bool check_levels(const ktx2_t *k)
{
	unsigned i;

	if (k->size - HEADER_SIZE < k->level_count * LEVEL_SIZE)
		return false;
	for (i = 0; i < k->level_count; i++)
	{
		const u8 *l = level_of(k, i);
		const u64 unpacked = retro_get_unaligned_64le(l + 16);

		if (!is_inside(k, retro_get_unaligned_64le(l), retro_get_unaligned_64le(l + 8)))
			return false;
		if (k->packed == PACKED_BASISLZ && unpacked)
			return false;
		if (k->packed == PACKED_ZSTD && unpacked != (u64)level_blocks(k, i) * k->faces * UASTC_SIZE)
			return false;
	}
	return true;
}

/* The one key that matters is KTXanimData, it makes a video of it. */
static bool read_keys(const ktx2_t *k, bool *video)
{
	static const char video_key[] = "KTXanimData";
	u32 at = retro_get_unaligned_32le(k->data + 56);
	u32 left = retro_get_unaligned_32le(k->data + 60);

	*video = false;
	if (!left)
		return at == 0;
	if (!is_inside(k, at, left))
		return false;
	while (left > 4)
	{
		const u32 size = retro_get_unaligned_32le(k->data + at);
		const u8 *key = k->data + at + 4;
		u32 whole;

		left -= 4;
		if (size < 2 || size > left || !memchr(key, 0, size))
			return false;
		if (size >= sizeof(video_key) && !memcmp(key, video_key, sizeof(video_key)))
			*video = true;
		whole = size + ((0 - (at + size)) & 3);
		if (whole > left)
			return false;
		left -= whole;
		at += 4 + whole;
	}
	return true;
}

/* The format, and false if it isn't one of the two. */
static bool read_format(ktx2_t *k, bool *etc1s)
{
	const u32 at = retro_get_unaligned_32le(k->data + 48);
	const u32 size = retro_get_unaligned_32le(k->data + 52);
	const u32 keys = retro_get_unaligned_32le(k->data + 56);
	const u8 *format;
	u32 bits, curve;

	if ((size != 44 && size != 60) || !is_inside(k, at, size))
		return false;
	format = k->data + at;
	if (retro_get_unaligned_32le(format) != size)
		return false;
	if (retro_get_unaligned_32le(k->data + 60) && size != keys - at)
		return false;
	bits = retro_get_unaligned_32le(format + 12);
	curve = bits >> 16 & 255;
	if (curve != 1 && curve != 2)
		return false;
	*etc1s = (bits & 255) == MODEL_ETC1S;
	k->alpha = *etc1s && size == 60;
	return *etc1s || (bits & 255) == MODEL_UASTC;
}

/* What all images of ETC1S have in common */
static ktx2_t *open_etc1s(const ktx2_t *k, bool video)
{
	const u64 at = retro_get_unaligned_64le(k->data + 64);
	const u64 size = retro_get_unaligned_64le(k->data + 72);
	const u32 images = k->faces * k->level_count;
	const u8 *global;
	const unsigned blocks_x = (k->width + 3) >> 2;
	etc1s_part_t ends, patterns, tables;
	unsigned ends_count, patterns_count, i;
	ktx2_t *ktx;

	if (size <= GLOBAL_SIZE || !is_inside(k, at, size))
		return NULL;
	global = k->data + at;
	ends_count = retro_get_unaligned_16le(global);
	patterns_count = retro_get_unaligned_16le(global + 2);
	ends.size = retro_get_unaligned_32le(global + 4);
	patterns.size = retro_get_unaligned_32le(global + 8);
	tables.size = retro_get_unaligned_32le(global + 12);
	if (!ends_count || !patterns_count || !ends.size || !patterns.size || !tables.size)
		return NULL;
	if ((u64)GLOBAL_SIZE + images * IMAGE_SIZE + ends.size + patterns.size + tables.size + retro_get_unaligned_32le(global + 16) > size)
		return NULL;
	for (i = 0; i < images; i++)
	{
		const u8 *image = global + GLOBAL_SIZE + i * IMAGE_SIZE;

		if (!retro_get_unaligned_32le(image + 8) || (k->alpha && !retro_get_unaligned_32le(image + 16)))
			return NULL;
	}
	ends.data = global + GLOBAL_SIZE + images * IMAGE_SIZE;
	patterns.data = ends.data + ends.size;
	tables.data = patterns.data + patterns.size;

	ktx = (ktx2_t *)malloc(sizeof(*ktx) + etc1s_size(ends_count, patterns_count, blocks_x));
	if (!ktx)
		return NULL;
	*ktx = *k;
	ktx->etc1s = (etc1s_t *)(ktx + 1);
	ktx->images = global + GLOBAL_SIZE;
	if (!etc1s_init(ktx->etc1s, ends_count, &ends, patterns_count, &patterns, &tables, blocks_x, video))
	{
		free(ktx);
		return NULL;
	}
	return ktx;
}

ktx2_t *ktx2_open(const u8 *data, size_t size)
{
	static const u8 magic[12] = { 0xAB, 'K', 'T', 'X', ' ', '2', '0', 0xBB, '\r', '\n', 0x1A, '\n' };
	ktx2_t k;
	ktx2_t *ktx;
	bool etc1s, video;

	if (size <= HEADER_SIZE || size > 0xFFFFFFFFu || memcmp(data, magic, sizeof(magic)))
		return NULL;
	memset(&k, 0, sizeof(k));
	k.data = data;
	k.size = (u32)size;
	k.width = retro_get_unaligned_32le(data + 20);
	k.height = retro_get_unaligned_32le(data + 24);
	k.faces = retro_get_unaligned_32le(data + 36);
	k.level_count = retro_get_unaligned_32le(data + 40);
	k.packed = retro_get_unaligned_32le(data + 44);

	/* No format of Vulkan, bytes, 2D, and not an array */
	if (retro_get_unaligned_32le(data + 12) != 0 || retro_get_unaligned_32le(data + 16) != 1 ||
		retro_get_unaligned_32le(data + 28) != 0 || retro_get_unaligned_32le(data + 32) > 1)
		return NULL;
	if (k.width < 1 || k.width > MAX_DIMENSION || k.height < 1 || k.height > MAX_DIMENSION)
		return NULL;
	if (k.faces != 1 && (k.faces != 6 || k.width != k.height))
		return NULL;
	if (k.level_count < 1 || k.level_count > MAX_LEVELS || k.packed > PACKED_ZSTD)
		return NULL;
	if (!check_levels(&k) || !read_format(&k, &etc1s) || !read_keys(&k, &video))
		return NULL;
	/* They go together. */
	if (etc1s != (k.packed == PACKED_BASISLZ))
		return NULL;
	if (etc1s)
		return open_etc1s(&k, video);

	ktx = (ktx2_t *)malloc(sizeof(*ktx));
	if (ktx)
		*ktx = k;
	return ktx;
}

void ktx2_close(ktx2_t *ktx)
{
	if (!ktx)
		return;
	free(ktx->unpacked);
	free(ktx);
}

int ktx2_level_count(const ktx2_t *ktx)
{
	return (int)ktx->level_count;
}

bool ktx2_is_etc1s(const ktx2_t *ktx)
{
	return ktx->etc1s != NULL;
}

size_t ktx2_level_size(ktx2_t *ktx, int level, replaced_format_t format, int *width, int *height)
{
	const int block_size = replaced_block_size(format);

	if (level < 0 || (u32)level >= ktx->level_count)
		return 0;
	*width = (int)MAX(ktx->width >> level, 1u);
	*height = (int)MAX(ktx->height >> level, 1u);
	return block_size ? (size_t)level_blocks(ktx, level) * block_size : (size_t)*width * *height * 4;
}

/* One of the two images of a level */
static bool etc1s_image(const ktx2_t *ktx, int level, const u8 *where, etc1s_part_t *image)
{
	const u64 at = retro_get_unaligned_64le(level_of(ktx, level)) + retro_get_unaligned_32le(where);

	image->size = retro_get_unaligned_32le(where + 4);
	if (!is_inside(ktx, at, image->size))
		return false;
	image->data = ktx->data + at;
	return true;
}

static bool decode_etc1s(ktx2_t *ktx, int level, replaced_format_t format, u8 *out, int width, int height)
{
	const u8 *where = ktx->images + (size_t)level * ktx->faces * IMAGE_SIZE;
	etc1s_target_t target;
	etc1s_part_t image, alpha;

	switch (format)
	{
		case REPLACED_BC1: target = ETC1S_TO_BC1; break;
		case REPLACED_ETC2: target = ETC1S_TO_ETC1; break;
		case REPLACED_RGBA8: target = ETC1S_TO_RGBA; break;
		default: return false;
	}
	if (!etc1s_image(ktx, level, where + 4, &image) || (ktx->alpha && !etc1s_image(ktx, level, where + 12, &alpha)))
		return false;
	if (!etc1s_decode(ktx->etc1s, &image, width, height, target, out))
		return false;
	return target != ETC1S_TO_RGBA || !ktx->alpha || etc1s_decode(ktx->etc1s, &alpha, width, height, ETC1S_TO_ALPHA, out);
}

static bool uastc_image_to_rgba(const u8 *in, u8 *out, unsigned width, unsigned height)
{
	unsigned x, y, i;

	for (y = 0; y < height; y += 4)
	{
		for (x = 0; x < width; x += 4, in += UASTC_SIZE)
		{
			u8 *to = out + ((size_t)y * width + x) * 4;
			u32 pixels[16];

			if (!uastc_to_rgba(in, pixels))
				return false;
			for (i = 0; i < 16; i++)
				pixels[i] = retro_cpu_to_le32(pixels[i]);
			for (i = 0; i < MIN(4u, height - y); i++, to += width * 4)
				memcpy(to, pixels + i * 4, MIN(4u, width - x) * 4);
		}
	}
	return true;
}

static bool decode_uastc(ktx2_t *ktx, int level, replaced_format_t format, u8 *out, int width, int height)
{
	const u8 *l = level_of(ktx, level);
	const u8 *in = ktx->data + retro_get_unaligned_64le(l);
	const size_t size = (size_t)retro_get_unaligned_64le(l + 8);
	const u32 blocks = level_blocks(ktx, level);
	bool (*convert)(const u8 *in, u8 *out);
	u32 i;

	if (ktx->packed == PACKED_ZSTD)
	{
		const size_t whole = (size_t)blocks * ktx->faces * UASTC_SIZE;
		size_t done = 0;
		/* Blocks of the same size are made in place. */
		u8 *to = out;

		if (ktx->faces != 1 || format == REPLACED_RGBA8)
		{
			/* No level is larger than the first. */
			if (!ktx->unpacked)
				ktx->unpacked = (u8 *)malloc((size_t)level_blocks(ktx, 0) * ktx->faces * UASTC_SIZE);
			to = ktx->unpacked;
		}
		if (!to || rzstd_decode(to, whole, in, size, &done) != RZSTD_PROCESS_END || done != whole)
			return false;
		in = to;
	}
	else if (size < (size_t)blocks * UASTC_SIZE)
		return false;

	switch (format)
	{
		case REPLACED_BC7: convert = uastc_to_bc7; break;
		case REPLACED_ASTC: convert = uastc_to_astc; break;
		case REPLACED_RGBA8: return uastc_image_to_rgba(in, out, width, height);
		default: return false;
	}
	for (i = 0; i < blocks; i++)
	{
		if (!convert(in + (size_t)i * UASTC_SIZE, out + (size_t)i * UASTC_SIZE))
			return false;
	}
	return true;
}

bool ktx2_decode(ktx2_t *ktx, int level, replaced_format_t format, u8 *out, size_t size)
{
	int width, height;
	const size_t needed = ktx2_level_size(ktx, level, format, &width, &height);

	if (!needed || size < needed)
		return false;
	return ktx->etc1s ? decode_etc1s(ktx, level, format, out, width, height) : decode_uastc(ktx, level, format, out, width, height);
}
