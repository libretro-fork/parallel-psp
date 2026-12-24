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

/* Assuming https://github.com/joel16/usbacc/blob/master/usbacc.c is correct
 * sceUsbAccGetAuthStat should return 0 or one of the two errors on failure
 * sceUsbAccGetInfo should return 0 or one of the 3 errors on failure
 * we don't have to deal with physical Usb connection, so let's just always pass */

#include "Core/HLE/HLEC.h"
#include "Core/HLE/sceUsbAcc.h"

static int sceUsbAccGetAuthStat(void) {
	INFO_LOG(LOG_HLE, "UNIMPL sceUsbAccGetAuthStat");
	return 0;
}

static int sceUsbAccGetInfo(u32 addr) {
	INFO_LOG(LOG_HLE, "UNIMPL sceUsbAccGetInfo");
	return 0;
}

HLE_WRAP0(HLE_RET, sceUsbAccGetAuthStat)
HLE_WRAP1(HLE_RET, sceUsbAccGetInfo, N)

static const HLEFunction sceUsbAcc[] = {
	{0x79A1C743, &Wrap_sceUsbAccGetAuthStat, "sceUsbAccGetAuthStat", 'i', ""},
	{0x0CD7D4AA, &Wrap_sceUsbAccGetInfo, "sceUsbAccGetInfo", 'i', "x"},
};

void Register_sceUsbAcc(void)
{
	RegisterHLEModule("sceUsbAcc", ARRAY_SIZE(sceUsbAcc), sceUsbAcc);
}
