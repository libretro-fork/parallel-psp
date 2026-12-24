/* Copyright (c) 2012- PPSSPP Project.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, version 2.0 or later versions.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.	See the
 * GNU General Public License 2.0 for more details.
 *
 * A copy of the GPL 2.0 should have been included with the program.
 * If not, see http://www.gnu.org/licenses/
 *
 * Official git repository and contact information can be found at
 * https://github.com/hrydgard/ppsspp and http://www.ppsspp.org/. */

#include <string.h>

#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/__sceAudio.h"
#include "Core/HLE/sceAudio.h"
#include "Core/HLE/sceUsbMic.h"

#define PSP_AUDIO_SAMPLE_MAX         (65536 - 64)
#define PSP_AUDIO_ERROR_SRC_FORMAT_4 0x80000003

enum {
	AUDIO_ROUTING_SPEAKER_OFF = 0,
	AUDIO_ROUTING_SPEAKER_ON  = 1
};

static int defaultRoutingMode    = AUDIO_ROUTING_SPEAKER_ON;
static int defaultRoutingVolMode = AUDIO_ROUTING_SPEAKER_ON;

audio_channel_t g_audioChans[PSP_AUDIO_CHANNEL_MAX];
/* sceAudioOutput2, sceAudioSRC and sceVaudio are three names for this one channel. */
audio_src_channel_t g_audioSRC;

void audio_skip_sample_queue(PointerWrap *p, int samples, bool compact)
{
	int size = 0;

	STATE_DO(p, size);
	if (size != samples)
	{
		state_fail(p);
		return;
	}
	if (compact)
		state_skip(p, state_count(p, 0, sizeof(s16)) * sizeof(s16));
	else
		state_skip(p, samples * sizeof(s16) + 3 * sizeof(int));
	state_section_end(p, "FixedSizeQueue");
}

/* States from before version 4, when the emulator copied each buffer into a ring of samples at
 * enqueue time instead of playing out of the game's memory. There is no way to turn that back into
 * a buffer pointer and a position, so the pending audio is dropped - a fraction of a second of
 * silence on load, and then the game carries on.
 *
 * Only the play position is dropped. reserved, sampleCount, the volumes and the format are still
 * good - clearing those as well leaves every channel unreserved, and the game's next output fails
 * with SCE_ERROR_AUDIO_CHANNEL_NOT_INIT. */
static void load_old_channel(PointerWrap *p, audio_channel_t *chan, int ver)
{
	int waiting = state_count(p, 0, 2 * sizeof(int));

	/* The threads that were parked in a blocking output call are still parked, and nothing is
	 * going to wake them now, so hand them their buffer back. */
	for (; waiting > 0; waiting--)
	{
		int info[2] = { 0, 0 };     /* the thread and its number of samples */
		u32 error;

		STATE_DO(p, info);
		if (state_loading(p) && !state_failed(p) && __KernelGetWaitID(info[0], WAITTYPE_AUDIOCHANNEL, &error) != 0)
			__KernelResumeThreadFromWait(info[0], chan->sampleCount);
	}
	if (ver >= 2)
	{
		/* These are globals rather than per-channel; the old format just happened to write
		 * them out once per channel. */
		STATE_DO(p, defaultRoutingMode);
		STATE_DO(p, defaultRoutingVolMode);
	}
	audio_skip_sample_queue(p, 32768 * 8, ver >= 3);

	chan->sampleAddress      = 0;
	chan->remainingSamples   = 0;
	chan->waitingThread      = 0;
	chan->waitingAddress     = 0;
	chan->waitingLeftVolume  = 0;
	chan->waitingRightVolume = 0;
}

void audio_channel_do_state(PointerWrap *p, audio_channel_t *chan)
{
	const int ver = state_section(p, "AudioChannel", 1, 4);

	if (!ver)
		return;

	STATE_DO(p, chan->reserved);
	STATE_DO(p, chan->sampleAddress);
	STATE_DO(p, chan->sampleCount);
	STATE_DO(p, chan->leftVolume);
	STATE_DO(p, chan->rightVolume);
	STATE_DO(p, chan->format);

	if (ver >= 4)
	{
		STATE_DO(p, chan->remainingSamples);
		STATE_DO(p, chan->waitingThread);
		/* Briefly, a failed blocking wait left -1 here to keep the channel busy for good. */
		if (chan->waitingThread < 0)
			chan->waitingThread = 0;
		STATE_DO(p, chan->waitingAddress);
		STATE_DO(p, chan->waitingLeftVolume);
		STATE_DO(p, chan->waitingRightVolume);
	}
	else
		load_old_channel(p, chan, ver);
	state_section_end(p, "AudioChannel");
}

void audio_src_channel_do_state(PointerWrap *p, audio_src_channel_t *chan)
{
	const int ver = state_section(p, "AudioSRCChannel", 1, 1);

	if (!ver)
		return;

	STATE_DO(p, chan->reserved);
	STATE_DO(p, chan->sampleCount);
	STATE_DO(p, chan->leftVolume);
	STATE_DO(p, chan->rightVolume);
	STATE_DO(p, chan->format);
	STATE_DO(p, chan->bufferCount);
	if (chan->bufferCount < 0 || chan->bufferCount > (int)ARRAY_SIZE(chan->buffers))
	{
		/* Guarded because the enqueue indexes buffers[] with this, so a negative one would be
		 * a write outside the struct. */
		ERROR_LOG(LOG_sceAudio, "Savestate failure: %d buffers on the SRC channel.", chan->bufferCount);
		chan->bufferCount = 0;
		state_fail(p);
		return;
	}
	STATE_DO(p, chan->buffers);
	STATE_DO(p, chan->playedSamples);
	STATE_DO(p, chan->frac);
	STATE_DO(p, chan->completion);
	uid_list_do_state(p, &chan->waitingThreads);
	state_section_end(p, "AudioSRCChannel");
}

void audio_routing_do_state(PointerWrap *p)
{
	if (!state_section(p, "sceAudioRouting", 1, 1))
		return;
	STATE_DO(p, defaultRoutingMode);
	STATE_DO(p, defaultRoutingVolMode);
	state_section_end(p, "sceAudioRouting");
}

void audio_src_channel_clear(audio_src_channel_t *chan)
{
	uid_list_t waiting = chan->waitingThreads;

	waiting.count = 0;
	memset(chan, 0, sizeof(*chan));
	chan->waitingThreads = waiting;
}

/* The blocking output calls do not queue callers up. Each channel holds one buffer and at most
 * one parked thread; the SRC channel holds two buffers and no parked-thread slot at all. A
 * caller that finds no room is told SCE_ERROR_AUDIO_CHANNEL_BUSY and expected to come back
 * later. See docs/sceAudio.md. */

static u32 sceAudioOutputBlocking(u32 chan, int vol, u32 samplePtr)
{
	if (vol > 0xFFFF)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_VOLUME, "invalid volume");
	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel");
	return hleLogDebug(LOG_sceAudio, __AudioEnqueueBlocking(&g_audioChans[chan], samplePtr, vol, vol));
}

static u32 sceAudioOutputPannedBlocking(u32 chan, int leftvol, int rightvol, u32 samplePtr)
{
	/* This one ORs the two volumes together before comparing, so unlike the others a negative
	 * volume fails instead of meaning "leave it alone". */
	if ((u32)(leftvol | rightvol) > 0xFFFF)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_VOLUME, "invalid volume");
	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel");
	return hleLogDebug(LOG_sceAudio, __AudioEnqueueBlocking(&g_audioChans[chan], samplePtr, leftvol, rightvol));
}

static u32 sceAudioOutputPanned(u32 chan, int leftvol, int rightvol, u32 samplePtr)
{
	if (leftvol > 0xFFFF || rightvol > 0xFFFF)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_VOLUME, "invalid volume");
	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel");
	return hleLogDebug(LOG_sceAudio, __AudioEnqueue(&g_audioChans[chan], samplePtr, leftvol, rightvol));
}

static u32 sceAudioOutput(u32 chan, int vol, u32 samplePtr)
{
	return sceAudioOutputPanned(chan, vol, vol, samplePtr);
}

/* A thread parked in a blocking output call counts as a whole extra buffer, on top of whatever
 * is left of the one playing. */
static int parked_samples(const audio_channel_t *chan)
{
	return chan->waitingThread != 0 ? (int)chan->sampleCount : 0;
}

static int sceAudioGetChannelRestLen(u32 chan)
{
	const audio_channel_t *c = &g_audioChans[chan % PSP_AUDIO_CHANNEL_MAX];

	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel");
	return hleLogVerbose(LOG_sceAudio, (int)c->remainingSamples + parked_samples(c));
}

static int sceAudioGetChannelRestLength(u32 chan)
{
	const audio_channel_t *c = &g_audioChans[chan % PSP_AUDIO_CHANNEL_MAX];

	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel");
	/* Unlike its sibling this one checks that a buffer is really playing first, so after an
	 * output with a null pointer the two disagree. */
	return hleLogVerbose(LOG_sceAudio, (c->sampleAddress != 0 ? (int)c->remainingSamples : 0) + parked_samples(c));
}

static int free_channel(void)
{
	int i;

	/* The search runs downwards from 7, and a channel only counts as free once it has both
	 * been released and finished playing whatever it still held. */
	for (i = PSP_AUDIO_CHANNEL_MAX - 1; i >= 0; i--)
	{
		if (g_audioChans[i].sampleCount == 0 && g_audioChans[i].sampleAddress == 0)
			break;
	}
	return i;
}

static bool valid_format(u32 format)
{
	return format == PSP_AUDIO_FORMAT_MONO || format == PSP_AUDIO_FORMAT_STEREO;
}

static bool valid_length(u32 samples)
{
	return (samples & 63) == 0 && samples != 0 && samples <= PSP_AUDIO_SAMPLE_MAX;
}

static u32 sceAudioChReserve(int chan, u32 sampleCount, u32 format)
{
	audio_channel_t *c;

	if (chan < 0)
	{
		chan = free_channel();
		if (chan < 0)
			return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_NO_CHANNELS_AVAILABLE, "no channels remaining");
	}
	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel %d", chan);
	c = &g_audioChans[chan];
	if (c->reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "reserve channel failed");
	if (!valid_length(sampleCount))
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_OUTPUT_SAMPLE_DATA_SIZE_NOT_ALIGNED, "invalid sample count (not aligned)");
	if (!valid_format(format))
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_FORMAT, "invalid format");

	c->sampleCount = sampleCount;
	c->format      = format;
	c->reserved    = true;
	c->leftVolume  = 0;
	c->rightVolume = 0;
	return hleLogDebug(LOG_sceAudio, chan);
}

static u32 sceAudioChRelease(u32 chan)
{
	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel %d", chan);
	if (!g_audioChans[chan].reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED, "channel %d not reserved", chan);
	if (g_audioChans[chan].waitingThread != 0)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_BUSY, "channel %d has a thread waiting", chan);

	/* Only the reservation goes away. A buffer already handed over keeps playing to the end,
	 * and the channel stays unavailable to sceAudioChReserve(-1) until it does. */
	g_audioChans[chan].reserved    = false;
	g_audioChans[chan].sampleCount = 0;
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceAudioSetChannelDataLen(u32 chan, u32 len)
{
	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel %d", chan);
	/* Checked before the reservation, unlike most of the others. */
	if (!valid_length(len))
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_OUTPUT_SAMPLE_DATA_SIZE_NOT_ALIGNED, "invalid sample count");
	if (g_audioChans[chan].waitingThread != 0)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_BUSY, "channel %d has a thread waiting", chan);
	if (!g_audioChans[chan].reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_NOT_INIT, "channel %d not reserved", chan);

	g_audioChans[chan].sampleCount = len;
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceAudioChangeChannelConfig(u32 chan, u32 format)
{
	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "invalid channel number %d", chan);
	if (g_audioChans[chan].waitingThread != 0 || g_audioChans[chan].sampleAddress != 0)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_BUSY, "channel %d busy", chan);
	if (!g_audioChans[chan].reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED, "channel %d not reserved", chan);
	if (!valid_format(format))
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_FORMAT, "invalid format");

	g_audioChans[chan].format = format;
	return hleLogDebug(LOG_sceAudio, 0);
}

/* Plays one buffer on a channel without reserving it, so the channel frees itself once the
 * buffer runs out. The checks are looser than sceAudioChReserve's - any positive sample count
 * goes, aligned or not - and stricter on volume, where a negative one is an error rather than
 * meaning "leave it alone". */
static u32 sceAudioOneshotOutput(int chan, int sampleCount, int format, int leftvol, int rightvol, u32 samplePtr)
{
	if ((u32)leftvol > 0xFFFF || (u32)rightvol > 0xFFFF)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_VOLUME, "invalid volume");
	if (chan < 0)
	{
		chan = free_channel();
		if (chan < 0)
			return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_NO_CHANNELS_AVAILABLE, "no channels remaining");
	}
	/* A reserved channel is refused with the same error as one that doesn't exist. */
	else if (chan >= PSP_AUDIO_CHANNEL_MAX || g_audioChans[chan].reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "bad channel %d", chan);
	if (sampleCount <= 0)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_OUTPUT_SAMPLE_DATA_SIZE_NOT_ALIGNED, "invalid sample count");
	if (!valid_format(format))
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_FORMAT, "invalid format");

	__AudioEnqueueOneshot(&g_audioChans[chan], samplePtr, sampleCount, format, leftvol, rightvol);
	return hleLogDebug(LOG_sceAudio, chan);
}

static u32 sceAudioChangeChannelVolume(u32 chan, int leftvol, int rightvol)
{
	if (leftvol > 0xFFFF || rightvol > 0xFFFF)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_VOLUME, "invalid chan %d volume %d %d", chan, leftvol, rightvol);
	if (chan >= PSP_AUDIO_CHANNEL_MAX)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_CHANNEL, "invalid channel %d", chan);

	/* There is no reservation check here, and a negative volume means "leave that side alone". */
	if (leftvol >= 0)
		g_audioChans[chan].leftVolume = leftvol;
	if (rightvol >= 0)
		g_audioChans[chan].rightVolume = rightvol;
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceAudioInit(void)
{
	/* Don't need to do anything */
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceAudioEnd(void)
{
	/* Don't need to do anything */
	return hleLogDebug(LOG_sceAudio, 0);
}

void audio_src_reserve(u32 sampleCount, int freq, u32 format)
{
	audio_src_channel_clear(&g_audioSRC);
	g_audioSRC.reserved    = true;
	g_audioSRC.sampleCount = sampleCount;
	g_audioSRC.format      = format;
	__AudioSetSRCFrequency(freq);
}

static u32 sceAudioOutput2Reserve(u32 sampleCount)
{
	/* This seems to ignore the MSB, for some reason. */
	sampleCount &= 0x7FFFFFFF;
	if (sampleCount < 17 || sampleCount > 4111)
		return hleLogError(LOG_sceAudio, SCE_KERNEL_ERROR_INVALID_SIZE, "invalid sample count");
	if (g_audioSRC.reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_ALREADY_RESERVED, "channel already reserved");
	audio_src_reserve(sampleCount, 0, PSP_AUDIO_FORMAT_STEREO);
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceAudioOutput2OutputBlocking(u32 vol, u32 dataPtr)
{
	/* Note: 0xFFFFF, not 0xFFFF! */
	if (vol > 0xFFFFF)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_VOLUME, "invalid volume");

	hleEatCycles(__AudioSRCCallCycles(&g_audioSRC));
	/* A busy channel is an ordinary answer here that a game is expected to poll on, not a
	 * fault, so this stays at debug like the mixer channels rather than filling the error log. */
	return hleLogDebug(LOG_sceAudio, __AudioSRCEnqueueBlocking(&g_audioSRC, dataPtr, vol));
}

static u32 sceAudioOutput2ChangeLength(u32 sampleCount)
{
	/* The length is range-checked before the channel is, and 4111 is the same ceiling the
	 * reserve takes. */
	if (sampleCount - 17 >= 0xFFF)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_OUTPUT_SAMPLE_DATA_SIZE_NOT_ALIGNED, "invalid sample count");
	if (!g_audioSRC.reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED, "channel not reserved");
	/* Buffers already handed over keep their original length; only what is reported and what
	 * is accepted from here on changes. */
	g_audioSRC.sampleCount = sampleCount;
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceAudioOutput2GetRestSample(void)
{
	if (!g_audioSRC.reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED, "channel not reserved");
	/* Counts armed DMA descriptors, in units of the current length - so it reports two
	 * buffers' worth while both are in flight. */
	return hleLogDebug(LOG_sceAudio, g_audioSRC.bufferCount * g_audioSRC.sampleCount);
}

static u32 sceAudioSRCChRelease(void)
{
	if (!g_audioSRC.reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED, "channel not reserved");
	if (g_audioSRC.bufferCount != 0)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_ALREADY_RESERVED, "output busy");

	__AudioWakeThreads(&g_audioSRC, SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED);
	audio_src_channel_clear(&g_audioSRC);
	/* Releasing signals a completion, which the next caller after a fresh reserve consumes. */
	__AudioSRCSignal(&g_audioSRC);
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceAudioOutput2Release(void)
{
	return sceAudioSRCChRelease();
}

static u32 sceAudioSetFrequency(u32 freq)
{
	/* TODO: Not available from user code. */
	if (freq != 44100 && freq != 48000)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_FREQUENCY, "must be 44.1 or 48 khz");
	__AudioSetOutputFrequency(freq);
	return hleLogInfo(LOG_sceAudio, 0);
}

static u32 sceAudioSetVolumeOffset(void)
{
	return hleLogError(LOG_sceAudio, 0, "UNIMPL");
}

bool SRCFrequencyAllowed(int freq)
{
	return freq == 44100 || freq == 22050 || freq == 11025
		|| freq == 48000 || freq == 32000 || freq == 24000 || freq == 16000 || freq == 12000 || freq == 8000;
}

static u32 sceAudioSRCChReserve(u32 sampleCount, u32 freq, u32 format)
{
	/* This seems to ignore the MSB, for some reason. */
	sampleCount &= 0x7FFFFFFF;
	if (format == 4)
		return hleLogError(LOG_sceAudio, PSP_AUDIO_ERROR_SRC_FORMAT_4, "unexpected format");
	if (format != 2)
		return hleLogError(LOG_sceAudio, SCE_KERNEL_ERROR_INVALID_SIZE, "unexpected format");
	if (sampleCount < 17 || sampleCount > 4111)
		return hleLogError(LOG_sceAudio, SCE_KERNEL_ERROR_INVALID_SIZE, "invalid sample count");
	if (freq != 0 && !SRCFrequencyAllowed(freq))
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_INVALID_FREQUENCY, "invalid frequency");
	if (g_audioSRC.reserved)
		return hleLogError(LOG_sceAudio, SCE_ERROR_AUDIO_CHANNEL_ALREADY_RESERVED, "channel already reserved");

	/* Zero means default to 44.1kHz. */
	audio_src_reserve(sampleCount, freq, PSP_AUDIO_FORMAT_STEREO);
	return hleLogDebug(LOG_sceAudio, 0);
}

static u32 sceAudioSRCOutputBlocking(u32 vol, u32 buf)
{
	return sceAudioOutput2OutputBlocking(vol, buf);
}

static int sceAudioInputBlocking(u32 maxSamples, u32 sampleRate, u32 bufAddr)
{
	if (!IsValidAddress(bufAddr))
		return hleLogError(LOG_HLE, -1, "invalid address");
	return hleLogInfo(LOG_HLE, __MicInput(maxSamples, sampleRate, bufAddr, MIC_AUDIO_INPUT, true));
}

static int sceAudioInput(u32 maxSamples, u32 sampleRate, u32 bufAddr)
{
	if (!IsValidAddress(bufAddr))
		return hleLogError(LOG_HLE, -1, "invalid address");
	return hleLogError(LOG_HLE, __MicInput(maxSamples, sampleRate, bufAddr, MIC_AUDIO_INPUT, false), "UNTESTED");
}

static int sceAudioInputInit(int unknown1, int gain, int unknown2)
{
	(void)unknown1;
	(void)gain;
	(void)unknown2;
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static int sceAudioInputInitEx(u32 paramAddr)
{
	(void)paramAddr;
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static int sceAudioPollInputEnd(void)
{
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static int sceAudioWaitInputEnd(void)
{
	return hleLogError(LOG_HLE, 0, "UNIMPL");
}

static int sceAudioGetInputLength(void)
{
	return hleLogError(LOG_HLE, __MicReadDataLength() / 2, "UNTESTED");
}

static u32 sceAudioRoutingSetMode(u32 mode)
{
	const int previousMode = defaultRoutingMode;

	defaultRoutingMode = mode;
	return hleLogError(LOG_sceAudio, previousMode, "UNIMPL");
}

static u32 sceAudioRoutingGetMode(void)
{
	return hleLogError(LOG_sceAudio, defaultRoutingMode, "UNIMPL");
}

static u32 sceAudioRoutingSetVolumeMode(u32 mode)
{
	const int previousMode = defaultRoutingVolMode;

	defaultRoutingVolMode = mode;
	return hleLogError(LOG_sceAudio, previousMode, "UNIMPL");
}

static u32 sceAudioRoutingGetVolumeMode(void)
{
	return hleLogError(LOG_sceAudio, defaultRoutingVolMode, "UNIMPL");
}

HLE_WRAP1(HLE_RET, sceAudioOutput2Reserve, N)
HLE_WRAP2(HLE_RET, sceAudioOutput2OutputBlocking, N, N)
HLE_WRAP1(HLE_RET, sceAudioOutput2ChangeLength, N)
HLE_WRAP0(HLE_RET, sceAudioOutput2GetRestSample)
HLE_WRAP0(HLE_RET, sceAudioOutput2Release)
HLE_WRAP0(HLE_RET, sceAudioInit)
HLE_WRAP0(HLE_RET, sceAudioEnd)
HLE_WRAP1(HLE_RET, sceAudioSetFrequency, N)
HLE_WRAP0(HLE_RET, sceAudioSetVolumeOffset)
HLE_WRAP3(HLE_RET, sceAudioOutput, N, N, N)
HLE_WRAP3(HLE_RET, sceAudioOutputBlocking, N, N, N)
HLE_WRAP4(HLE_RET, sceAudioOutputPanned, N, N, N, N)
HLE_WRAP4(HLE_RET, sceAudioOutputPannedBlocking, N, N, N, N)
HLE_WRAP3(HLE_RET, sceAudioChReserve, N, N, N)
HLE_WRAP1(HLE_RET, sceAudioChRelease, N)
HLE_WRAP1(HLE_RET, sceAudioGetChannelRestLen, N)
HLE_WRAP1(HLE_RET, sceAudioGetChannelRestLength, N)
HLE_WRAP2(HLE_RET, sceAudioSetChannelDataLen, N, N)
HLE_WRAP2(HLE_RET, sceAudioChangeChannelConfig, N, N)
HLE_WRAP3(HLE_RET, sceAudioChangeChannelVolume, N, N, N)
HLE_WRAP3(HLE_RET, sceAudioSRCChReserve, N, N, N)
HLE_WRAP0(HLE_RET, sceAudioSRCChRelease)
HLE_WRAP2(HLE_RET, sceAudioSRCOutputBlocking, N, N)
HLE_WRAP6(HLE_RET, sceAudioOneshotOutput, N, N, N, N, N, N)
HLE_WRAP3(HLE_RET, sceAudioInputInit, N, N, N)
HLE_WRAP1(HLE_RET, sceAudioInputInitEx, N)
HLE_WRAP3(HLE_RET, sceAudioInput, N, N, N)
HLE_WRAP3(HLE_RET, sceAudioInputBlocking, N, N, N)
HLE_WRAP0(HLE_RET, sceAudioGetInputLength)
HLE_WRAP0(HLE_RET, sceAudioPollInputEnd)
HLE_WRAP0(HLE_RET, sceAudioWaitInputEnd)
HLE_WRAP1(HLE_RET, sceAudioRoutingSetMode, N)
HLE_WRAP0(HLE_RET, sceAudioRoutingGetMode)
HLE_WRAP1(HLE_RET, sceAudioRoutingSetVolumeMode, N)
HLE_WRAP0(HLE_RET, sceAudioRoutingGetVolumeMode)

static const HLEFunction sceAudio[] = {
	/* Newer simplified single channel audio output. Presumably for games that use Atrac3 */
	/* directly from Sas instead of playing it on a separate audio channel. */
	{0X01562BA3, &Wrap_sceAudioOutput2Reserve,        "sceAudioOutput2Reserve",        'x', "i"     },
	{0X2D53F36E, &Wrap_sceAudioOutput2OutputBlocking, "sceAudioOutput2OutputBlocking", 'x', "xx"    },
	{0X63F2889C, &Wrap_sceAudioOutput2ChangeLength,   "sceAudioOutput2ChangeLength",   'x', "i"     },
	{0X647CEF33, &Wrap_sceAudioOutput2GetRestSample,  "sceAudioOutput2GetRestSample",  'i', ""      },
	{0X43196845, &Wrap_sceAudioOutput2Release,        "sceAudioOutput2Release",        'x', ""      },

	/* "Traditional" audio channel interface */
	{0X80F1F7E0, &Wrap_sceAudioInit,                  "sceAudioInit",                  'x', ""      },
	{0X210567F7, &Wrap_sceAudioEnd,                   "sceAudioEnd",                   'x', ""      },
	{0XA2BEAA6C, &Wrap_sceAudioSetFrequency,          "sceAudioSetFrequency",          'x', "i"     },
	{0X927AC32B, &Wrap_sceAudioSetVolumeOffset,       "sceAudioSetVolumeOffset",       'x', ""      },
	{0X8C1009B2, &Wrap_sceAudioOutput,                "sceAudioOutput",                'x', "ixx"   },
	{0X136CAF51, &Wrap_sceAudioOutputBlocking,        "sceAudioOutputBlocking",        'x', "ixx"   },
	{0XE2D56B2D, &Wrap_sceAudioOutputPanned,          "sceAudioOutputPanned",          'x', "ixxx"  },
	{0X13F592BC, &Wrap_sceAudioOutputPannedBlocking,  "sceAudioOutputPannedBlocking",  'x', "ixxx"  },
	{0X5EC81C55, &Wrap_sceAudioChReserve,             "sceAudioChReserve",             'x', "iii"   },
	{0X6FC46853, &Wrap_sceAudioChRelease,             "sceAudioChRelease",             'x', "i"     },
	{0XE9D97901, &Wrap_sceAudioGetChannelRestLen,     "sceAudioGetChannelRestLen",     'i', "i"     },
	{0XB011922F, &Wrap_sceAudioGetChannelRestLength,  "sceAudioGetChannelRestLength",  'i', "i"     },
	{0XCB2E439E, &Wrap_sceAudioSetChannelDataLen,     "sceAudioSetChannelDataLen",     'x', "ii"    },
	{0X95FD0C2D, &Wrap_sceAudioChangeChannelConfig,   "sceAudioChangeChannelConfig",   'x', "ii"    },
	{0XB7E1D8E7, &Wrap_sceAudioChangeChannelVolume,   "sceAudioChangeChannelVolume",   'x', "ixx"   },

	/* Like Output2, but with ability to do sample rate conversion. */
	{0X38553111, &Wrap_sceAudioSRCChReserve,          "sceAudioSRCChReserve",          'x', "iii"   },
	{0X5C37C0AE, &Wrap_sceAudioSRCChRelease,          "sceAudioSRCChRelease",          'x', ""      },
	{0XE0727056, &Wrap_sceAudioSRCOutputBlocking,     "sceAudioSRCOutputBlocking",     'x', "xx"    },

	{0X41EFADE7, &Wrap_sceAudioOneshotOutput,         "sceAudioOneshotOutput",         'x', "iiiiix"},

	/* Never seen this used */
	{0XB61595C0, NULL,                                "sceAudioLoopbackTest",          '?', ""      },

	/* Microphone interface */
	{0X7DE61688, &Wrap_sceAudioInputInit,             "sceAudioInputInit",             'i', "iii"   },
	{0XE926D3FB, &Wrap_sceAudioInputInitEx,           "sceAudioInputInitEx",           'i', "x"     },
	{0X6D4BEC68, &Wrap_sceAudioInput,                 "sceAudioInput",                 'i', "xxx"   },
	{0X086E5895, &Wrap_sceAudioInputBlocking,         "sceAudioInputBlocking",         'i', "xxx"   },
	{0XA708C6A6, &Wrap_sceAudioGetInputLength,        "sceAudioGetInputLength",        'i', ""      },
	{0XA633048E, &Wrap_sceAudioPollInputEnd,          "sceAudioPollInputEnd",          'i', ""      },
	{0X87B2E651, &Wrap_sceAudioWaitInputEnd,          "sceAudioWaitInputEnd",          'i', ""      },

	{0X36FD8AA9, &Wrap_sceAudioRoutingSetMode,        "sceAudioRoutingSetMode",        'x', "x"     },
	{0X39240E7D, &Wrap_sceAudioRoutingGetMode,        "sceAudioRoutingGetMode",        'x', ""      },
	{0XBB548475, &Wrap_sceAudioRoutingSetVolumeMode,  "sceAudioRoutingSetVolumeMode",  'x', "x"     },
	{0X28235C56, &Wrap_sceAudioRoutingGetVolumeMode,  "sceAudioRoutingGetVolumeMode",  'x', ""      },

};

void Register_sceAudio(void)
{
	RegisterHLEModule("sceAudio", ARRAY_SIZE(sceAudio), sceAudio);
}
