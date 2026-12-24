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
#include "Core/HLE/sceAdler.h"
#include "Common/Data/Encoding/Inflate.h"

#include "sceAdler.h"

static u32 sceAdler32(u32 adler, u32 data, u32 datalen) {
	u8 *buf;
	u32 ret;
	if (!IsValidAddress(data) || !IsValidAddress(data + datalen - 1)) {
		ERROR_LOG(LOG_sceMisc, "sceAdler32(adler=%08x, data=%08x, datalen=%08x) - bad address(es)", adler, data, datalen);
		return -1;
	}
	INFO_LOG(LOG_sceMisc, "sceAdler32(adler=%08x, data=%08x, datalen=%08x)", adler, data, datalen);

	buf = GetPointerWriteUnchecked(data);
	ret = Adler32(adler, buf, datalen);

	return ret;
}

HLE_WRAP3(HLE_RET, sceAdler32, N, N, N)

static const HLEFunction sceAdler[] = {
	{0x9702EF11, &Wrap_sceAdler32, "sceAdler32", 'x', "xxx"},
};

void Register_sceAdler(void) {
	RegisterHLEModule("sceAdler", ARRAY_SIZE(sceAdler), sceAdler);
}
