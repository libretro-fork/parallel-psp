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

/* Thanks to the JPCSP project! This sceFont implementation is basically a take on JPCSP's font code. */

#pragma once

#include <stddef.h>
#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/Serializer.h"

enum
{
	FONT_PGF_BMP_H_ROWS  = 0x01,
	FONT_PGF_BMP_V_ROWS  = 0x02,
	FONT_PGF_BMP_OVERLAY = 0x03,
	/* Metric names according to JPCSP findings */
	FONT_PGF_METRIC_DIMENSION_INDEX = 0x04,
	FONT_PGF_METRIC_BEARING_X_INDEX = 0x08,
	FONT_PGF_METRIC_BEARING_Y_INDEX = 0x10,
	FONT_PGF_METRIC_ADVANCE_INDEX   = 0x20
};

enum
{
	FONT_FAMILY_SANS_SERIF = 1,
	FONT_FAMILY_SERIF      = 2
};

enum
{
	FONT_STYLE_REGULAR     = 1,
	FONT_STYLE_ITALIC      = 2,
	FONT_STYLE_BOLD        = 5,
	FONT_STYLE_BOLD_ITALIC = 6,
	FONT_STYLE_DB          = 103 /* Demi-Bold / semi-bold */
};

enum
{
	FONT_LANGUAGE_JAPANESE = 1,
	FONT_LANGUAGE_LATIN    = 2,
	FONT_LANGUAGE_KOREAN   = 3,
	FONT_LANGUAGE_CHINESE  = 4
};

enum
{
	PSP_FONT_PIXELFORMAT_4     = 0, /* 2 pixels packed in 1 byte (natural order) */
	PSP_FONT_PIXELFORMAT_4_REV = 1, /* 2 pixels packed in 1 byte (reversed order) */
	PSP_FONT_PIXELFORMAT_8     = 2, /* 1 pixel in 1 byte */
	PSP_FONT_PIXELFORMAT_24    = 3, /* 1 pixel in 3 bytes (RGB) */
	PSP_FONT_PIXELFORMAT_32    = 4  /* 1 pixel in 4 bytes (RGBA) */
};

/* The game's, up to PGFFontInfo. */
typedef struct
{
	float fontH;
	float fontV;
	float fontHRes;
	float fontVRes;
	float fontWeight;
	u16 fontFamily;
	u16 fontStyle;
	/* Check. */
	u16 fontStyleSub;
	u16 fontLanguage;
	u16 fontRegion;
	u16 fontCountry;
	char fontName[64];
	char fontFileName[64];
	u32 fontAttributes;
	u32 fontExpire;
} PGFFontStyle;

typedef struct
{
	/* A PSP_FONT_PIXELFORMAT_*, or whatever else the game wrote there. */
	u32 pixelFormat;
	s32 xPos64;
	s32 yPos64;
	u16 bufWidth;
	u16 bufHeight;
	u16 bytesPerLine;
	u16 pad;
	u32 bufferPtr;
} GlyphImage;

typedef struct
{
	u32 bitmapWidth;
	u32 bitmapHeight;
	u32 bitmapLeft;
	u32 bitmapTop;
	/* Glyph metrics (in 26.6 signed fixed-point). */
	u32 sfp26Width;
	u32 sfp26Height;
	s32 sfp26Ascender;
	s32 sfp26Descender;
	s32 sfp26BearingHX;
	s32 sfp26BearingHY;
	s32 sfp26BearingVX;
	s32 sfp26BearingVY;
	s32 sfp26AdvanceH;
	s32 sfp26AdvanceV;
	s16 shadowFlags;
	s16 shadowId;
} PGFCharInfo;

typedef struct
{
	/* Glyph metrics (in 26.6 signed fixed-point): width, height, ascender, descender, left x, base y,
	 * center x (the least of them), top y, and the advance in x and y. */
	s32 maxGlyphI[10];
	/* The same as float. */
	float maxGlyphF[10];
	/* Bitmap dimensions. */
	s16 maxGlyphWidth;
	s16 maxGlyphHeight;
	s32 numGlyphs;
	s32 shadowMapLength; /* Number of elements in the font's shadow charmap. */
	/* Font style (used by font comparison functions). */
	PGFFontStyle fontStyle;
	u8 BPP; /* Font's BPP. */
	u8 pad[3];
} PGFFontInfo;

/* The file's. */
#pragma pack(push,1)
typedef struct
{
	u16 headerOffset;
	u16 headerSize;

	char PGFMagic[4];
	s32 revision;
	s32 version;

	s32 charMapLength;
	s32 charPointerLength;
	s32 charMapBpe;
	s32 charPointerBpe;

	/* TODO: This has values in it (0404)... */
	u8 pad1[2];
	u8 bpp;
	u8 pad2[1];

	s32 hSize;
	s32 vSize;
	s32 hResolution;
	s32 vResolution;

	u8 pad3[1];
	char fontName[64];
	char fontType[64];
	u8 pad4[1];

	u16 firstGlyph;
	u16 lastGlyph;

	/* TODO: This has a few 01s in it in the official fonts. */
	u8 pad5[26];

	/* As in PGFFontInfo, but the size at the end. */
	s32 maxMetrics[6];
	s32 maxAdvance[2];
	s32 maxSize[2];
	u16 maxGlyphWidth;
	u16 maxGlyphHeight;
	u8 pad6[2];

	u8 dimTableLength;
	u8 xAdjustTableLength;
	u8 yAdjustTableLength;
	u8 advanceTableLength;
	u8 pad7[102];

	s32 shadowMapLength;
	s32 shadowMapBpe;
	float unknown1;
	s32 shadowScale[2];
	u8 pad8[8];
} PGFHeader;
#pragma pack(pop)

typedef struct
{
	s32 compCharMapBpe1;
	s32 compCharMapLength1;
	s32 compCharMapBpe2;
	s32 compCharMapLength2;
	u32 unknown;
} PGFHeaderRev3Extra;

typedef struct
{
	int w;
	int h;
	int left;
	int top;
	int flags;
	int shadowFlags;
	int shadowID;
	int advanceH;
	int advanceV;
	int dimensionWidth, dimensionHeight;
	int xAdjustH, xAdjustV;
	int yAdjustH, yAdjustV;
	u32 ptr;
} pgf_glyph_t;

typedef struct
{
	PGFHeader header;
	PGFHeaderRev3Extra rev3;

	/* The whole file, if it came from one, and what frees it. The images of the characters are in it. */
	u8 *file;
	void (*release)(u8 *file);
	const u8 *data;
	u32 data_size;

	/* All of these are one block. glyphs has the shadows' after the others, with charPointerLength of each.
	 * The tables are the dimension, x adjustment, y adjustment, advance and the two for compression,
	 * which are only for save states: each of them twice. */
	pgf_glyph_t *glyphs;
	int *tables;
	int *charmap;
	/* Created by ttf2pgf. */
	bool incomplete;
} pgf_t;

#ifdef __cplusplus
extern "C" {
#endif

/* Takes the file, which goes with the font, also if it can't be used: then false. */
bool pgf_open(pgf_t *pgf, u8 *file, size_t size, void (*release)(u8 *file));
void pgf_close(pgf_t *pgf);

/* False, and everything is 0, if there is neither of the characters. */
bool pgf_char_info(const pgf_t *pgf, int code, int alternative, bool shadow, PGFCharInfo *info);
/* All but the style. */
void pgf_font_info(const pgf_t *pgf, PGFFontInfo *info);
/* Into the guest's memory. A negative clip is none on that side. */
void pgf_draw(const pgf_t *pgf, const GlyphImage *image, int clip_x, int clip_y, int clip_width, int clip_height,
		int code, int alternative, bool shadow);

void pgf_do_state(PointerWrap *p, pgf_t *pgf);

#ifdef __cplusplus
}
#endif
