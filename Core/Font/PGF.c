/* Copyright (c) 2012- PPSSPP Project.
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

/* ============== NOTE!!!!
 *
 * Thanks to the JPCSP project! This sceFont implementation is basically a take on JPCSP's font code.
 * Some parts, especially in this file, were simply copied, so I guess this really makes this file GPL3. */

#include <stdlib.h>
#include <string.h>

#include <retro_miscellaneous.h>

#include "Common/LogOnce.h"
#include "Core/Font/PGF.h"
#include "Core/MemMapC.h"
#include "GPU/GPUC.h"

/* What the 7 bits have for a width or height. */
#define MAX_GLYPH_SIZE 127
/* The pairs of tables. */
#define TABLES         6

/* States of version 1 have no shadowFlags. */
#define OLD_GLYPH_FRONT offsetof(pgf_glyph_t, shadowFlags)
#define OLD_GLYPH_BACK  offsetof(pgf_glyph_t, shadowID)

/* The 4 bit pixels of a glyph, in a kind of nibble based RLE compression. */
typedef struct
{
	const u8 *data;
	/* In nibbles. */
	size_t at;
	size_t end;
	int left;
	bool repeats;
	u8 value;
} rle_t;

static u32 word_at(const u8 *data)
{
	u32 word;
	memcpy(&word, data, sizeof(word));
	return word;
}

/* Gets up to 32 bits from an offset. Just the words that they are in are read. */
static u32 get_bits(const u8 *data, size_t pos, int bits)
{
	const u8 *word  = data + (pos >> 5) * 4;
	const int shift = pos & 31;
	u32 value       = word_at(word) >> shift;

	if (shift + bits > 32)
		value |= word_at(word + 4) << (32 - shift);
	return bits < 32 ? value & ((1u << bits) - 1) : value;
}

static int take_bits(const u8 *data, size_t *pos, int bits)
{
	const u32 value = get_bits(data, *pos, bits);

	*pos += bits;
	return value;
}

static int take_signed7(const u8 *data, size_t *pos)
{
	const int value = take_bits(data, pos, 7);

	return value >= 64 ? value - 128 : value;
}

/* The length of each pair. */
static void table_lengths(const pgf_t *pgf, int lengths[TABLES])
{
	const bool compressed = pgf->header.revision == 3;

	lengths[0] = pgf->header.dimTableLength;
	lengths[1] = pgf->header.xAdjustTableLength;
	lengths[2] = pgf->header.yAdjustTableLength;
	lengths[3] = pgf->header.advanceTableLength;
	lengths[4] = compressed ? pgf->rev3.compCharMapLength1 : 0;
	lengths[5] = compressed ? pgf->rev3.compCharMapLength2 : 0;
}

/* Whether the header is one that can be used. */
static bool check_header(pgf_t *pgf)
{
	static const char *const incomplete[] = {
		"Liberation Sans", "Liberation Serif", "Sazanami", "UnDotum", "Microsoft YaHei"
	};
	const PGFHeader *h = &pgf->header;
	size_t i;

	pgf->rev3.compCharMapLength1 &= 0xFFFF;
	pgf->rev3.compCharMapLength2 &= 0xFFFF;

	/* These fonts, created by ttf2pgf, don't have complete glyph info and need to be identified. */
	pgf->incomplete = false;
	for (i = 0; i < ARRAY_SIZE(incomplete); i++)
		pgf->incomplete |= !strncmp(h->fontName, incomplete[i], sizeof(h->fontName));

	/* Cap the lengths so a crafted font can't force absurd allocations
	 * or loops downstream. Real PGF fonts are tiny. */
	if (h->charPointerLength < 0 || h->charPointerLength > 0x100000 ||
			h->charMapLength < 0 || h->charMapLength > 0x100000 ||
			h->shadowMapLength < 0 || h->shadowMapLength > 0x10000)
		return false;

	/* The bits per entry are signed in the file, but get_bits() only does up to one word. */
	return h->charMapBpe >= (h->charMapLength > 0) && h->charMapBpe <= 32 &&
		h->charPointerBpe >= (h->charPointerLength > 0) && h->charPointerBpe <= 32 &&
		h->shadowMapBpe >= (h->shadowMapLength > 0) && h->shadowMapBpe <= 32;
}

static bool allocate(pgf_t *pgf)
{
	const size_t glyphs = 2 * (size_t)pgf->header.charPointerLength * sizeof(pgf_glyph_t);
	size_t ints         = pgf->header.charMapLength;
	size_t tables       = 0;
	int lengths[TABLES];
	int i;

	table_lengths(pgf, lengths);
	for (i = 0; i < TABLES; i++)
		tables += 2 * lengths[i];
	ints       += tables;
	/* Never nothing, which might be NULL. */
	pgf->glyphs = (pgf_glyph_t *)calloc(1, glyphs + ints * sizeof(int) + 1);
	if (!pgf->glyphs)
		return false;
	pgf->tables  = (int *)(pgf->glyphs + 2 * pgf->header.charPointerLength);
	pgf->charmap = pgf->tables + tables;
	return true;
}

/* The two values that a table has for the index at pos. */
static void take_metric(const pgf_t *pgf, size_t *pos, const int *table, int length, bool indexed, int *a, int *b, int missing_a, int missing_b)
{
	int i;

	if (!indexed)
	{
		*a = take_bits(pgf->data, pos, 32);
		*b = take_bits(pgf->data, pos, 32);
		return;
	}

	i = take_bits(pgf->data, pos, 8);
	/* Fonts created by ttf2pgf do not contain complete Glyph information.
	 * Provide default values. */
	if (i == 0 && pgf->incomplete)
	{
		*a = missing_a;
		*b = missing_b;
	}
	else if (i < length)
	{
		*a = table[i];
		*b = table[length + i];
	}
}

/* pos is in bits. The offsets are the font's own, so they may be anything. */
static bool read_glyph(const pgf_t *pgf, size_t pos, pgf_glyph_t *glyph)
{
	const u8 *data = pgf->data;
	const int *table = pgf->tables;
	int lengths[TABLES];
	int flags;

	/* All of a glyph's header is within a few hundred bits. */
	if (pos + 1024 > (size_t)pgf->data_size * 8)
		return false;

	/* Skip size. */
	pos += 14;

	glyph->w     = take_bits(data, &pos, 7);
	glyph->h     = take_bits(data, &pos, 7);
	glyph->left  = take_signed7(data, &pos);
	glyph->top   = take_signed7(data, &pos);
	glyph->flags = flags = take_bits(data, &pos, 6);

	glyph->shadowFlags  = take_bits(data, &pos, 2) << (2 + 3);
	glyph->shadowFlags |= take_bits(data, &pos, 2) << 3;
	glyph->shadowFlags |= take_bits(data, &pos, 3);
	glyph->shadowID     = take_bits(data, &pos, 9);

	table_lengths(pgf, lengths);
	take_metric(pgf, &pos, table, lengths[0], (flags & FONT_PGF_METRIC_DIMENSION_INDEX) != 0,
			&glyph->dimensionWidth, &glyph->dimensionHeight, glyph->w * 64, glyph->h * 64);
	table += 2 * lengths[0];
	take_metric(pgf, &pos, table, lengths[1], (flags & FONT_PGF_METRIC_BEARING_X_INDEX) != 0,
			&glyph->xAdjustH, &glyph->xAdjustV, glyph->left * 64, glyph->left * 64);
	table += 2 * lengths[1];
	take_metric(pgf, &pos, table, lengths[2], (flags & FONT_PGF_METRIC_BEARING_Y_INDEX) != 0,
			&glyph->yAdjustH, &glyph->yAdjustV, glyph->top * 64, glyph->top * 64);
	table += 2 * lengths[2];
	if (flags & FONT_PGF_METRIC_ADVANCE_INDEX)
	{
		const int i = take_bits(data, &pos, 8);

		if (i < lengths[3])
		{
			glyph->advanceH = table[i];
			glyph->advanceV = table[lengths[3] + i];
		}
	}
	else
	{
		glyph->advanceH = take_bits(data, &pos, 32);
		glyph->advanceV = take_bits(data, &pos, 32);
	}

	glyph->ptr = (u32)(pos / 8);
	return true;
}

/* A shadow is behind the character, whose metrics it has. */
static void read_shadow(const pgf_t *pgf, size_t pos, pgf_glyph_t *glyph)
{
	const u8 *data   = pgf->data;
	const size_t end = (size_t)pgf->data_size * 8;

	if (!read_glyph(pgf, pos, glyph))
		return;

	pos += (size_t)get_bits(data, pos, 14) * 8;
	if (pos + 96 > end)
		return;

	/* Skip size. */
	pos += 14;

	glyph->w    = take_bits(data, &pos, 7);
	glyph->h    = take_bits(data, &pos, 7);
	glyph->left = take_signed7(data, &pos);
	glyph->top  = take_signed7(data, &pos);
	glyph->ptr  = (u32)(pos / 8);
}

/* Whole words of so many entries. */
static u64 bits_size(int length, int bits)
{
	return (((u64)length * bits + 31) & ~(u64)31) / 8;
}

static bool parse(pgf_t *pgf, size_t size)
{
	const PGFHeader *h = &pgf->header;
	const u8 *at       = pgf->file;
	const u8 *shadow_map, *char_map, *char_pointers;
	u64 total, shadow_size, map_size, pointers_size;
	int lengths[TABLES];
	int *table;
	int i, k;

	if (size < sizeof(pgf->header))
		return false;
	memcpy(&pgf->header, at, sizeof(pgf->header));
	at += sizeof(pgf->header);

	if (h->revision == 3)
	{
		if (size < sizeof(pgf->header) + sizeof(pgf->rev3))
			return false;
		memcpy(&pgf->rev3, at, sizeof(pgf->rev3));
		at += sizeof(pgf->rev3);
	}
	if (!check_header(pgf))
		return false;

	/* Everything has to fit in the file. In 64 bits, as crafted lengths could overflow 32. */
	table_lengths(pgf, lengths);
	shadow_size   = bits_size(h->shadowMapLength, h->shadowMapBpe);
	map_size      = bits_size(h->charMapLength, h->charMapBpe);
	pointers_size = bits_size(h->charPointerLength, h->charPointerBpe);
	total         = (u64)(at - pgf->file) + shadow_size + map_size + pointers_size;
	for (i = 0; i < TABLES; i++)
		total += (u64)lengths[i] * (i < 4 ? 8 : 4);
	if (total >= size)
		return false;
	if (!allocate(pgf))
		return false;

	table = pgf->tables;
	for (i = 0; i < 4; table += 2 * lengths[i], i++)
		for (k = 0; k < lengths[i]; k++, at += 8)
		{
			table[k]              = word_at(at);
			table[lengths[i] + k] = word_at(at + 4);
		}
	shadow_map = at;
	at        += shadow_size;
	for (; i < TABLES; table += 2 * lengths[i], i++)
		for (k = 0; k < lengths[i]; k++, at += 4)
		{
			const u32 both        = word_at(at);
			table[k]              = both & 0xFFFF;
			table[lengths[i] + k] = both >> 16;
		}
	char_map       = at;
	char_pointers  = char_map + map_size;
	pgf->data      = char_pointers + pointers_size;
	pgf->data_size = (u32)(size - (pgf->data - pgf->file));

	/* The char map is an array where each entry is an irregular number of bits.
	 * This check seems a little odd. */
	for (i = 0; i < h->charMapLength; i++)
	{
		const u32 glyph = get_bits(char_map, (size_t)i * h->charMapBpe, h->charMapBpe);
		pgf->charmap[i] = glyph < (u32)h->charPointerLength ? glyph : 65535;
	}

#define CHAR_POINTER(i) ((s32)get_bits(char_pointers, (size_t)(i) * h->charPointerBpe, h->charPointerBpe))
	for (i = 0; i < h->charPointerLength; i++)
	{
		const s32 pointer = CHAR_POINTER(i);

		if (pointer >= 0)
			read_glyph(pgf, (size_t)pointer * 4 * 8, &pgf->glyphs[i]);
	}

	/* And shadow glyphs. */
	for (i = 0; i < h->charPointerLength; i++)
	{
		const int shadow = pgf->glyphs[i].shadowID;
		u32 glyph;

		if (shadow >= h->shadowMapLength)
			continue;
		glyph = get_bits(shadow_map, (size_t)shadow * h->shadowMapBpe, h->shadowMapBpe);
		if (glyph < (u32)h->charPointerLength && CHAR_POINTER(glyph) >= 0)
			read_shadow(pgf, (size_t)CHAR_POINTER(glyph) * 4 * 8, &pgf->glyphs[h->charPointerLength + glyph]);
	}
#undef CHAR_POINTER
	return true;
}

bool pgf_open(pgf_t *pgf, u8 *file, size_t size, void (*release)(u8 *file))
{
	memset(pgf, 0, sizeof(*pgf));
	pgf->file    = file;
	pgf->release = release;
	return parse(pgf, size);
}

void pgf_close(pgf_t *pgf)
{
	free(pgf->glyphs);
	if (pgf->file)
		pgf->release(pgf->file);
	memset(pgf, 0, sizeof(*pgf));
}

static const pgf_glyph_t *find_one(const pgf_t *pgf, int code, bool shadow)
{
	if (code < pgf->header.firstGlyph)
		return NULL;
	code -= pgf->header.firstGlyph;
	if (code < pgf->header.charMapLength)
		code = pgf->charmap[code];
	if ((u32)code >= (u32)pgf->header.charPointerLength)
		return NULL;
	return &pgf->glyphs[(shadow ? pgf->header.charPointerLength : 0) + code];
}

/* Characters before the first that the font has aren't replaced by the other one, as on a real PSP. */
static const pgf_glyph_t *find_glyph(const pgf_t *pgf, int code, int alternative, bool shadow)
{
	const pgf_glyph_t *glyph = find_one(pgf, code, shadow);

	if (!glyph && code >= pgf->header.firstGlyph)
		glyph = find_one(pgf, alternative, shadow);
	return glyph;
}

bool pgf_char_info(const pgf_t *pgf, int code, int alternative, bool shadow, PGFCharInfo *info)
{
	const pgf_glyph_t *glyph = find_glyph(pgf, code, alternative, shadow);

	memset(info, 0, sizeof(*info));
	if (!glyph)
		return false;

	info->bitmapWidth     = glyph->w;
	info->bitmapHeight    = glyph->h;
	info->bitmapLeft      = glyph->left;
	info->bitmapTop       = glyph->top;
	info->sfp26Width      = glyph->dimensionWidth;
	info->sfp26Height     = glyph->dimensionHeight;
	info->sfp26Ascender   = glyph->yAdjustH;
	/* Font y goes upwards.  If top is 10 and height is 11, the descender is approx. -1 (below 0.) */
	info->sfp26Descender  = (s32)((u32)glyph->yAdjustH - (u32)glyph->dimensionHeight);
	info->sfp26BearingHX  = glyph->xAdjustH;
	info->sfp26BearingHY  = glyph->yAdjustH;
	info->sfp26BearingVX  = glyph->xAdjustV;
	info->sfp26BearingVY  = glyph->yAdjustV;
	info->sfp26AdvanceH   = glyph->advanceH;
	info->sfp26AdvanceV   = glyph->advanceV;
	info->shadowFlags     = (s16)glyph->shadowFlags;
	info->shadowId        = (s16)glyph->shadowID;
	return true;
}

void pgf_font_info(const pgf_t *pgf, PGFFontInfo *info)
{
	const PGFHeader *h = &pgf->header;
	int i;

	for (i = 0; i < 10; i++)
	{
		const s32 value    = i < 2 ? h->maxSize[i] : i < 8 ? h->maxMetrics[i - 2] : h->maxAdvance[i - 8];
		info->maxGlyphI[i] = value;
		info->maxGlyphF[i] = (float)value / 64.0f;
	}
	info->maxGlyphWidth   = h->maxGlyphWidth;
	info->maxGlyphHeight  = h->maxGlyphHeight;
	info->numGlyphs       = h->charPointerLength;
	info->shadowMapLength = 0; /* header.shadowMapLength; TODO */
	info->BPP             = h->bpp;
}

/* How far into the glyph buffer a draw can reach. Usually bytesPerLine covers a whole row and this
 * is just bytesPerLine * bufHeight, but nothing makes a game set it that way - with a smaller
 * bytesPerLine the rows overlap and the last one runs past that, so the cache invalidation has to
 * cover the wider of the two. */
static u32 buffer_extent(const GlyphImage *image)
{
	const u32 rows = (u32)image->bytesPerLine * image->bufHeight;
	const u32 row  = image->pixelFormat == PSP_FONT_PIXELFORMAT_4 ? ((u32)image->bufWidth + 1) / 2 : image->bufWidth;

	return image->bufHeight ? MAX(rows, rows - image->bytesPerLine + row) : rows;
}

static u8 next_nibble(rle_t *rle)
{
	u8 value = 0;

	if (rle->at < rle->end)
		value = (rle->data[rle->at >> 1] >> ((rle->at & 1) * 4)) & 0xF;
	rle->at++;
	return value;
}

static void decode_line(rle_t *rle, u8 *pixels, int count)
{
	int i;

	for (i = 0; i < count; i++)
	{
		if (!rle->left)
		{
			int nibble;

			/* The rest is empty. */
			if (rle->at + 2 >= rle->end)
			{
				memset(pixels + i, 0, count - i);
				return;
			}
			nibble       = next_nibble(rle);
			rle->repeats = nibble < 8;
			rle->left    = nibble < 8 ? nibble + 1 : 16 - nibble;
			if (rle->repeats)
				rle->value = next_nibble(rle);
		}
		pixels[i] = rle->repeats ? rle->value : next_nibble(rle);
		rle->left--;
	}
}

/* The color is in the format's range, and is *added* to what is in the buffer with saturation; it does not replace it.
 * A glyph drawn over existing content therefore never erases it; the transparent parts contribute zero.
 *
 * This was verified against a PSP-1000 for `PSP_FONT_PIXELFORMAT_4` and `_8` across 196608 pixels with no exceptions. */
static void add_pixel(const GlyphImage *image, int x, int y, int color)
{
	const bool nibbles = image->pixelFormat == PSP_FONT_PIXELFORMAT_4;
	u32 address;
	int old;

	if (x < 0 || x >= image->bufWidth || y < 0 || y >= image->bufHeight)
		return;

	/* Deliberately no check that x fits within bytesPerLine. The hardware just works out an
	 * address and writes, so with a bytesPerLine smaller than the row needs, rows overlap and the
	 * glyph smears across them - see the "Linesize = 1" case in pspautotests font/charglyphimage. */
	address = image->bufferPtr + y * image->bytesPerLine + (nibbles ? x / 2 : x);
	if (!IsValidAddress(address))
		return;

	old = ReadUnchecked_U8(address);
	if (nibbles)
	{
		/* The two pixels share a byte, so the neighbour's nibble is left alone. */
		const int shift = (x & 1) * 4;
		const int value = MIN(((old >> shift) & 0xF) + color, 15);

		WriteUnchecked_U8((u8)((old & ~(0xF << shift)) | (value << shift)), address);
	}
	else
		WriteUnchecked_U8((u8)MIN(old + color, 255), address);
}

void pgf_draw(const pgf_t *pgf, const GlyphImage *glyph_image, int clip_x, int clip_y, int clip_width, int clip_height,
		int code, int alternative, bool shadow)
{
	const pgf_glyph_t *glyph = find_glyph(pgf, code, alternative, shadow);
	/* The game's could be where this draws. */
	const GlyphImage image   = *glyph_image;
	const int x              = image.xPos64 >> 6;
	const int y              = image.yPos64 >> 6;
	/* Note: there is deliberately none for y.
	 * Hardware discards the fractional part of yPos64 entirely;
	 * it neither blends vertically nor grows the rectangle downwards.
	 *
	 * This was verified on a PSP-1000 by sweeping yPos64's fraction: the output is bit for bit identical for every value of it. */
	const int fraction       = image.xPos64 & 0x3F;
	/* 4bpp blends the raw nibble, 8bpp blends the value swizzled to 8 bit (v | v << 4, i.e. v * 17).
	 * These are not the same thing as blending at 8 bit and narrowing afterwards. */
	const int scale          = image.pixelFormat == PSP_FONT_PIXELFORMAT_4 ? 1 : 17;
	/* Where the pixels go by columns, those of the one before are needed too. */
	u8 lines[2][MAX_GLYPH_SIZE + 1];
	bool columns;
	int from_x, from_y, to_x, to_y, xx, yy;
	rle_t rle;

	if (!glyph)
		return;

	if (glyph->w <= 0 || glyph->h <= 0 || glyph->w > MAX_GLYPH_SIZE || glyph->h > MAX_GLYPH_SIZE)
	{
		DEBUG_LOG(LOG_sceFont, "Glyph with negative size, not rendering");
		return;
	}

	columns = (glyph->flags & FONT_PGF_BMP_OVERLAY) == FONT_PGF_BMP_V_ROWS;
	if (!columns && (glyph->flags & FONT_PGF_BMP_OVERLAY) != FONT_PGF_BMP_H_ROWS)
	{
		ERROR_LOG(LOG_sceFont, "Nonsense glyph bitmap direction flag");
		return;
	}

	/* Hardware only ever renders into 4bpp and 8bpp buffers.
	 * `_4_REV`, `_24` and `_32` are accepted and the call returns 0, but not one byte of the buffer is touched.
	 *
	 * This was measured on a PSP-1000: 32 cases per format, every pixel left at its pre-fill value. */
	if (image.pixelFormat != PSP_FONT_PIXELFORMAT_4 && image.pixelFormat != PSP_FONT_PIXELFORMAT_8)
	{
		WARN_LOG_ONCE(pgfunsupportedfmt, LOG_sceFont, "Font pixel format %d draws nothing on hardware", (int)image.pixelFormat);
		return;
	}

	/* Negative means don't clip on that side. */
	clip_x      = MAX(clip_x, 0);
	clip_y      = MAX(clip_y, 0);
	clip_width  = clip_width < 0 ? 8192 : clip_width;
	clip_height = clip_height < 0 ? 8192 : clip_height;

	/* In the glyph. A non-zero horizontal fraction bleeds one column past it, so the rectangle grows by 1px there.
	 * Vertically it never does. */
	from_x = MAX(clip_x, x) - x;
	from_y = MAX(clip_y, y) - y;
	to_x   = (int)MIN((s64)clip_x + clip_width - x, glyph->w + (fraction ? 1 : 0));
	to_y   = (int)MIN((s64)clip_y + clip_height - y, glyph->h);

	if (from_x < to_x && from_y < to_y)
	{
		/* What is drawn with the buffer as a texture has to be, before it changes. */
		gpu_flush();

		rle.data = pgf->data;
		rle.at   = (size_t)MIN(glyph->ptr, pgf->data_size) * 2;
		rle.end  = (size_t)pgf->data_size * 2;
		rle.left = 0;

		/* The two weights are rounded in opposite directions; down for the left neighbour, up for the pixel itself.
		 *
		 * This blending equation was inferred from test runs on a PSP-1000 with different prefill values when calling `sceFontGetCharGlyphImage_Clip`.
		 *
		 * The rounding choice makes the pair sum to exactly the max value of the pixel format (15 for 4bpp, 255 for 8bpp) whenever both samples are full ink, for every fraction,
		 * which may be the intention. Without a fraction, it is just the pixel. */
#define BLEND(a, b) (((a) * scale * fraction) / 64 + ((b) * scale * (64 - fraction) + 63) / 64)
		if (columns)
		{
			memset(lines, 0, sizeof(lines));
			for (xx = 0; xx < to_x; xx++)
			{
				const u8 *before = lines[~xx & 1];
				u8 *pixels       = lines[xx & 1];

				if (xx < glyph->w)
					decode_line(&rle, pixels, glyph->h);
				else
					memset(pixels, 0, glyph->h);
				if (xx >= from_x)
					for (yy = from_y; yy < to_y; yy++)
						add_pixel(&image, x + xx, y + yy, BLEND(before[yy], pixels[yy]));
			}
		}
		else
		{
			u8 *pixels       = lines[0];
			pixels[glyph->w] = 0;
			for (yy = 0; yy < to_y; yy++)
			{
				decode_line(&rle, pixels, glyph->w);
				if (yy >= from_y)
					for (xx = from_x; xx < to_x; xx++)
						add_pixel(&image, x + xx, y + yy, BLEND(xx ? pixels[xx - 1] : 0, pixels[xx]));
			}
		}
#undef BLEND
	}

	gpu_memory_written(image.bufferPtr, buffer_extent(&image));
}

/* An array that the header has the length of. */
static bool state_array(PointerWrap *p, void *data, int count, size_t size)
{
	if (state_count(p, count, size) != count)
	{
		state_fail(p);
		return false;
	}
	state_do(p, data, count * size);
	return true;
}

static void release_data(u8 *data)
{
	free(data);
}

static void do_state(PointerWrap *p, pgf_t *pgf)
{
	const int ver = state_section(p, "PGF", 1, 2);
	int unused[7 * 4];
	int lengths[TABLES];
	int *table;
	char name[sizeof(pgf->header.fontName) + 1];
	int first, i, k;

	if (!ver)
		return;

	if (state_loading(p))
		pgf_close(pgf);
	STATE_DO(p, pgf->header);
	STATE_DO(p, pgf->rev3);
	STATE_DO(p, pgf->data_size);
	if (state_loading(p))
	{
		if (state_failed(p) || pgf->data_size > state_remaining(p) || !check_header(pgf) || !allocate(pgf) ||
				!(pgf->file = (u8 *)malloc(pgf->data_size + 1)))
		{
			pgf->data_size = 0;
			state_fail(p);
			return;
		}
		pgf->data    = pgf->file;
		pgf->release = release_data;
	}
	state_do(p, (u8 *)pgf->data, pgf->data_size);

	memcpy(name, pgf->header.fontName, sizeof(name) - 1);
	name[sizeof(name) - 1] = '\0';
	state_string(p, name, sizeof(name));

	table_lengths(pgf, lengths);
	table = pgf->tables;
	for (i = 0; i < TABLES; i++)
		for (k = 0; k < 2; k++, table += lengths[i])
			if (!state_array(p, table, lengths[i], sizeof(int)))
				return;
	/* Nothing ever had anything there. */
	memset(unused, 0, sizeof(unused));
	if (!state_array(p, unused, pgf->header.revision == 3 ? 7 * 4 : 4, sizeof(int)))
		return;
	if (!state_array(p, pgf->charmap, pgf->header.charMapLength, sizeof(int)))
		return;

	for (k = 0; k < 2; k++)
	{
		const int count     = pgf->header.charPointerLength;
		pgf_glyph_t *glyphs = pgf->glyphs + k * count;

		if (ver >= 2)
		{
			if (!state_array(p, glyphs, count, sizeof(*glyphs)))
				return;
			continue;
		}
		if (state_count(p, count, sizeof(*glyphs) - sizeof(int)) != count)
		{
			state_fail(p);
			return;
		}
		for (i = 0; i < count; i++)
		{
			state_do(p, &glyphs[i], OLD_GLYPH_FRONT);
			state_do(p, (u8 *)&glyphs[i] + OLD_GLYPH_BACK, sizeof(*glyphs) - OLD_GLYPH_BACK);
		}
	}
	first = pgf->header.firstGlyph;
	STATE_DO(p, first);

	state_section_end(p, "PGF");
}

void pgf_do_state(PointerWrap *p, pgf_t *pgf)
{
	do_state(p, pgf);
	/* Half of one can't be used. */
	if (state_loading(p) && state_failed(p))
		pgf_close(pgf);
}
