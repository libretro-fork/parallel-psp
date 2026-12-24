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

#include <string.h>

#include "Common/Data/Encoding/Utf8Char.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceCcc.h"

/* Conversions between UTF-8, UTF-16 and Shift JIS, straight from and to the guest's memory. */

#define INVALID_CHAR 0xFFFFFFFF

static u16 errorUTF8;
static u16 errorUTF16;
static u16 errorSJIS;

/* These tables are in PSP memory and map all 64k possible u16 values. */
static u32 ucs2jisTable;
static u32 jis2ucsTable;

void __CccInit(void)
{
	errorUTF8    = 0;
	errorUTF16   = 0;
	errorSJIS    = 0;
	ucs2jisTable = 0;
	jis2ucsTable = 0;
}

void __CccDoState(PointerWrap *p)
{
	if (!state_section(p, "sceCcc", 1, 1))
		return;
	STATE_DO(p, errorUTF8);
	STATE_DO(p, errorUTF16);
	STATE_DO(p, errorSJIS);
	STATE_DO(p, ucs2jisTable);
	STATE_DO(p, jis2ucsTable);
	state_section_end(p, "sceCcc");
}

/* Text that is read: it ends with a 0, or where the memory does. */
typedef struct
{
	const u8 *data;
	int index;      /* in bytes */
	int size;
} text_t;

/* Takes the next one and says what it is, 0 at the end. */
typedef u32 (*decode_t)(text_t *text);
/* Writes it, and returns how many bytes that took. */
typedef int (*encode_t)(u8 *dst, u32 c);
/* How many that will be. */
typedef int (*measure_t)(u32 c);

typedef struct
{
	decode_t decode;
	encode_t encode;
	measure_t measure;
	int unit;
} encoding_t;

static bool open_text(text_t *text, u32 address, int unit)
{
	if (!IsValidRange(address, unit))
		return false;
	text->data  = GetPointerUnchecked(address);
	text->index = 0;
	text->size  = (int)MaxSizeAtAddress(address) & ~(unit - 1);
	return true;
}

static u32 decode_utf8(text_t *text)
{
	if (text->index >= text->size)
		return 0;
	/* What comes after the end is not part of it. */
	if (text->data[text->index] == 0)
	{
		text->index++;
		return 0;
	}
	return u8_nextchar((const char *)text->data, &text->index, text->size);
}

static int measure_utf8(u32 c)
{
	return c < 0x80 ? 1 : c < 0x800 ? 2 : c < 0x10000 ? 3 : c < 0x110000 ? 4 : 0;
}

static int encode_utf8(u8 *dst, u32 c)
{
	return u8_wc_toutf8((char *)dst, c);
}

static u32 next_utf16_unit(text_t *text)
{
	const u8 *data = text->data + text->index;

	if (text->index >= text->size)
		return 0;
	text->index += 2;
	return data[0] | data[1] << 8;
}

static u32 decode_utf16(text_t *text)
{
	const u32 u = next_utf16_unit(text);

	/* Surrogate pair.  UTF-16 is so simple.  We assume it's valid. */
	if ((u & 0xF800) == 0xD800)
		return 0x10000 + (((u & 0x3FF) << 10) | (next_utf16_unit(text) & 0x3FF));
	return u;
}

static int measure_utf16(u32 c)
{
	return c >= 0x10000 ? 4 : 2;
}

static int write_utf16_unit(u8 *dst, u32 unit)
{
	dst[0] = (u8)unit;
	dst[1] = (u8)(unit >> 8);
	return 2;
}

static int encode_utf16(u8 *dst, u32 c)
{
	if (c < 0x10000)
		return write_utf16_unit(dst, c);
	c -= 0x10000;
	write_utf16_unit(dst, 0xD800 + ((c >> 10) & 0x3FF));
	write_utf16_unit(dst + 2, 0xDC00 + (c & 0x3FF));
	return 4;
}

/* A character of JIS X 0201 as it is, or the row and cell of one of JIS X 0208, both + 0x20. */
static u32 decode_sjis(text_t *text)
{
	bool emojiAdjust = false;
	u32 j;
	int row;

	if (text->index >= text->size)
		return 0;
	j = text->data[text->index++];

	switch (j >> 4)
	{
	case 0x8:
	case 0x9:
	case 0xE:
		if (j == 0x80)
			return INVALID_CHAR;
		row = ((j & 0x3F) << 1) - 0x01;
		break;

	case 0xF:
		emojiAdjust = true;
		if (j < 0xF4)
			row = ((j & 0x7F) << 1) - 0x59;
		else if (j < 0xFD)
			row = ((j & 0x7F) << 1) - 0x1B;
		else
			return j;
		break;

	/* Anything else (i.e. <= 0x7x, 0xAx, 0xBx, 0xCx, and 0xDx) is JIS X 0201, return directly. */
	default:
		return j;
	}

	/* Okay, if we didn't return, it's time for the second byte (the cell.) The end of the text is
	 * not one, and left for the next call. */
	if (text->index >= text->size || text->data[text->index] == 0)
		return INVALID_CHAR;
	j = text->data[text->index++];
	/* Not a valid second byte. */
	if (j < 0x40 || j == 0x7F || j >= 0xFD)
		return INVALID_CHAR;

	if (j >= 0x9F)
	{
		/* This range means the row was even. */
		row++;
		j -= 0x7E;
	}
	else
	{
		/* Yuck.  They wrapped around 0x7F, so we subtract one less. */
		j -= j >= 0x80 ? 0x20 : 0x20 - 1;

		if (emojiAdjust)
		{
			/* These are shoved in where they'll fit. */
			if (row == 0x87)            /* First byte was 0xF0. */
				row = 0x81;
			else if (row == 0x8B)       /* First byte was 0xF2. */
				row = 0x85;
			else if (row == 0xCD)       /* First byte was 0xF4. */
				row = 0x8F;
		}
	}

	/* j is already the cell + 0x20. */
	return ((row + 0x20) << 8) | j;
}

static int measure_sjis(u32 c)
{
	return c < 0x100 ? 1 : 2;
}

static int encode_sjis(u8 *dst, u32 c)
{
	const int row  = (int)(c >> 8) - 0x20;
	const int cell = c & 0xFF;

	/* JIS X 0201. */
	if (c < 0x100)
	{
		dst[0] = (u8)c;
		return 1;
	}

	if (row < 0x3F)
		dst[0] = (u8)(0x80 + ((row + 1) >> 1));
	else if (row < 0x5F)
		/* Reduce by 0x40 to account for the above range. */
		dst[0] = (u8)(0xE0 + ((row - 0x40 + 1) >> 1));
	else
		/* Rows 0x5F-0x7F and 0x80+ are not encodable. */
		return 0;

	if (row & 1)
		/* Subtract one to shift around 0x7F. */
		dst[1] = (u8)(cell < 0x60 ? cell + 0x20 - 1 : cell + 0x20);
	else
		dst[1] = (u8)(cell + 0x7E);
	return 2;
}

static const encoding_t utf8  = { decode_utf8,  encode_utf8,  measure_utf8,  1 };
static const encoding_t utf16 = { decode_utf16, encode_utf16, measure_utf16, 2 };
static const encoding_t sjis  = { decode_sjis,  encode_sjis,  measure_sjis,  1 };

/* alt if it's outside the table or blank in the table. */
static u32 ucs_to_jis(u32 c, u32 alt)
{
	const u32 address = ucs2jisTable + c * 2;
	/* JIS can only be 16-bit at most, UCS can be 32 (even if the table only supports UCS-2.) */
	const u32 jis     = c <= 0xFFFF && IsValidRange(address, 2) ? ReadUnchecked_U16(address) : 0;

	return jis != 0 ? jis : alt & 0xFFFF;
}

static u32 jis_to_ucs(u32 c, u32 alt)
{
	const u32 address = jis2ucsTable + (c & 0xFFFF) * 2;
	const u32 ucs     = IsValidRange(address, 2) ? ReadUnchecked_U16(address) : 0;

	return ucs != 0 ? ucs : alt;
}

/* Returns how many characters there were. What does not fit in dstSize bytes is left out. */
static int convert(u32 dstAddr, u32 dstSize, u32 srcAddr, const encoding_t *to, const encoding_t *from, u32 (*map)(u32 c, u32 alt), u32 alt)
{
	text_t text;
	u8 *dst;
	u32 size;
	u32 at = 0;
	int n  = 0;
	u32 c;

	if (!open_text(&text, srcAddr, from->unit) || !IsValidRange(dstAddr, to->unit))
		return hleLogError(LOG_sceMisc, 0, "invalid pointers");
	if (map && !IsValidRange(map == ucs_to_jis ? ucs2jisTable : jis2ucsTable, 2))
		return hleLogError(LOG_sceMisc, 0, "table not loaded");

	dst  = GetPointerWriteUnchecked(dstAddr);
	/* Down if it represents half a character. */
	size = ClampValidSizeAt(dstAddr, dstSize & ~(u32)(to->unit - 1));
	while ((c = from->decode(&text)) != 0)
	{
		if (at + to->measure(c) >= size)
			break;
		at += to->encode(dst + at, map ? map(c, alt) : c);
		n++;
	}
	if (at < size)
		memset(dst + at, 0, to->unit);
	return hleLogDebug(LOG_sceMisc, n);
}

static void sceCccSetTable(u32 jis2ucs, u32 ucs2jis)
{
	/* Both tables jis2ucs and ucs2jis have a size of 0x20000 bytes. */
	DEBUG_LOG(LOG_sceMisc, "sceCccSetTable(%08x, %08x)", jis2ucs, ucs2jis);
	ucs2jisTable = ucs2jis;
	jis2ucsTable = jis2ucs;
	hleNoLogVoid();
}

static int sceCccUTF8toUTF16(u32 dstAddr, u32 dstSize, u32 srcAddr)
{
	return convert(dstAddr, dstSize, srcAddr, &utf16, &utf8, NULL, 0);
}

static int sceCccUTF8toSJIS(u32 dstAddr, u32 dstSize, u32 srcAddr)
{
	return convert(dstAddr, dstSize, srcAddr, &sjis, &utf8, ucs_to_jis, errorSJIS);
}

static int sceCccUTF16toUTF8(u32 dstAddr, u32 dstSize, u32 srcAddr)
{
	return convert(dstAddr, dstSize, srcAddr, &utf8, &utf16, NULL, 0);
}

static int sceCccUTF16toSJIS(u32 dstAddr, u32 dstSize, u32 srcAddr)
{
	return convert(dstAddr, dstSize, srcAddr, &sjis, &utf16, ucs_to_jis, errorSJIS);
}

static int sceCccSJIStoUTF8(u32 dstAddr, u32 dstSize, u32 srcAddr)
{
	return convert(dstAddr, dstSize, srcAddr, &utf8, &sjis, jis_to_ucs, errorUTF8);
}

static int sceCccSJIStoUTF16(u32 dstAddr, u32 dstSize, u32 srcAddr)
{
	return convert(dstAddr, dstSize, srcAddr, &utf16, &sjis, jis_to_ucs, errorUTF16);
}

static int count_characters(u32 address, const encoding_t *encoding)
{
	text_t text;
	int n = 0;

	if (!open_text(&text, address, encoding->unit))
		return hleLogError(LOG_sceMisc, 0, "invalid pointer");
	while (encoding->decode(&text) != 0)
		n++;
	return hleLogDebug(LOG_sceMisc, n);
}

/* In bytes, unlike the other two. */
static int sceCccStrlenUTF8(u32 strAddr)
{
	const u8 *text = GetPointerOrNull(strAddr);
	const u8 *end;

	if (!text)
		return hleLogError(LOG_sceMisc, 0, "invalid pointer");
	end = (const u8 *)memchr(text, 0, MaxSizeAtAddress(strAddr));
	return hleLogDebug(LOG_sceMisc, end ? (int)(end - text) : (int)MaxSizeAtAddress(strAddr));
}

static int sceCccStrlenUTF16(u32 strAddr)
{
	return count_characters(strAddr, &utf16);
}

static int sceCccStrlenSJIS(u32 strAddr)
{
	return count_characters(strAddr, &sjis);
}

/* Writes the character where the pointer at that address points, and moves it past that. Returns
 * where to. */
static u32 encode_at(u32 dstAddrAddr, u32 c, const encoding_t *encoding)
{
	u8 bytes[4];
	u32 address;
	int size;

	if (!IsValidRange(dstAddrAddr, 4) || !IsValidRange(ReadUnchecked_U32(dstAddrAddr), encoding->unit))
		return hleLogError(LOG_sceMisc, 0, "invalid pointer");
	address = ReadUnchecked_U32(dstAddrAddr);
	size    = encoding->encode(bytes, c);
	MemcpyToGuest(address, bytes, size);
	WriteUnchecked_U32(address + size, dstAddrAddr);
	return hleLogDebug(LOG_sceMisc, address + size);
}

static u32 sceCccEncodeUTF8(u32 dstAddrAddr, u32 ucs)
{
	return encode_at(dstAddrAddr, ucs, &utf8);
}

static void sceCccEncodeUTF16(u32 dstAddrAddr, u32 ucs)
{
	/* Anything above 0x10FFFF is unencodable, and 0xD800 - 0xDFFF are reserved for surrogate pairs. */
	if (ucs > 0x10FFFF || (ucs & 0xD800) == 0xD800)
		ucs = errorUTF16;
	encode_at(dstAddrAddr, ucs, &utf16);
}

static u32 sceCccEncodeSJIS(u32 dstAddrAddr, u32 jis)
{
	return encode_at(dstAddrAddr, jis, &sjis);
}

/* The character where the pointer at that address points, which moves past it. */
static u32 decode_at(u32 srcAddrAddr, const encoding_t *encoding, u32 alt)
{
	text_t text;
	u32 address;
	u32 c;

	/* Should crash? */
	if (!IsValidRange(srcAddrAddr, 4) || !open_text(&text, ReadUnchecked_U32(srcAddrAddr), encoding->unit))
		return hleLogError(LOG_sceMisc, 0, "invalid pointer");
	address = ReadUnchecked_U32(srcAddrAddr);
	c       = encoding->decode(&text);
	WriteUnchecked_U32(address + text.index, srcAddrAddr);
	return hleLogDebug(LOG_sceMisc, c == INVALID_CHAR ? alt : c);
}

static u32 sceCccDecodeUTF8(u32 dstAddrAddr)
{
	return decode_at(dstAddrAddr, &utf8, errorUTF8);
}

static u32 sceCccDecodeUTF16(u32 dstAddrAddr)
{
	/* TODO: Does it do any detection of BOM? */
	return decode_at(dstAddrAddr, &utf16, errorUTF16);
}

static u32 sceCccDecodeSJIS(u32 dstAddrAddr)
{
	return decode_at(dstAddrAddr, &sjis, errorSJIS);
}

static int sceCccIsValidUTF8(u32 c)
{
	return hleLogWarning(LOG_sceMisc, c != 0, "UNIMPL");
}

static int sceCccIsValidUTF16(u32 c)
{
	return hleLogWarning(LOG_sceMisc, c != 0, "UNIMPL");
}

static int sceCccIsValidSJIS(u32 c)
{
	return hleLogWarning(LOG_sceMisc, c != 0, "UNIMPL");
}

static int sceCccIsValidUCS2(u32 c)
{
	return hleLogWarning(LOG_sceMisc, c != 0, "UNIMPL");
}

static int sceCccIsValidUCS4(u32 c)
{
	return hleLogWarning(LOG_sceMisc, c != 0, "UNIMPL");
}

static int sceCccIsValidJIS(u32 c)
{
	return hleLogWarning(LOG_sceMisc, c != 0, "UNIMPL");
}

static int sceCccIsValidUnicode(u32 c)
{
	return hleLogWarning(LOG_sceMisc, c != 0, "UNIMPL");
}

static u32 set_error_char(u16 *error, u32 c)
{
	const u32 previous = *error;

	*error = (u16)c;
	return hleLogDebug(LOG_sceMisc, previous);
}

static u32 sceCccSetErrorCharUTF8(u32 c)
{
	return set_error_char(&errorUTF8, c);
}

static u32 sceCccSetErrorCharUTF16(u32 c)
{
	return set_error_char(&errorUTF16, c);
}

static u32 sceCccSetErrorCharSJIS(u32 c)
{
	return set_error_char(&errorSJIS, c);
}

static u32 sceCccUCStoJIS(u32 c, u32 alt)
{
	if (!IsValidRange(ucs2jisTable, 2))
		return hleLogError(LOG_sceMisc, alt, "table not loaded");
	return hleLogDebug(LOG_sceMisc, ucs_to_jis(c, alt));
}

static u32 sceCccJIStoUCS(u32 c, u32 alt)
{
	if (!IsValidRange(jis2ucsTable, 2))
		return hleLogError(LOG_sceMisc, alt, "table not loaded");
	return hleLogDebug(LOG_sceMisc, jis_to_ucs(c, alt));
}

HLE_WRAP2(HLE_VOID, sceCccSetTable, N, N)
HLE_WRAP3(HLE_RET, sceCccUTF8toUTF16, N, N, N)
HLE_WRAP3(HLE_RET, sceCccUTF8toSJIS, N, N, N)
HLE_WRAP3(HLE_RET, sceCccUTF16toUTF8, N, N, N)
HLE_WRAP3(HLE_RET, sceCccUTF16toSJIS, N, N, N)
HLE_WRAP3(HLE_RET, sceCccSJIStoUTF8, N, N, N)
HLE_WRAP3(HLE_RET, sceCccSJIStoUTF16, N, N, N)
HLE_WRAP1(HLE_RET, sceCccStrlenUTF8, N)
HLE_WRAP1(HLE_RET, sceCccStrlenUTF16, N)
HLE_WRAP1(HLE_RET, sceCccStrlenSJIS, N)
HLE_WRAP2(HLE_RET, sceCccEncodeUTF8, N, N)
HLE_WRAP2(HLE_VOID, sceCccEncodeUTF16, N, N)
HLE_WRAP2(HLE_RET, sceCccEncodeSJIS, N, N)
HLE_WRAP1(HLE_RET, sceCccDecodeUTF8, N)
HLE_WRAP1(HLE_RET, sceCccDecodeUTF16, N)
HLE_WRAP1(HLE_RET, sceCccDecodeSJIS, N)
HLE_WRAP1(HLE_RET, sceCccIsValidUTF8, N)
HLE_WRAP1(HLE_RET, sceCccIsValidUTF16, N)
HLE_WRAP1(HLE_RET, sceCccIsValidSJIS, N)
HLE_WRAP1(HLE_RET, sceCccIsValidUCS2, N)
HLE_WRAP1(HLE_RET, sceCccIsValidUCS4, N)
HLE_WRAP1(HLE_RET, sceCccIsValidJIS, N)
HLE_WRAP1(HLE_RET, sceCccIsValidUnicode, N)
HLE_WRAP1(HLE_RET, sceCccSetErrorCharUTF8, N)
HLE_WRAP1(HLE_RET, sceCccSetErrorCharUTF16, N)
HLE_WRAP1(HLE_RET, sceCccSetErrorCharSJIS, N)
HLE_WRAP2(HLE_RET, sceCccUCStoJIS, N, N)
HLE_WRAP2(HLE_RET, sceCccJIStoUCS, N, N)

static const HLEFunction sceCcc[] = {
	{0XB4D1CBBF, &Wrap_sceCccSetTable,          "sceCccSetTable",          'v', "xx" },
	{0X00D1378F, &Wrap_sceCccUTF8toUTF16,       "sceCccUTF8toUTF16",       'i', "xxx"},
	{0X6F82EE03, &Wrap_sceCccUTF8toSJIS,        "sceCccUTF8toSJIS",        'i', "xxx"},
	{0X41B724A5, &Wrap_sceCccUTF16toUTF8,       "sceCccUTF16toUTF8",       'i', "xxx"},
	{0XF1B73D12, &Wrap_sceCccUTF16toSJIS,       "sceCccUTF16toSJIS",       'i', "xxx"},
	{0XA62E6E80, &Wrap_sceCccSJIStoUTF8,        "sceCccSJIStoUTF8",        'i', "xxx"},
	{0XBEB47224, &Wrap_sceCccSJIStoUTF16,       "sceCccSJIStoUTF16",       'i', "xxx"},
	{0XB7D3C112, &Wrap_sceCccStrlenUTF8,        "sceCccStrlenUTF8",        'i', "x"  },
	{0X4BDEB2A8, &Wrap_sceCccStrlenUTF16,       "sceCccStrlenUTF16",       'i', "x"  },
	{0XD9392CCB, &Wrap_sceCccStrlenSJIS,        "sceCccStrlenSJIS",        'i', "x"  },
	{0X92C05851, &Wrap_sceCccEncodeUTF8,        "sceCccEncodeUTF8",        'x', "xx" },
	{0X8406F469, &Wrap_sceCccEncodeUTF16,       "sceCccEncodeUTF16",       'v', "xx" },
	{0X068C4320, &Wrap_sceCccEncodeSJIS,        "sceCccEncodeSJIS",        'x', "xx" },
	{0XC6A8BEE2, &Wrap_sceCccDecodeUTF8,        "sceCccDecodeUTF8",        'x', "x"  },
	{0XE0CF8091, &Wrap_sceCccDecodeUTF16,       "sceCccDecodeUTF16",       'x', "x"  },
	{0X953E6C10, &Wrap_sceCccDecodeSJIS,        "sceCccDecodeSJIS",        'x', "x"  },
	{0X90521AC5, &Wrap_sceCccIsValidUTF8,       "sceCccIsValidUTF8",       'i', "x"  },
	{0XCC0A8BDA, &Wrap_sceCccIsValidUTF16,      "sceCccIsValidUTF16",      'i', "x"  },
	{0X67BF0D19, &Wrap_sceCccIsValidSJIS,       "sceCccIsValidSJIS",       'i', "x"  },
	{0X76E33E9C, &Wrap_sceCccIsValidUCS2,       "sceCccIsValidUCS2",       'i', "x"  },
	{0XD2B18485, &Wrap_sceCccIsValidUCS4,       "sceCccIsValidUCS4",       'i', "x"  },
	{0XA2D5D209, &Wrap_sceCccIsValidJIS,        "sceCccIsValidJIS",        'i', "x"  },
	{0XBD11EEF3, &Wrap_sceCccIsValidUnicode,    "sceCccIsValidUnicode",    'i', "x"  },
	{0X17E1D813, &Wrap_sceCccSetErrorCharUTF8,  "sceCccSetErrorCharUTF8",  'x', "x"  },
	{0XB8476CF4, &Wrap_sceCccSetErrorCharUTF16, "sceCccSetErrorCharUTF16", 'x', "x"  },
	{0XC56949AD, &Wrap_sceCccSetErrorCharSJIS,  "sceCccSetErrorCharSJIS",  'x', "x"  },
	{0X70ECAA10, &Wrap_sceCccUCStoJIS,          "sceCccUCStoJIS",          'x', "xx" },
	{0XFB7846E2, &Wrap_sceCccJIStoUCS,          "sceCccJIStoUCS",          'x', "xx" },
};

void Register_sceCcc(void)
{
	RegisterHLEModule("sceCcc", ARRAY_SIZE(sceCcc), sceCcc);
}
