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
#include "Core/HLE/sceSircs.h"

int sceSircsSend(u32 dataAddr, int count) {
	SircsData *data = GUEST_PTR(SircsData, dataAddr);
	if (data) {
		INFO_LOG(LOG_HLE, "sceSircsSend (version=0x%x, command=0x%x, address=0x%x, count=%d)",
			data->version, data->command, data->address, count);
	}
	return 0;
}

HLE_WRAP2(HLE_RET, sceSircsSend, N, N)

static const HLEFunction sceSircs[] = {
	{0x62411801, NULL, "sceSircsInit", '?', ""},
	{0x19155A2F, NULL, "sceSircsEnd", '?', ""},
	{0x71EEF62D, &Wrap_sceSircsSend, "sceSircsSend", 'i', "xi"},
	{0x83381633, NULL, "sceSircsReceive", '?', ""},
};

void Register_sceSircs(void)
{
	RegisterHLEModule("sceSircs", ARRAY_SIZE(sceSircs), sceSircs);
}
