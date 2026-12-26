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
#include "GPU/ge_constants.h"

const char *GeBufferFormatToString(GEBufferFormat fmt)
{
	switch (fmt)
	{
		case GE_FORMAT_4444:    return "4444";
		case GE_FORMAT_5551:    return "5551";
		case GE_FORMAT_565:     return "565";
		case GE_FORMAT_8888:    return "8888";
		case GE_FORMAT_DEPTH16: return "DEPTH16";
		case GE_FORMAT_CLUT8:   return "CLUT8";
		default:                return "N/A";
	}
}

const char *GeTextureFormatToString(GETextureFormat tfmt)
{
	static const char *const names[] = { "565", "5551", "4444", "8888", "CLUT4", "CLUT8", "CLUT16", "CLUT32", "DXT1", "DXT3", "DXT5" };

	return tfmt <= GE_TFMT_DXT5 ? names[tfmt] : "N/A";
}

const char *GeClutFormatToString(GETextureFormat tfmt, GEPaletteFormat pfmt)
{
	/* From GE_TFMT_CLUT4 on */
	static const char *const names[4][4] =
	{
		{ "CLUT4_565",  "CLUT4_5551",  "CLUT4_4444",  "CLUT4_8888" },
		{ "CLUT8_565",  "CLUT8_5551",  "CLUT8_4444",  "CLUT8_8888" },
		{ "CLUT16_565", "CLUT16_5551", "CLUT16_4444", "CLUT16_8888" },
		{ "CLUT32_565", "CLUT32_5551", "CLUT32_4444", "CLUT32_8888" }
	};

	if (!IsClutFormat(tfmt))
		return GeTextureFormatToString(tfmt);
	return pfmt <= GE_CMODE_32BIT_ABGR8888 ? names[tfmt - GE_TFMT_CLUT4][pfmt] : "N/A";
}
