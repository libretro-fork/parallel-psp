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

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/__sceAudio.h"
#include "Core/HLE/sceAudio.h"
#include "Core/HLE/sceVaudio.h"

/* Ultra hacky Vaudio implementation. Not sure what the point of this API is. */

static bool vaudioReserved;

void __VaudioInit(void)
{
	vaudioReserved = false;
}

void __VaudioDoState(PointerWrap *p)
{
	if (!state_section(p, "sceVaudio", 1, 1))
		return;
	STATE_DO(p, vaudioReserved);
	state_section_end(p, "sceVaudio");
}

static u32 sceVaudioChReserve(int sampleCount, int freq, int format)
{
	/* From where the module hands over the call waits about 250us, whether it succeeds or not; on
	 * hardware worse threads get to run meanwhile (pspautotests audio/sceaudio/reserve shows the
	 * reschedule). */
	const int reserveUs = 250;

	/* The vaudio channel is pickier than the normal ones: a fixed set of sample counts, stereo
	 * only, and the same set of sample rates the SRC channel takes. It tests
	 * 256/576/1024/1152 and then 2048, returning 0x80000104, before it looks at the format at all.
	 * 576 and 1152 are the MPEG-2/2.5 and MPEG-1 Layer III frame sizes, so leaving them out broke
	 * games that feed MP3 frames straight to the vaudio channel. */
	if (sampleCount != 256 && sampleCount != 576 && sampleCount != 1024 && sampleCount != 1152 && sampleCount != 2048)
		return hleLogError(LOG_sceAudio, SCE_KERNEL_ERROR_INVALID_SIZE, "invalid sample count");
	if (format != 2)
		return hleLogError(LOG_sceAudio, SCE_KERNEL_ERROR_INVALID_FORMAT, "unexpected format");
	if (vaudioReserved)
		return hleLogError(LOG_sceAudio, SCE_KERNEL_ERROR_BUSY, "already reserved");

	/* Everything past here is the underlying sceAudioSRCChReserve, and the module marks itself
	 * reserved before handing over - it does not undo that when the reserve fails. So a caller
	 * that got 0x80268002 because Output2 held the channel is told 0x80000021 next time round,
	 * until a release clears it. */
	vaudioReserved = true;
	if (freq != 0 && !SRCFrequencyAllowed(freq))
		return hleDelayResult(hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_FREQUENCY, "invalid frequency"), "vaudio reserve", reserveUs);
	/* We still have to check the channel also, which gives a different error. */
	if (g_audioSRC.reserved)
		return hleDelayResult(hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_ALREADY_RESERVED, "channel already reserved"), "vaudio reserve", reserveUs);

	audio_src_reserve(sampleCount, freq, PSP_AUDIO_FORMAT_STEREO);
	return hleDelayResult(hleLogDebug(LOG_sceAudio, 0), "vaudio reserve", reserveUs);
}

static u32 sceVaudioChRelease(void)
{
	/* Not gated on vaudio's own flag: the release goes straight at the SRC channel, so it will
	 * happily release a reservation that Output2 made. pspautotests calls that the "wrong
	 * release" and the hardware allows it. */
	vaudioReserved = false;
	if (!g_audioSRC.reserved)
		return hleLogDebug(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED);

	/* Unlike the Output2 and SRC releases, which refuse while a buffer is in flight, this one
	 * hands the channel a null pointer first. That parks the caller until a buffer finishes, so
	 * what was playing is played out instead of being cut off. */
	__AudioSRCEnqueueBlocking(&g_audioSRC, 0, -1);
	/* One drain was not enough to free a descriptor, so the release itself fails. */
	if (g_audioSRC.bufferCount >= (int)ARRAY_SIZE(g_audioSRC.buffers))
		return hleLogDebug(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_ALREADY_RESERVED);

	/* The reservation goes now rather than when the drain finishes. The caller is parked either
	 * way and gets the same answer at the same time; the buffers keep playing because the mixer
	 * does not look at the reservation. Only another thread peeking during that window could
	 * tell the difference. */
	g_audioSRC.reserved    = false;
	g_audioSRC.sampleCount = 0;
	__AudioSRCSignal(&g_audioSRC);
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceVaudioOutputBlocking(int vol, u32 buffer)
{
	/* Shares the SRC channel, so it also shares the two-buffer depth and the busy return. */
	return hleLogDebug(LOG_sceAudio, __AudioSRCEnqueueBlocking(&g_audioSRC, buffer, vol));
}

static u32 sceVaudioSetEffectType(int effectType, int vol)
{
	(void)effectType;
	(void)vol;
	return hleLogError(LOG_sceAudio, 0, "UNIMPL");
}

/* SensMe shows that this controls the automatic audio volume normalizer */
static u32 sceVaudioSetAlcMode(int alcMode)
{
	(void)alcMode;
	return hleLogError(LOG_sceAudio, 0, "UNIMPL");
}

HLE_WRAP2(HLE_RET, sceVaudioOutputBlocking, N, N)
HLE_WRAP3(HLE_RET, sceVaudioChReserve, N, N, N)
HLE_WRAP0(HLE_RET, sceVaudioChRelease)
HLE_WRAP2(HLE_RET, sceVaudioSetEffectType, N, N)
HLE_WRAP1(HLE_RET, sceVaudioSetAlcMode, N)

static const HLEFunction sceVaudio[] = {
	{0X8986295E, &Wrap_sceVaudioOutputBlocking, "sceVaudioOutputBlocking",     'x', "ix" },
	{0X03B6807D, &Wrap_sceVaudioChReserve,      "sceVaudioChReserve",          'x', "iii"},
	{0X67585DFD, &Wrap_sceVaudioChRelease,      "sceVaudioChRelease",          'x', ""   },
	{0X346FBE94, &Wrap_sceVaudioSetEffectType,  "sceVaudioSetEffectType",      'x', "ii" },
	{0XCBD4AC51, &Wrap_sceVaudioSetAlcMode,     "sceVaudioSetAlcMode",         'x', "i"  },
	{0X504E4745, NULL,                          "sceVaudio_504E4745",          '?', ""   },
	{0X27ACC20B, NULL,                          "sceVaudioChReserveBuffering", '?', ""   },
	{0XE8E78DC8, NULL,                          "sceVaudio_E8E78DC8",          '?', ""   },
};

void Register_sceVaudio(void)
{
	RegisterHLEModule("sceVaudio", ARRAY_SIZE(sceVaudio), sceVaudio);
}
