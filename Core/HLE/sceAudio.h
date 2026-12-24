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

#pragma once

#include <boolean.h>

#include "Common/CommonTypes.h"
#include "Common/Serialize/SerializeC.h"
#include "Core/HLE/UidList.h"

enum {
	PSP_AUDIO_FORMAT_STEREO = 0,
	PSP_AUDIO_FORMAT_MONO   = 0x10
};

enum {
	/* Channels 0-7, the ones the software mixer walks. */
	PSP_AUDIO_CHANNEL_MAX = 8,
	/* Mixer channels wait on their own index plus one, so the SRC channel takes the id after them. */
	PSP_AUDIO_SRC_WAIT_ID = PSP_AUDIO_CHANNEL_MAX + 1
};

/* One buffer handed over and not yet fully played. */
typedef struct
{
	u32 address;
	u32 samples;
} audio_buffer_t;

/* A channel the software mixer walks. It holds exactly one buffer, played straight out of the
 * game's memory 64 samples at a time, and has room for exactly one parked thread. See
 * docs/sceAudio.md. */
typedef struct
{
	bool reserved;

	u32 sampleCount;    /* Buffer size agreed at reserve time. */
	u32 leftVolume;
	u32 rightVolume;
	u32 format;

	/* sampleAddress walks forward as the mixer consumes the buffer and drops back to zero when
	 * remainingSamples runs out. An output with a null pointer sets remainingSamples but leaves
	 * sampleAddress at zero, which is the one case where the two rest-length calls disagree. */
	u32 sampleAddress;
	u32 remainingSamples;

	/* A second thread arriving while one is parked here is told the channel is busy rather than
	 * queueing up behind it. These remember what the parked one wanted to hand over, so the
	 * enqueue can be retried once the buffer finishes. */
	SceUID waitingThread;
	u32 waitingAddress;
	int waitingLeftVolume;
	int waitingRightVolume;
} audio_channel_t;

/* Channel 8, and there is only one of it: sceAudioOutput2, sceAudioSRC and sceVaudio are three
 * names for the same channel. It skips the mixer entirely - its two DMA descriptors point
 * straight at the game's buffers and the codec resamples them - so it shares nothing with the
 * mixer channels beyond what reserve agrees on. Two buffers fit; a third caller is turned away. */
typedef struct
{
	bool reserved;

	u32 sampleCount;    /* Buffer size agreed at reserve time. */
	u32 leftVolume;
	u32 rightVolume;
	u32 format;

	audio_buffer_t buffers[2];
	int bufferCount;
	u32 playedSamples;  /* Consumed from buffers[0]. */
	u32 frac;           /* 16.16 position between two input samples, for resampling. */
	/* The driver signals a finished buffer with an event flag bit, so one completion can sit
	 * there unclaimed - which is why the first output after an idle period doesn't block. */
	bool completion;
	uid_list_t waitingThreads;
} audio_src_channel_t;

#ifdef __cplusplus
extern "C" {
#endif

extern audio_channel_t g_audioChans[PSP_AUDIO_CHANNEL_MAX];
extern audio_src_channel_t g_audioSRC;

void audio_channel_do_state(PointerWrap *p, audio_channel_t *chan);
void audio_src_channel_do_state(PointerWrap *p, audio_src_channel_t *chan);
/* The two routing modes are globals rather than per-channel; they get their own little block. */
void audio_routing_do_state(PointerWrap *p);
/* The samples that old states have queued. */
void audio_skip_sample_queue(PointerWrap *p, int samples, bool compact);

/* Not reserved, and with nothing to play. */
void audio_src_channel_clear(audio_src_channel_t *chan);
void audio_src_reserve(u32 sampleCount, int freq, u32 format);
/* The sample rates the SRC and VAUDIO channels will accept. */
bool SRCFrequencyAllowed(int freq);

void Register_sceAudio(void);

#ifdef __cplusplus
}
#endif
