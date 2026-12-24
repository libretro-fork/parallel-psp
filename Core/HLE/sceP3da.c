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
#include "Core/HLE/sceP3da.h"

static u32 sceP3daBridgeInit(u32 channelsNum, u32 samplesNum) {
	WARN_LOG(LOG_sceAudio, "UNIMPL sceP3daBridgeInit(%08x, %08x)", channelsNum, samplesNum);
	return hleNoLog(0);
}

static u32 sceP3daBridgeExit(void) {
	WARN_LOG(LOG_sceAudio, "UNIMPL sceP3daBridgeExit()");
	return hleNoLog(0);
}

/* Isn't this just a log2? */
static int getScaleValue(u32 channelsNum) {
	int val = 0;
	while (channelsNum > 1) {
		channelsNum >>= 1;
		val++;
	}
	return val;
}

/* What is this?? */
static u32 sceP3daBridgeCore(u32 p3daCoreAddr, u32 channelsNum, u32 samplesNum, u32 inputAddr, u32 outputAddr) {
	if (IsValidRange(inputAddr, channelsNum * 4) && IsValidRange(outputAddr, samplesNum * sizeof(s16) * 2)) {
		int scaleval = getScaleValue(channelsNum);
		s16 *outbuf = (s16 *)GetPointerWriteUnchecked(outputAddr);
		u32 k;
		memset(outbuf, 0, samplesNum * sizeof(s16) * 2);
		for (k = 0; k < channelsNum; k++) {
			u32 inaddr = ReadUnchecked_U32(inputAddr + k * 4);
			const s16 *inbuf = (const s16 *)GetPointerUnchecked(inaddr);
			u32 i;
			if (!inbuf)
				continue;
			for (i = 0; i < samplesNum; i++) {
				s16 sample = inbuf[i] >> scaleval;
				outbuf[i*2] += sample;
				outbuf[i*2 + 1] += sample;
			}
		}
	}
	/* same as sas core */
	return hleDelayResult(hleLogDebug(LOG_sceAudio, 0), "p3da core", 240);
}

HLE_WRAP2(HLE_RET, sceP3daBridgeInit, N, N)
HLE_WRAP0(HLE_RET, sceP3daBridgeExit)
HLE_WRAP5(HLE_RET, sceP3daBridgeCore, N, N, N, N, N)

static const HLEFunction sceP3da[] = {
	{0x374500A5, &Wrap_sceP3daBridgeInit, "sceP3daBridgeInit", 'x', "xx"},
	{0x43F756A2, &Wrap_sceP3daBridgeExit, "sceP3daBridgeExit", 'x', ""},
	{0x013016F3, &Wrap_sceP3daBridgeCore, "sceP3daBridgeCore", 'x', "xxxxx"},
};

void Register_sceP3da(void) {
	RegisterHLEModule("sceP3da", ARRAY_SIZE(sceP3da), sceP3da);
}
