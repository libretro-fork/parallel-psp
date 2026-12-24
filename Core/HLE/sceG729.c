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

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceG729.h"

static const HLEFunction sceG729[] = {
	{0x13F1028A, NULL, "sceG729DecodeExit", '?', ""},
	{0x17C11696, NULL, "sceG729DecodeInitResource", '?', ""},
	{0x3489D1F3, NULL, "sceG729DecodeCore", '?', ""},
	{0x55E14F75, NULL, "sceG729DecodeInit", '?', ""},
	{0x5A409D1B, NULL, "sceG729EncodeExit", '?', ""},
	{0x74804D93, NULL, "sceG729DecodeReset", '?', ""},
	{0x890B86AE, NULL, "sceG729DecodeTermResource", '?', ""},
	{0x8C87A2CA, NULL, "sceG729EncodeReset", '?', ""},
	{0x94714D50, NULL, "sceG729EncodeTermResource", '?', ""},
	{0xAA1E5462, NULL, "sceG729EncodeInitResource", '?', ""},
	{0xCFCD367C, NULL, "sceG729EncodeInit", '?', ""},
	{0xDB7259D5, NULL, "sceG729EncodeCore", '?', ""},
};

void Register_sceG729(void)
{
	RegisterHLEModule("sceG729", ARRAY_SIZE(sceG729), sceG729);
}
