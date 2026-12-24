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
#include "Core/HLE/sceAudioRouting.h"

enum {
	AUDIO_ROUTING_SPEAKER_OFF = 0,
	AUDIO_ROUTING_SPEAKER_ON = 1
};

u32 audioRoutingMode = AUDIO_ROUTING_SPEAKER_ON;
u32 audioRoutineVolumeMode = AUDIO_ROUTING_SPEAKER_ON;

static int sceAudioRoutingGetMode(void) {
	INFO_LOG(LOG_sceAudio, "sceAudioRoutingGetMode");
	return 0;
}

static int sceAudioRoutingSetVolumeMode(int mode) {
	int previousMode;
	INFO_LOG(LOG_sceAudio, "sceAudioRoutingSetVolumeMode %d", mode);
	previousMode = audioRoutineVolumeMode;
	audioRoutineVolumeMode = audioRoutingMode;
	return previousMode;
}

static int sceAudioRoutingGetVolumeMode(void) {
	INFO_LOG(LOG_sceAudio, "sceAudioRoutingGetMode");
	return 0;
}

static int sceAudioRoutingSetMode(int mode) {
	int previousMode;
	INFO_LOG(LOG_sceAudio, "sceAudioRoutingSetMode %d", mode);
	previousMode = audioRoutingMode;
	audioRoutingMode = mode;
	return previousMode;
}

HLE_WRAP0(HLE_RET, sceAudioRoutingGetMode)
HLE_WRAP0(HLE_RET, sceAudioRoutingGetVolumeMode)
HLE_WRAP1(HLE_RET, sceAudioRoutingSetMode, N)
HLE_WRAP1(HLE_RET, sceAudioRoutingSetVolumeMode, N)

static const HLEFunction sceAudioRouting[] = {
	{0x39240E7D, &Wrap_sceAudioRoutingGetMode, "sceAudioRoutingGetMode", 'i', ""},
	{0x28235C56, &Wrap_sceAudioRoutingGetVolumeMode, "sceAudioRoutingGetVolumeMode", 'i', ""},
	{0x36FD8AA9, &Wrap_sceAudioRoutingSetMode, "sceAudioRoutingSetMode", 'i', "i"},
	{0xBB548475, &Wrap_sceAudioRoutingSetVolumeMode, "sceAudioRoutingSetVolumeMode", 'i', "i"},
};

void Register_sceAudioRouting(void)
{
	RegisterHLEModule("sceAudioRouting", ARRAY_SIZE(sceAudioRouting), sceAudioRouting);
}
