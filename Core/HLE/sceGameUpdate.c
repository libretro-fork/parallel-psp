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
#include "Core/HLE/sceGameUpdate.h"

static u32 sceGameUpdateInit(void) {
	return hleLogError(LOG_sceUtility, 0, "UNIMPL");
}

static u32 sceGameUpdateTerm(void) {
	return hleLogError(LOG_sceUtility, 0, "UNIMPL");
}

static u32 sceGameUpdateRun(void) {
	return hleLogError(LOG_sceUtility, 0, "UNIMPL");
}

static u32 sceGameUpdateAbort(void) {
	return hleLogError(LOG_sceUtility, 0, "UNIMPL");
}

HLE_WRAP0(HLE_RET, sceGameUpdateInit)
HLE_WRAP0(HLE_RET, sceGameUpdateTerm)
HLE_WRAP0(HLE_RET, sceGameUpdateRun)
HLE_WRAP0(HLE_RET, sceGameUpdateAbort)

static const HLEFunction sceGameUpdate[] = {
	{0xCBE69FB3, &Wrap_sceGameUpdateInit, "sceGameUpdateInit", 'x', ""},
	{0xBB4B68DE, &Wrap_sceGameUpdateTerm, "sceGameUpdateTerm", 'x', ""},
	{0x596AD78C, &Wrap_sceGameUpdateRun, "sceGameUpdateRun", 'x', ""},
	{0x5F5D98A6, &Wrap_sceGameUpdateAbort, "sceGameUpdateAbort", 'x', ""},
};

void Register_sceGameUpdate(void)
{
	RegisterHLEModule("sceGameUpdate", ARRAY_SIZE(sceGameUpdate), sceGameUpdate);
}
