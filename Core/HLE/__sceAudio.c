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

#include <string.h>

#include "Common/System/AudioOutput.h"
#include "Core/ConfigC.h"
#include "Core/CoreTimingC.h"
#include "Core/HLE/ErrorCodes.h"
#include "Core/HLE/HLEC.h"
#include "Core/HLE/KernelThreadC.h"
#include "Core/HLE/__sceAudio.h"
#include "Core/HLE/sceAudio.h"
#include "Core/HLE/sceKernelInterrupt.h"

enum {
	OUTPUT_RATE  = 44100,
	BLOCK_FRAMES = 64
};

static int eventAudioUpdate     = -1;
/* TODO: This is now useless and should be removed. Just scared of breaking states. */
static int eventHostAudioUpdate = -1;

static int mixFrequency = 44100;
static int srcFrequency;

static int audioIntervalCycles;
static int audioHostIntervalCycles;

static s32 mixBuffer[BLOCK_FRAMES * 2];

/* The mixer's DMA is still playing out the last block it was handed, which had samples in it.
 * A buffer arriving then doesn't restart the DMA or get read early: it waits for the next block. */
static bool mixerDMABusy;
/* Set while audio_update is running, so a buffer accepted from inside it - the retry a parked
 * thread gets when its predecessor finishes - doesn't try to start the DMA again. */
static bool audioMixing;
/* Set while that mixing is happening underneath a syscall rather than from the timing event. */
static bool audioMixingInSyscall;

static void audio_update(void);

static void audio_event(u64 userdata, int cyclesLate)
{
	(void)userdata;
	/* Schedule the next cycle first.  audio_update() may consume cycles. */
	coretiming_schedule(audioIntervalCycles - cyclesLate, eventAudioUpdate, 0);
	audio_update();
}

static void host_audio_event(u64 userdata, int cyclesLate)
{
	(void)userdata;
	coretiming_schedule(audioHostIntervalCycles - cyclesLate, eventHostAudioUpdate, 0);
}

void __AudioCPUMHzChange(void)
{
	audioIntervalCycles     = (int)(US_TO_CYCLES(1000000) * BLOCK_FRAMES / OUTPUT_RATE);
	/* Soon to be removed. */
	audioHostIntervalCycles = (int)(US_TO_CYCLES(1000000) * 512 / OUTPUT_RATE);
}

static void clear_channels(void)
{
	memset(g_audioChans, 0, sizeof(g_audioChans));
	audio_src_channel_clear(&g_audioSRC);
}

void __AudioInit(void)
{
	mixerDMABusy = false;
	mixFrequency = 44100;
	srcFrequency = 0;

	__AudioCPUMHzChange();

	eventAudioUpdate     = coretiming_register("AudioUpdate", audio_event);
	eventHostAudioUpdate = coretiming_register("AudioUpdateHost", host_audio_event);
	coretiming_schedule(audioIntervalCycles, eventAudioUpdate, 0);
	coretiming_schedule(audioHostIntervalCycles, eventHostAudioUpdate, 0);

	clear_channels();
	audio_output_clear();
}

/* The ninth entry of older states is the SRC channel in its old shape. Its queued audio is the old
 * sample-ring format and can't be converted, but what reserve agreed on carries over - throwing
 * that away is what leaves Output2 unreserved after the load. */
static void load_old_src_channel(PointerWrap *p)
{
	audio_channel_t old;

	memset(&old, 0, sizeof(old));
	audio_channel_do_state(p, &old);
	if (!state_loading(p))
		return;
	audio_src_channel_clear(&g_audioSRC);
	g_audioSRC.reserved    = old.reserved;
	g_audioSRC.sampleCount = old.sampleCount;
	g_audioSRC.leftVolume  = old.leftVolume;
	g_audioSRC.rightVolume = old.rightVolume;
	g_audioSRC.format      = old.format;
}

void __AudioDoState(PointerWrap *p)
{
	const int ver = state_section(p, "sceAudio", 1, 4);
	int channels  = PSP_AUDIO_CHANNEL_MAX;
	int i;

	if (!ver)
		return;

	STATE_DO(p, eventAudioUpdate);
	eventAudioUpdate = coretiming_restore(eventAudioUpdate, "AudioUpdate", audio_event);
	STATE_DO(p, eventHostAudioUpdate);
	eventHostAudioUpdate = coretiming_restore(eventHostAudioUpdate, "AudioUpdateHost", host_audio_event);

	STATE_DO(p, mixFrequency);
	if (ver >= 2)
		STATE_DO(p, srcFrequency);
	else
	{
		/* Assume that it was actually the SRC channel frequency. */
		srcFrequency = mixFrequency;
		mixFrequency = 44100;
	}
	if (mixFrequency <= 0)
		mixFrequency = 44100;

	/* Version 1 kept the whole mixed output queue here, and version 2 replaced it with an empty
	 * "resampler" section that never held anything. Version 3 drops that too. Either way the
	 * contents go in the bin: the backend is cleared and the game refills it within a block. */
	if (ver == 2)
	{
		if (state_section(p, "resampler", 1, 1))
			state_section_end(p, "resampler");
	}
	else if (ver < 2)
		audio_skip_sample_queue(p, 512 * 16, false);
	if (state_loading(p))
		audio_output_clear();

	/* Before v3 the SRC channel was a ninth entry in this array rather than its own thing, so
	 * older states carry one extra record here. */
	STATE_DO(p, channels);
	if (channels != (ver >= 3 ? PSP_AUDIO_CHANNEL_MAX : PSP_AUDIO_CHANNEL_MAX + 1))
	{
		ERROR_LOG(LOG_sceAudio, "Savestate failure: different number of audio channels.");
		state_fail(p);
		return;
	}
	for (i = 0; i < PSP_AUDIO_CHANNEL_MAX; i++)
		audio_channel_do_state(p, &g_audioChans[i]);

	if (ver >= 3)
	{
		audio_src_channel_do_state(p, &g_audioSRC);
		audio_routing_do_state(p);
	}
	else
	{
		/* The routing modes were read back once per channel. */
		load_old_src_channel(p);
	}
	if (ver >= 4)
		STATE_DO(p, mixerDMABusy);
	else
		mixerDMABusy = false;

	__AudioCPUMHzChange();
	state_section_end(p, "sceAudio");
}

void __AudioShutdown(void)
{
	clear_channels();
	uid_list_free(&g_audioSRC.waitingThreads);
}

/* The audio driver never copies a buffer on the way in. It stores the pointer, and its mixer
 * thread reads 64 samples straight out of the game's memory every DMA block, walking
 * sampleAddress forward until the buffer is spent. Everything below follows that shape; see
 * docs/sceAudio.md for the behavior this is modelled on. */

/* Unity gain on the PSP is 0x8000. Accumulate at full width and clamp once at the end, the way
 * the driver's 32-bit mix accumulator does, rather than clamping each channel separately.
 * 64-bit because the SRC channel accepts volumes up to 0xFFFFF, which overflows a 32-bit
 * product against a full-scale sample. */
static INLINE int apply_volume(int sample, int vol)
{
	return (int)(((s64)sample * vol) >> 15);
}

/* Switching threads is fine from the timing event, but not from inside an output call: the
 * syscall's return value is written after the call body runs, so a context switch here would
 * put it in the wrong thread's registers. hleReSchedule defers to after the syscall instead. */
static void reschedule_after_wake(void)
{
	if (audioMixingInSyscall)
		hleReSchedule("audio drain");
	else
		__KernelReSchedule("audio drain");
}

/* Only channels 0-7. The SRC channel is on its own DMA that the mixer never touches, so the
 * two start independently of each other. See mixerDMABusy for the block after the last one. */
static bool any_channel_playing(void)
{
	int i;

	for (i = 0; i < PSP_AUDIO_CHANNEL_MAX; i++)
	{
		if (g_audioChans[i].sampleAddress != 0)
			return true;
	}
	return false;
}

/* The driver starts the mixer's DMA the moment the first buffer arrives, and its mixer thread -
 * which outranks whoever called - immediately fills a block from it. So the first 64 samples
 * are gone before the output call has returned, and a channel reserved for exactly 64 samples
 * is free again right away. Re-phasing the mix event to the buffer's arrival reproduces that
 * and costs nothing: the interval, and so the sample rate, is unchanged. */
static void start_mixer_dma(void)
{
	if (audioMixing)
		return;
	/* A mixer output is cheap - well under 10us - except for this one, which brings the DMA and
	 * the codec up and costs over 100us on hardware. */
	hleEatCycles(25000);
	coretiming_unschedule(eventAudioUpdate, 0);
	audioMixingInSyscall = true;
	audio_update();
	audioMixingInSyscall = false;
	coretiming_schedule(audioIntervalCycles, eventAudioUpdate, 0);
}

/* The SRC channel's DMA also starts when its first buffer arrives, but it feeds the codec
 * directly rather than going through the mixer, so nothing is read early - only the phase moves.
 * Without this the buffer would retire somewhere in the next 1.5ms depending on where the mix
 * event happened to be, and a game polling sceAudioOutput2GetRestSample would see a different
 * answer every run. Only safe to do while no mixer channel is playing, since the two share one
 * event here and the mixer's phase is the one that has samples riding on it. */
static void start_src_dma(void)
{
	if (audioMixing || any_channel_playing())
		return;
	coretiming_unschedule(eventAudioUpdate, 0);
	coretiming_schedule(audioIntervalCycles, eventAudioUpdate, 0);
}

/* Handing over a buffer while nothing was playing is what starts the DMA. */
static void hand_over(audio_channel_t *chan, u32 samplePtr)
{
	const bool starts = samplePtr != 0 && !any_channel_playing() && !mixerDMABusy;

	chan->sampleAddress = samplePtr;
	if (starts)
		start_mixer_dma();
}

u32 __AudioEnqueue(audio_channel_t *chan, u32 samplePtr, int leftVol, int rightVol)
{
	if (!chan->reserved)
		return SCE_ERROR_AUDIO_CHANNEL_NOT_INIT;
	/* One buffer slot per channel, with no queue behind it. */
	if (chan->sampleAddress != 0)
		return SCE_ERROR_AUDIO_CHANNEL_BUSY;

	chan->remainingSamples = chan->sampleCount;
	if (leftVol >= 0)
		chan->leftVolume = leftVol;
	if (rightVol >= 0)
		chan->rightVolume = rightVol;
	/* A null pointer is accepted and leaves the channel idle, but still counts as a buffer's
	 * worth of remaining samples - which is the one case where the two rest-length calls
	 * disagree with each other. */
	hand_over(chan, samplePtr);
	return chan->sampleCount;
}

void __AudioEnqueueOneshot(audio_channel_t *chan, u32 samplePtr, u32 sampleCount, u32 format, int leftVol, int rightVol)
{
	/* No reservation and no busy check - handing a channel a second one while the first is
	 * still playing simply replaces it. sampleCount deliberately stays zero on the channel,
	 * which is what lets it go back to being free once the buffer runs out. */
	chan->format           = format;
	chan->leftVolume       = leftVol;
	chan->rightVolume      = rightVol;
	chan->remainingSamples = sampleCount;
	hand_over(chan, samplePtr);
}

u32 __AudioEnqueueBlocking(audio_channel_t *chan, u32 samplePtr, int leftVol, int rightVol)
{
	const u32 result = __AudioEnqueue(chan, samplePtr, leftVol, rightVol);

	if (result != SCE_ERROR_AUDIO_CHANNEL_BUSY)
		return result;

	/* The driver keeps a single "a thread is waiting" flag per channel, so the second thread
	 * to arrive is turned away rather than lining up behind the first. A game that runs a
	 * movie thread and a sound-effect thread over one channel depends on being told this -
	 * blocking it instead makes the two take turns and halves the movie's audio rate. */
	if (chan->waitingThread != 0)
		return SCE_ERROR_AUDIO_CHANNEL_BUSY;
	/* The event flag wait fails at once with interrupts or dispatch disabled, or inside an
	 * interrupt. The driver returns that error without clearing the waiting flag it set, which
	 * leaves the channel busy for good (audio.prx, sceAudioOutputBlocking). That's deliberately not
	 * emulated: whether the channel was busy at that moment is timing, and a small difference in
	 * ours would drop a channel for the rest of the game where hardware wouldn't. */
	if (__IsInInterrupt())
		return SCE_KERNEL_ERROR_ILLEGAL_CONTEXT;
	if (!__KernelIsDispatchEnabled())
		return SCE_KERNEL_ERROR_CAN_NOT_WAIT;

	chan->waitingThread      = __KernelGetCurThread();
	chan->waitingAddress     = samplePtr;
	chan->waitingLeftVolume  = leftVol;
	chan->waitingRightVolume = rightVol;
	/* channel_finished retries the enqueue and supplies the real return value. */
	__KernelWaitCurThread(WAITTYPE_AUDIOCHANNEL, (SceUID)(chan - g_audioChans) + 1, chan->sampleCount, 0, false, "blocking audio");
	return chan->sampleCount;
}

static bool is_waiting_for_audio(SceUID threadID)
{
	u32 error;

	return __KernelGetWaitID(threadID, WAITTYPE_AUDIOCHANNEL, &error) != 0;
}

/* The buffer ran out - the driver's mixer would set this channel's bit in its event flag here. */
static bool channel_finished(audio_channel_t *chan)
{
	const SceUID threadID = chan->waitingThread;

	chan->sampleAddress    = 0;
	chan->remainingSamples = 0;
	chan->waitingThread    = 0;
	/* Or it stopped waiting on its own - deleted, or the wait was cancelled. */
	if (threadID == 0 || !is_waiting_for_audio(threadID))
		return false;

	__KernelResumeThreadFromWait(threadID, __AudioEnqueue(chan, chan->waitingAddress, chan->waitingLeftVolume, chan->waitingRightVolume));
	return true;
}

static bool src_is_full(const audio_src_channel_t *chan)
{
	return chan->bufferCount >= (int)ARRAY_SIZE(chan->buffers);
}

/* Measured on hardware with tests/audio/blocking/overhead. Every SRC output ends up querying
 * the codec, which costs upwards of 100us, whether it armed a buffer, found the channel
 * unreserved, or did nothing at all. The one shortcut is a channel with both descriptors
 * already armed, which lands in the 30-100us range instead. */
int __AudioSRCCallCycles(const audio_src_channel_t *chan)
{
	return src_is_full(chan) ? 10000 : 25000;
}

u32 __AudioSRCEnqueueBlocking(audio_src_channel_t *chan, u32 samplePtr, int vol)
{
	u32 result = 0;

	if (!chan->reserved)
		return SCE_ERROR_AUDIO_CHANNEL_NOT_RESERVED;
	/* Two DMA descriptors, so two buffers fit. The third caller is refused outright - unlike
	 * the mixer channels it does not even get the chance to wait for a slot. */
	if (src_is_full(chan))
		return SCE_ERROR_AUDIO_CHANNEL_BUSY;

	if (samplePtr != 0)
	{
		const bool was_idle = chan->bufferCount == 0;

		/* The volume rides along with a buffer, so a null pointer leaves it alone. A negative
		 * one means the same thing. */
		if (vol >= 0)
		{
			chan->leftVolume  = vol;
			chan->rightVolume = vol;
		}
		if (was_idle)
		{
			/* Starting the DMA signals a completion by itself, which is why the first
			 * output after an idle stretch returns without blocking. */
			chan->completion    = true;
			chan->playedSamples = 0;
			chan->frac          = 0;
		}
		chan->buffers[chan->bufferCount].address = samplePtr;
		chan->buffers[chan->bufferCount].samples = chan->sampleCount;
		chan->bufferCount++;
		result = chan->sampleCount;
		if (was_idle)
			start_src_dma();
	}
	/* Nothing playing and nothing handed over, so there is no completion to wait for. */
	else if (chan->bufferCount == 0)
		return 0;

	/* The event flag wait refuses before looking at the flag, so even a completion that's
	 * already there isn't taken - the buffer stays armed and the error comes back. */
	if (__IsInInterrupt())
		return SCE_KERNEL_ERROR_ILLEGAL_CONTEXT;
	if (!__KernelIsDispatchEnabled())
		return SCE_KERNEL_ERROR_CAN_NOT_WAIT;
	if (chan->completion)
	{
		chan->completion = false;
		return result;
	}

	uid_list_add(&chan->waitingThreads, __KernelGetCurThread());
	__KernelWaitCurThread(WAITTYPE_AUDIOCHANNEL, PSP_AUDIO_SRC_WAIT_ID, result, 0, false, "blocking audio");
	return result;
}

void __AudioSRCSignal(audio_src_channel_t *chan)
{
	chan->completion = true;
}

/* One of the two SRC buffers finished playing. */
static bool src_completed(audio_src_channel_t *chan)
{
	/* Threads that gave up on their own are dropped rather than counted as woken, so a
	 * completion is never spent on one - the next real waiter, or the flag, gets it. */
	while (chan->waitingThreads.count > 0)
	{
		const SceUID threadID = chan->waitingThreads.ids[0];
		u32 error;

		uid_list_remove_at(&chan->waitingThreads, 0);
		if (is_waiting_for_audio(threadID))
		{
			__KernelResumeThreadFromWait(threadID, __KernelGetWaitValue(threadID, &error));
			return true;
		}
	}

	/* Nobody is listening, so the completion sits there for the next caller to consume. */
	chan->completion = true;
	return false;
}

void __AudioWakeThreads(audio_src_channel_t *chan, int result)
{
	bool woke = false;
	int i;

	for (i = 0; i < chan->waitingThreads.count; i++)
	{
		if (is_waiting_for_audio(chan->waitingThreads.ids[i]))
		{
			__KernelResumeThreadFromWait(chan->waitingThreads.ids[i], result);
			woke = true;
		}
	}
	chan->waitingThreads.count = 0;

	/* Only ever called from one of the release calls, so always inside a syscall. */
	if (woke)
		hleReSchedule("audio drain");
}

void __AudioSetOutputFrequency(int freq)
{
	if (freq != 44100)
		WARN_LOG(LOG_sceAudio, "Switching audio frequency to %i", freq);
	else
		DEBUG_LOG(LOG_sceAudio, "Switching audio frequency to %i", freq);
	mixFrequency = freq;
}

void __AudioSetSRCFrequency(int freq)
{
	srcFrequency = freq;
}

/* Mixes one block from a mixer channel, reading straight out of the game's buffer. */
static bool mix_channel(audio_channel_t *chan)
{
	const u32 count  = chan->remainingSamples < BLOCK_FRAMES ? chan->remainingSamples : BLOCK_FRAMES;
	const bool mono  = chan->format == PSP_AUDIO_FORMAT_MONO;
	const u32 stride = mono ? 2 : 4;

	/* Idle, or holding the remaining count from a null-pointer output. */
	if (chan->sampleAddress == 0)
		return false;
	/* Can't happen from the API, since a channel is never reserved for zero samples, but a
	 * savestate could say otherwise - and left alone the channel would read as busy for
	 * ever, which is silence the game can't recover from. */
	if (count == 0)
		return channel_finished(chan);

	if (IsValidRange(chan->sampleAddress, count * stride))
	{
		const s16 *src     = (const s16 *)GetPointerUnchecked(chan->sampleAddress);
		/* A mono channel reads the same sample into both sides, which is how the hardware
		 * expands it - there is no separate mono path in the mixer. */
		const s16 *right   = mono ? src : src + 1;
		const int step     = mono ? 1 : 2;
		const int leftVol  = chan->leftVolume;
		const int rightVol = chan->rightVolume;
		s32 *out           = mixBuffer;
		s32 *const end     = mixBuffer + count * 2;

		for (; out != end; out += 2, src += step, right += step)
		{
			out[0] += apply_volume(*src, leftVol);
			out[1] += apply_volume(*right, rightVol);
		}
	}

	chan->sampleAddress    += count * stride;
	chan->remainingSamples -= count;
	return chan->remainingSamples == 0 && channel_finished(chan);
}

/* Channel 8 never reaches the mixer on hardware - the DMA feeds the codec directly and the
 * codec resamples. Model that as a read straight through the pending buffers at the ratio
 * between the reserved frequency and the output rate. */
static bool mix_src(audio_src_channel_t *chan)
{
	/* Zero means "whatever the output is running at", so no conversion. */
	const int inRate      = srcFrequency != 0 ? srcFrequency : mixFrequency;
	const u32 ratio       = (u32)(((u64)(u32)inRate << 16) / (u32)mixFrequency);
	/* At the output rate the fraction never moves off zero, so there is nothing to interpolate. */
	const bool resampling = ratio != 0x10000;
	const bool mono       = chan->format == PSP_AUDIO_FORMAT_MONO;
	const u32 stride      = mono ? 2 : 4;
	const int leftVol     = chan->leftVolume;
	const int rightVol    = chan->rightVolume;
	bool woke             = false;
	int out;

	/* On an underrun the rest of the block stays silent, like a descriptor the game never got
	 * around to arming. */
	for (out = 0; out < BLOCK_FRAMES && chan->bufferCount > 0; out++)
	{
		const audio_buffer_t *buf = &chan->buffers[0];
		const u32 addr            = buf->address + chan->playedSamples * stride;
		u32 step;

		if (IsValidRange(addr, stride))
		{
			const s16 *src = (const s16 *)GetPointerUnchecked(addr);
			const int l0   = src[0];
			const int r0   = mono ? l0 : src[1];
			int l1         = l0;
			int r1         = r0;
			/* 15 bits of fraction, not 16 - a full 16 would overflow the product against a
			 * full-scale difference. */
			const int frac = (int)(chan->frac >> 1);

			if (resampling)
			{
				/* Interpolate against the sample after this one. At the end of a buffer that
				 * is the start of the next, since the codec reads the two descriptors as one
				 * unbroken stream - holding the last sample instead would tick at every join. */
				u32 nextAddr = addr + stride;

				if (chan->playedSamples + 1 >= buf->samples)
					nextAddr = chan->bufferCount > 1 ? chan->buffers[1].address : 0;
				if (nextAddr != 0 && IsValidRange(nextAddr, stride))
				{
					const s16 *next = (const s16 *)GetPointerUnchecked(nextAddr);

					l1 = next[0];
					r1 = mono ? l1 : next[1];
				}
			}
			mixBuffer[out * 2]     += apply_volume(l0 + (((l1 - l0) * frac) >> 15), leftVol);
			mixBuffer[out * 2 + 1] += apply_volume(r0 + (((r1 - r0) * frac) >> 15), rightVol);
		}

		chan->frac += ratio;
		step        = chan->frac >> 16;
		chan->frac &= 0xFFFF;
		while (step > 0 && chan->bufferCount > 0)
		{
			const u32 left = chan->buffers[0].samples - chan->playedSamples;
			const u32 take = step < left ? step : left;

			chan->playedSamples += take;
			step                -= take;
			if (chan->playedSamples >= chan->buffers[0].samples)
			{
				chan->buffers[0]    = chan->buffers[1];
				chan->bufferCount--;
				chan->playedSamples = 0;
				woke               |= src_completed(chan);
			}
		}
	}
	return woke;
}

/* Mixes each hardware block on the emulated audio timeline. The host owns playback pacing. */
static void audio_update(void)
{
	bool woke = false;
	int i;

	memset(mixBuffer, 0, sizeof(mixBuffer));

	audioMixing  = true;
	mixerDMABusy = any_channel_playing();
	/* Deliberately not gated on `reserved`: sceAudioChRelease only clears the reservation, and
	 * a buffer already in flight keeps playing out. */
	for (i = 0; i < PSP_AUDIO_CHANNEL_MAX; i++)
		woke |= mix_channel(&g_audioChans[i]);
	woke |= mix_src(&g_audioSRC);
	audioMixing = false;

	if (woke)
		reschedule_after_wake();

	if (config_sound_enabled())
		audio_output_push(mixBuffer, BLOCK_FRAMES);
}
